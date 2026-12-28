#include "glfall.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

bool glfall_is_valid_fft_size(int size) {
    return size == 512 || size == 1024 || size == 2048 || size == 4096;
}

static void build_window(float *w, int n, GlfallWindowType type, float *out_gain) {
    double sum = 0.0;
    for (int i = 0; i < n; i++) {
        /* Periodic DFT window (denominator n), not the symmetric n-1 form. */
        double a = (2.0 * M_PI * (double)i) / (double)n;
        double val = 1.0;
        if (type == WIN_BLACKMAN_HARRIS) {
            val = 0.35875
                - 0.48829 * cos(a)
                + 0.14128 * cos(2.0 * a)
                - 0.01168 * cos(3.0 * a);
        } else {
            val = 0.5 * (1.0 - cos(a));
        }
        w[i] = (float)val;
        sum += val;
    }
    *out_gain = (sum > 1e-9) ? (float)(sum / (double)n) : 1.0f;
}

bool glfall_fft_init(GlfallFFT *fft, int size, bool is_real, GlfallWindowType win_type) {
    memset(fft, 0, sizeof(*fft));
    if (!glfall_is_valid_fft_size(size)) return false;

    fft->size = size;
    fft->is_real = is_real;
    fft->win_type = win_type;
    fft->out_bins = is_real ? (size / 2) : size;

    fft->window = (float *)calloc((size_t)size, sizeof(float));
    fft->re = (float *)calloc((size_t)size, sizeof(float));
    fft->im = (float *)calloc((size_t)size, sizeof(float));
    fft->avg_db = (float *)calloc((size_t)fft->out_bins, sizeof(float));
    fft->peak_db = (float *)calloc((size_t)fft->out_bins, sizeof(float));

    if (!fft->window || !fft->re || !fft->im || !fft->avg_db || !fft->peak_db) {
        glfall_fft_free(fft);
        return false;
    }

    build_window(fft->window, size, win_type, &fft->window_gain);
    glfall_fft_reset_peak(fft);
    return true;
}

void glfall_fft_free(GlfallFFT *fft) {
    if (!fft) return;
    free(fft->window);
    free(fft->re);
    free(fft->im);
    free(fft->avg_db);
    free(fft->peak_db);
    memset(fft, 0, sizeof(*fft));
}

void glfall_fft_reset_peak(GlfallFFT *fft) {
    if (!fft || !fft->peak_db) return;
    for (int i = 0; i < fft->out_bins; i++) {
        fft->peak_db[i] = -140.0f;
        fft->avg_db[i] = -110.0f;
    }
    fft->avg_init = false;
}

static void radix2_fft(float *re, float *im, int n) {
    /* Bit-reversal permutation */
    int j = 0;
    for (int i = 1; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            float tr = re[i]; re[i] = re[j]; re[j] = tr;
            float ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }

    /* Cooley-Tukey butterflies */
    for (int len = 2; len <= n; len <<= 1) {
        double ang = -2.0 * M_PI / (double)len;
        float wlen_r = (float)cos(ang);
        float wlen_i = (float)sin(ang);
        int half = len >> 1;
        for (int i = 0; i < n; i += len) {
            float wr = 1.0f;
            float wi = 0.0f;
            for (int k = 0; k < half; k++) {
                int idx1 = i + k;
                int idx2 = idx1 + half;
                float ur = re[idx1];
                float ui = im[idx1];
                float vr = re[idx2] * wr - im[idx2] * wi;
                float vi = re[idx2] * wi + im[idx2] * wr;
                re[idx1] = ur + vr;
                im[idx1] = ui + vi;
                re[idx2] = ur - vr;
                im[idx2] = ui - vi;
                float nwr = wr * wlen_r - wi * wlen_i;
                wi = wr * wlen_i + wi * wlen_r;
                wr = nwr;
            }
        }
    }
}

static float sanitize_db(float v) {
    if (!isfinite(v)) return -140.0f;
    if (v < -140.0f) return -140.0f;
    if (v > 20.0f) return 20.0f;
    return v;
}

static void update_avg_peak(GlfallFFT *fft, const float *raw_db, float alpha, float *out_db) {
    if (!isfinite(alpha) || alpha <= 0.0f) alpha = 0.35f;
    if (alpha > 1.0f) alpha = 1.0f;

    for (int i = 0; i < fft->out_bins; i++) {
        float db = sanitize_db(raw_db[i]);
        if (!fft->avg_init) {
            fft->avg_db[i] = db;
            fft->peak_db[i] = db;
        } else {
            fft->avg_db[i] = fft->avg_db[i] * (1.0f - alpha) + db * alpha;
            if (db > fft->peak_db[i]) {
                fft->peak_db[i] = db;
            } else {
                /* Slow decay so 0.2-1 s meteor-scatter pings stay readable. */
                fft->peak_db[i] -= 0.03f;
                if (fft->peak_db[i] < fft->avg_db[i]) {
                    fft->peak_db[i] = fft->avg_db[i];
                }
            }
        }
        if (out_db) out_db[i] = db;
    }
    fft->avg_init = true;
}

void glfall_fft_compute_complex(GlfallFFT *fft, const float *iq_interleaved,
                                bool dc_remove, float avg_alpha, float *out_db) {
    if (!fft || !iq_interleaved) return;
    int n = fft->size;

    float mean_r = 0.0f;
    float mean_i = 0.0f;
    if (dc_remove) {
        double sr = 0.0, si = 0.0;
        for (int i = 0; i < n; i++) {
            float r = iq_interleaved[2 * i];
            float q = iq_interleaved[2 * i + 1];
            if (isfinite(r)) sr += (double)r;
            if (isfinite(q)) si += (double)q;
        }
        mean_r = (float)(sr / (double)n);
        mean_i = (float)(si / (double)n);
    }

    for (int i = 0; i < n; i++) {
        float r = iq_interleaved[2 * i];
        float q = iq_interleaved[2 * i + 1];
        if (!isfinite(r)) r = 0.0f;
        if (!isfinite(q)) q = 0.0f;
        float w = fft->window[i];
        fft->re[i] = (r - mean_r) * w;
        fft->im[i] = (q - mean_i) * w;
    }

    radix2_fft(fft->re, fft->im, n);

    float norm = 1.0f / ((float)n * fft->window_gain);
    float norm2 = norm * norm;
    int half = n / 2;

    /* Temporary buffer on stack (max 4096 floats = 16 KB) */
    float tmp[GLFALL_MAX_FFT];
    for (int i = 0; i < n; i++) {
        /* FFT-shift: index 0 -> -Fs/2, index half -> DC */
        int src = (i + half) & (n - 1);
        float p = (fft->re[src] * fft->re[src] + fft->im[src] * fft->im[src]) * norm2;
        float db = 10.0f * log10f(p + 1e-14f);
        tmp[i] = sanitize_db(db);
    }

    /* Optional DC bin interpolation if dc_remove is active */
    if (dc_remove && half > 1 && half + 1 < n) {
        tmp[half] = 0.5f * (tmp[half - 1] + tmp[half + 1]);
    }

    update_avg_peak(fft, tmp, avg_alpha, out_db);
}

void glfall_fft_compute_real(GlfallFFT *fft, const float *samples,
                             bool dc_remove, float avg_alpha, float *out_db) {
    if (!fft || !samples) return;
    int n = fft->size;

    float mean = 0.0f;
    if (dc_remove) {
        double s = 0.0;
        for (int i = 0; i < n; i++) {
            float v = samples[i];
            if (isfinite(v)) s += (double)v;
        }
        mean = (float)(s / (double)n);
    }

    for (int i = 0; i < n; i++) {
        float v = samples[i];
        if (!isfinite(v)) v = 0.0f;
        fft->re[i] = (v - mean) * fft->window[i];
        fft->im[i] = 0.0f;
    }

    radix2_fft(fft->re, fft->im, n);

    float norm = 2.0f / ((float)n * fft->window_gain);
    float norm2 = norm * norm;
    int bins = fft->out_bins; /* n / 2 */

    float tmp[GLFALL_MAX_FFT];
    for (int i = 0; i < bins; i++) {
        float scale = (i == 0) ? (0.25f * norm2) : norm2;
        float p = (fft->re[i] * fft->re[i] + fft->im[i] * fft->im[i]) * scale;
        float db = 10.0f * log10f(p + 1e-14f);
        tmp[i] = sanitize_db(db);
    }

    update_avg_peak(fft, tmp, avg_alpha, out_db);
}

static int cmp_float_asc(const void *a, const void *b) {
    float fa = *(const float *)a;
    float fb = *(const float *)b;
    return (fa > fb) - (fa < fb);
}

static float percentile_sorted(const float *sorted, int n, double p) {
    if (n <= 1) return sorted[0];
    if (p < 0.0) p = 0.0;
    if (p > 1.0) p = 1.0;
    double idx = p * (double)(n - 1);
    int i = (int)floor(idx);
    int j = i + 1;
    if (i < 0) i = 0;
    if (i >= n) return sorted[n - 1];
    if (j >= n) return sorted[n - 1];
    double frac = idx - (double)i;
    return (float)((1.0 - frac) * (double)sorted[i] + frac * (double)sorted[j]);
}

void glfall_fft_auto_level(const float *db, int n, float *min_db, float *max_db,
                           bool vlf_mode, double sample_rate_hz) {
    if (!db || n <= 0 || !min_db || !max_db) return;

    float scratch[GLFALL_MAX_FFT];
    int valid = 0;
    int dc_bin = n / 2;

    /* Real VLF spectra: bin i is at i * Fs / fft_size, and out_bins == fft_size/2,
       so df = Fs / (2 * n). Complex RF spectra are FFT-shifted with DC at n/2. */
    double df_vlf = 0.0;
    if (vlf_mode && sample_rate_hz > 1.0 && n > 0) {
        df_vlf = sample_rate_hz / (2.0 * (double)n);
    }

    for (int i = 0; i < n; i++) {
        if (!isfinite(db[i])) continue;
        if (vlf_mode) {
            if (df_vlf > 0.0 && ((double)i * df_vlf) < 500.0) continue;
        } else if (i == dc_bin) {
            continue;
        }
        if (valid < GLFALL_MAX_FFT) scratch[valid++] = db[i];
    }

    /* If the hum crop removed everything, fall back to all finite bins. */
    if (valid == 0) {
        for (int i = 0; i < n; i++) {
            if (!isfinite(db[i])) continue;
            if (valid < GLFALL_MAX_FFT) scratch[valid++] = db[i];
        }
    }
    if (valid == 0) return;

    qsort(scratch, (size_t)valid, sizeof(float), cmp_float_asc);
    float p30 = percentile_sorted(scratch, valid, 0.30);
    float p99 = percentile_sorted(scratch, valid, 0.99);

    float new_min = p30 - 6.0f;
    float new_max = p99 + 10.0f;
    if (new_min < -140.0f) new_min = -140.0f;
    if (new_max > 10.0f) new_max = 10.0f;
    if (new_max < -140.0f) new_max = -140.0f;
    if (new_min > 10.0f) new_min = 10.0f;

    if (new_max - new_min < 30.0f) {
        new_max = new_min + 30.0f;
        if (new_max > 10.0f) {
            new_max = 10.0f;
            new_min = new_max - 30.0f;
        }
        if (new_min < -140.0f) {
            new_min = -140.0f;
            new_max = new_min + 30.0f;
            if (new_max > 10.0f) new_max = 10.0f;
        }
    }

    *min_db = floorf(new_min);
    *max_db = ceilf(new_max);
}
