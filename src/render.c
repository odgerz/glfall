#include "glfall.h"
#include <GL/gl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

struct GlfallRenderer {
    GLuint wf_tex;
    int tex_bins;
    int history_rows;
    int write_row;
};

static void alloc_wf_texture(GlfallRenderer *ren, int bins, int rows) {
    if (ren->wf_tex == 0) {
        glGenTextures(1, &ren->wf_tex);
    }
    ren->tex_bins = bins;
    ren->history_rows = rows;
    ren->write_row = 0;

    size_t bytes = (size_t)bins * (size_t)rows * 4u;
    uint8_t *zeros = (uint8_t *)calloc(bytes, 1);

    glBindTexture(GL_TEXTURE_2D, ren->wf_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, bins, rows, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, zeros);
    glBindTexture(GL_TEXTURE_2D, 0);
    free(zeros);
}

GlfallRenderer *glfall_render_create(int fft_bins, int history_rows) {
    GlfallRenderer *ren = (GlfallRenderer *)calloc(1, sizeof(GlfallRenderer));
    if (!ren) return NULL;
    if (fft_bins < 256) fft_bins = 1024;
    if (history_rows < 64) history_rows = GLFALL_WATERFALL_ROWS;
    alloc_wf_texture(ren, fft_bins, history_rows);
    return ren;
}

void glfall_render_destroy(GlfallRenderer *ren) {
    if (!ren) return;
    if (ren->wf_tex != 0) {
        glDeleteTextures(1, &ren->wf_tex);
        ren->wf_tex = 0;
    }
    free(ren);
}

void glfall_render_resize_bins(GlfallRenderer *ren, int fft_bins) {
    if (!ren || fft_bins < 256) return;
    if (ren->tex_bins == fft_bins) return;
    alloc_wf_texture(ren, fft_bins, ren->history_rows);
}

void glfall_render_clear(GlfallRenderer *ren) {
    if (!ren) return;
    alloc_wf_texture(ren, ren->tex_bins, ren->history_rows);
}

void glfall_render_push_row(GlfallRenderer *ren, const uint8_t *rgba_row, int bins) {
    if (!ren || !rgba_row || bins <= 0) return;
    if (bins != ren->tex_bins) {
        glfall_render_resize_bins(ren, bins);
    }
    glBindTexture(GL_TEXTURE_2D, ren->wf_tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, ren->write_row, bins, 1,
                    GL_RGBA, GL_UNSIGNED_BYTE, rgba_row);
    glBindTexture(GL_TEXTURE_2D, 0);
    ren->write_row = (ren->write_row + 1) % ren->history_rows;
}

/* ---- Layout computation ---- */
typedef struct {
    float top_bar_h;
    float axis_h;
    float spec_y0, spec_y1;
    float wf_y0, wf_y1;
    bool draw_spec;
    bool draw_wf;
} Layout;

static Layout compute_layout(const GlfallConfig *cfg, int w, int h) {
    (void)w;
    Layout L;
    memset(&L, 0, sizeof(L));
    L.top_bar_h = cfg->hud_enabled ? 24.0f : 0.0f;
    L.axis_h = cfg->hud_enabled ? 20.0f : 0.0f;
    float fh = (float)h;

    if (cfg->view_mode == VIEW_WATERFALL_ONLY) {
        L.draw_spec = false;
        L.draw_wf = true;
        L.wf_y0 = L.top_bar_h + L.axis_h;
        L.wf_y1 = fh;
    } else if (cfg->view_mode == VIEW_SPECTRUM_ONLY) {
        L.draw_spec = true;
        L.draw_wf = false;
        L.spec_y0 = L.top_bar_h;
        L.spec_y1 = fh - L.axis_h;
    } else {
        L.draw_spec = true;
        L.draw_wf = true;
        float avail = fh - L.top_bar_h - L.axis_h;
        if (avail < 40.0f) avail = 40.0f;
        float spec_h = floorf(avail * 0.30f);
        L.spec_y0 = L.top_bar_h;
        L.spec_y1 = L.spec_y0 + spec_h;
        L.wf_y0 = L.spec_y1 + L.axis_h;
        L.wf_y1 = fh;
    }
    return L;
}

void glfall_display_span(const GlfallConfig *cfg, bool is_vlf,
                         double *f_start, double *f_end,
                         float *u_min, float *u_max) {
    if (!cfg || !f_start || !f_end || !u_min || !u_max) return;
    if (is_vlf) {
        double nyq = cfg->sample_rate_hz * 0.5;
        double vmax = (cfg->vlf_max_hz > 100.0 && cfg->vlf_max_hz < nyq) ? cfg->vlf_max_hz : nyq;
        double vmin = cfg->vlf_min_hz;
        if (!isfinite(vmin) || vmin < 0.0) vmin = 0.0;
        if (vmin > 10000.0) vmin = 10000.0;
        /* Keep a usable span if the crop meets or passes the top of the view. */
        if (vmin >= vmax - 50.0) vmin = 0.0;
        *f_start = vmin;
        *f_end = vmax;
        if (nyq > 1.0) {
            *u_min = (float)(vmin / nyq);
            *u_max = (float)(vmax / nyq);
        } else {
            *u_min = 0.0f;
            *u_max = 1.0f;
        }
        if (*u_min < 0.0f) *u_min = 0.0f;
        if (*u_max > 1.0f) *u_max = 1.0f;
        if (*u_max <= *u_min) {
            *u_min = 0.0f;
            *u_max = 1.0f;
        }
    } else {
        double half = cfg->sample_rate_hz * 0.5;
        *f_start = cfg->center_freq_hz - half;
        *f_end = cfg->center_freq_hz + half;
        *u_min = 0.0f;
        *u_max = 1.0f;
    }
}

void glfall_display_bin_window(const GlfallConfig *cfg, bool is_vlf, int out_bins,
                               int *bin0, int *bin1) {
    if (!bin0 || !bin1) return;
    *bin0 = 0;
    *bin1 = (out_bins > 1) ? (out_bins - 1) : 0;
    if (!cfg || out_bins < 2) return;

    double f0 = 0.0, f1 = 1.0;
    float u_min = 0.0f, u_max = 1.0f;
    glfall_display_span(cfg, is_vlf, &f0, &f1, &u_min, &u_max);

    int b0 = (int)((float)(out_bins - 1) * u_min + 0.5f);
    int b1 = (int)((float)(out_bins - 1) * u_max + 0.5f);
    if (b0 < 0) b0 = 0;
    if (b1 >= out_bins) b1 = out_bins - 1;
    if (b1 < b0 + 2) b1 = b0 + 2;
    if (b1 >= out_bins) {
        b1 = out_bins - 1;
        if (b0 > b1 - 2) b0 = b1 - 2;
        if (b0 < 0) b0 = 0;
    }
    *bin0 = b0;
    *bin1 = b1;
}

bool glfall_render_mouse_to_freq(const GlfallConfig *cfg, int win_w, int win_h,
                                 int mx, int my, bool is_vlf, double *out_freq_hz) {
    if (!cfg || !out_freq_hz || win_w <= 0 || win_h <= 0) return false;
    if (mx < 0 || mx >= win_w || my < 0 || my >= win_h) return false;
    Layout L = compute_layout(cfg, win_w, win_h);
    bool in_spec = L.draw_spec && (float)my >= L.spec_y0 && (float)my <= L.spec_y1;
    bool in_wf   = L.draw_wf   && (float)my >= L.wf_y0   && (float)my <= L.wf_y1;
    if (!in_spec && !in_wf) return false;

    double f0 = 0.0, f1 = 1.0;
    float u_min = 0.0f, u_max = 1.0f;
    glfall_display_span(cfg, is_vlf, &f0, &f1, &u_min, &u_max);
    double frac = (double)mx / (double)win_w;
    *out_freq_hz = f0 + frac * (f1 - f0);
    return true;
}

static void format_freq_label(double hz, bool is_vlf, char *buf, size_t cap) {
    if (is_vlf) {
        if (hz >= 1000.0) snprintf(buf, cap, "%.1fk", hz / 1000.0);
        else snprintf(buf, cap, "%.0fHz", hz);
    } else {
        if (fabs(hz) >= 1e9) snprintf(buf, cap, "%.3fG", hz / 1e9);
        else if (fabs(hz) >= 1e6) snprintf(buf, cap, "%.3fM", hz / 1e6);
        else if (fabs(hz) >= 1e3) snprintf(buf, cap, "%.1fk", hz / 1e3);
        else snprintf(buf, cap, "%.0f", hz);
    }
}

static void draw_spectrum(const GlfallConfig *cfg, const GlfallFFT *fft,
                          float w, float y0, float y1, bool is_vlf) {
    float h = y1 - y0;
    if (h < 10.0f || !fft || fft->out_bins < 2) return;

    /* Subtle dark background for spectrum area */
    glDisable(GL_TEXTURE_2D);
    glColor4f(0.025f, 0.032f, 0.050f, 1.0f);
    glBegin(GL_QUADS);
    glVertex2f(0.0f, y0);
    glVertex2f(w, y0);
    glVertex2f(w, y1);
    glVertex2f(0.0f, y1);
    glEnd();

    float min_db = cfg->min_db;
    float max_db = cfg->max_db;
    float span = max_db - min_db;
    if (span < 1.0f) span = 1.0f;

    /* Faint grid lines when HUD is enabled */
    if (cfg->hud_enabled) {
        glColor4f(0.18f, 0.24f, 0.34f, 0.35f);
        glBegin(GL_LINES);
        /* Horizontal dB lines every 15 or 20 dB */
        float step = (span > 70.0f) ? 20.0f : 10.0f;
        float first_db = ceilf(min_db / step) * step;
        for (float db = first_db; db < max_db - 1.0f; db += step) {
            float t = (db - min_db) / span;
            float gy = y1 - t * h;
            glVertex2f(0.0f, gy);
            glVertex2f(w, gy);
        }
        /* Vertical frequency grid lines (8 divisions) */
        for (int i = 1; i < 8; i++) {
            float gx = w * ((float)i / 8.0f);
            glVertex2f(gx, y0);
            glVertex2f(gx, y1);
        }
        glEnd();
    }

    int min_bin = 0;
    int max_bin = fft->out_bins - 1;
    glfall_display_bin_window(cfg, is_vlf, fft->out_bins, &min_bin, &max_bin);
    int bin_span = max_bin - min_bin;
    if (bin_span < 1) bin_span = 1;

    /* Pick trace accent color from colormap's high end */
    GlfallRGBA hi_c = glfall_cmap_lookup(cfg->cmap, 0.82f);
    GlfallRGBA lo_c = glfall_cmap_lookup(cfg->cmap, 0.32f);
    float tr = hi_c.r / 255.0f;
    float tg = hi_c.g / 255.0f;
    float tb = hi_c.b / 255.0f;

    /* Filled area under averaged spectrum curve */
    glBegin(GL_TRIANGLE_STRIP);
    for (int i = min_bin; i <= max_bin; i++) {
        float x = w * ((float)(i - min_bin) / (float)bin_span);
        float db = fft->avg_db[i];
        if (!isfinite(db)) db = min_db;
        float t = (db - min_db) / span;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        float py = y1 - t * h;
        glColor4f(tr, tg, tb, 0.30f);
        glVertex2f(x, py);
        glColor4f(lo_c.r / 255.0f, lo_c.g / 255.0f, lo_c.b / 255.0f, 0.04f);
        glVertex2f(x, y1);
    }
    glEnd();

    /* Peak-hold trace */
    if (cfg->peak_hold) {
        glLineWidth(1.0f);
        glColor4f(1.0f, 0.86f, 0.38f, 0.58f);
        glBegin(GL_LINE_STRIP);
        for (int i = min_bin; i <= max_bin; i++) {
            float x = w * ((float)(i - min_bin) / (float)bin_span);
            float db = fft->peak_db[i];
            if (!isfinite(db)) db = min_db;
            float t = (db - min_db) / span;
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            glVertex2f(x, y1 - t * h);
        }
        glEnd();
    }

    /* Crisp live spectrum trace */
    glLineWidth(1.5f);
    glColor4f(tr, tg, tb, 0.96f);
    glBegin(GL_LINE_STRIP);
    for (int i = min_bin; i <= max_bin; i++) {
        float x = w * ((float)(i - min_bin) / (float)bin_span);
        float db = fft->avg_db[i];
        if (!isfinite(db)) db = min_db;
        float t = (db - min_db) / span;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        glVertex2f(x, y1 - t * h);
    }
    glEnd();
    glLineWidth(1.0f);

    /* dB axis tick labels on left edge when HUD is on */
    if (cfg->hud_enabled) {
        float step = (span > 70.0f) ? 20.0f : 10.0f;
        float first_db = ceilf(min_db / step) * step;
        char lbl[32];
        for (float db = first_db; db < max_db - 2.0f; db += step) {
            float t = (db - min_db) / span;
            float gy = y1 - t * h;
            if (gy < y0 + 10.0f || gy > y1 - 8.0f) continue;
            snprintf(lbl, sizeof(lbl), "%.0fdB", db);
            glfall_font_draw_box(6.0f, gy - 4.0f, 1.0f, lbl, 0.72f, 0.80f, 0.90f, 0.85f, 0.45f);
        }
        (void)is_vlf;
    }
}

static void draw_waterfall(GlfallRenderer *ren, float w, float y0, float y1, float u_min, float u_max) {
    float h = y1 - y0;
    if (h < 4.0f || !ren || ren->wf_tex == 0) return;

    float v_top = ((float)ren->write_row - 0.5f) / (float)ren->history_rows;
    float visible_frac = (h < (float)ren->history_rows)
                         ? (h / (float)ren->history_rows)
                         : 1.0f;
    float v_bot = v_top - visible_frac;

    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, ren->wf_tex);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

    glBegin(GL_QUADS);
    glTexCoord2f(u_min, v_top); glVertex2f(0.0f, y0);
    glTexCoord2f(u_max, v_top); glVertex2f(w,    y0);
    glTexCoord2f(u_max, v_bot); glVertex2f(w,    y1);
    glTexCoord2f(u_min, v_bot); glVertex2f(0.0f, y1);
    glEnd();

    glBindTexture(GL_TEXTURE_2D, 0);
    glDisable(GL_TEXTURE_2D);
}

static void draw_freq_axis(const GlfallConfig *cfg, float w, float y0, float h, bool is_vlf) {
    glDisable(GL_TEXTURE_2D);
    glColor4f(0.04f, 0.05f, 0.08f, 0.96f);
    glBegin(GL_QUADS);
    glVertex2f(0.0f, y0);
    glVertex2f(w, y0);
    glVertex2f(w, y0 + h);
    glVertex2f(0.0f, y0 + h);
    glEnd();

    glColor4f(0.24f, 0.30f, 0.40f, 0.65f);
    glBegin(GL_LINES);
    glVertex2f(0.0f, y0);
    glVertex2f(w, y0);
    glVertex2f(0.0f, y0 + h);
    glVertex2f(w, y0 + h);
    glEnd();

    double f0 = 0.0, f1 = 1.0;
    float u_min = 0.0f, u_max = 1.0f;
    glfall_display_span(cfg, is_vlf, &f0, &f1, &u_min, &u_max);
    (void)u_min;
    (void)u_max;

    /* Landmark label boxes, computed first so regular division labels yield. */
    float mark_x0[6];
    float mark_x1[6];
    int mark_n = 0;
    bool mark_draw[6];
    static const struct {
        double hz;
        const char *label;
    } marks[] = {
        { 24800.0, "NLK 24.8k" },
        { 19800.0, "NWC 19.8k" },
        { 21400.0, "NPM 21.4k" },
        { 24000.0, "NAA 24.0k" },
        { 25200.0, "NML 25.2k" },
        { 60000.0, "WWVB 60k" },
    };
    int nmarks = (int)(sizeof(marks) / sizeof(marks[0]));
    for (int m = 0; m < nmarks; m++) mark_draw[m] = false;

    if (is_vlf && (f1 - f0) > 1.0) {
        for (int m = 0; m < nmarks; m++) {
            if (marks[m].hz < f0 - 1.0 || marks[m].hz > f1 + 1.0) continue;
            double frac = (marks[m].hz - f0) / (f1 - f0);
            if (frac < 0.0) frac = 0.0;
            if (frac > 1.0) frac = 1.0;
            float x = w * (float)frac;
            float tw = glfall_font_measure(1.0f, marks[m].label);
            float lx = x - tw * 0.5f;
            if (lx < 2.0f) lx = 2.0f;
            if (lx + tw > w - 2.0f) lx = w - tw - 2.0f;
            bool collide = false;
            for (int k = 0; k < mark_n; k++) {
                if (lx < mark_x1[k] + 4.0f && lx + tw > mark_x0[k] - 4.0f) {
                    collide = true;
                    break;
                }
            }
            if (collide) continue;
            mark_draw[m] = true;
            if (mark_n < 6) {
                mark_x0[mark_n] = lx;
                mark_x1[mark_n] = lx + tw;
                mark_n++;
            }
        }
    }

    int divs = 8;
    for (int i = 0; i <= divs; i++) {
        float frac = (float)i / (float)divs;
        float x = w * frac;
        double f = f0 + (double)frac * (f1 - f0);

        glColor4f(0.45f, 0.55f, 0.68f, 0.8f);
        glBegin(GL_LINES);
        glVertex2f(x, y0);
        glVertex2f(x, y0 + 4.0f);
        glEnd();

        char lbl[32];
        format_freq_label(f, is_vlf, lbl, sizeof(lbl));
        float tw = glfall_font_measure(1.0f, lbl);
        float lx = x - tw * 0.5f;
        if (lx < 4.0f) lx = 4.0f;
        if (lx + tw > w - 4.0f) lx = w - tw - 4.0f;
        bool hide = false;
        for (int k = 0; k < mark_n; k++) {
            if (lx < mark_x1[k] + 4.0f && lx + tw > mark_x0[k] - 4.0f) {
                hide = true;
                break;
            }
        }
        if (!hide) {
            glfall_font_draw(lx, y0 + 7.0f, 1.0f, lbl, 0.78f, 0.86f, 0.94f, 0.92f);
        }
    }

    /* Tiny VLF station landmarks on the existing axis. HUD-only caller. */
    if (is_vlf && (f1 - f0) > 1.0) {
        for (int m = 0; m < nmarks; m++) {
            if (marks[m].hz < f0 - 1.0 || marks[m].hz > f1 + 1.0) continue;
            double frac = (marks[m].hz - f0) / (f1 - f0);
            if (frac < 0.0) frac = 0.0;
            if (frac > 1.0) frac = 1.0;
            float x = w * (float)frac;

            glColor4f(0.78f, 0.52f, 1.0f, 0.95f);
            glBegin(GL_LINES);
            glVertex2f(x, y0);
            glVertex2f(x, y0 + 5.0f);
            glVertex2f(x, y0 + h - 4.0f);
            glVertex2f(x, y0 + h);
            glEnd();

            if (!mark_draw[m]) continue;
            float tw = glfall_font_measure(1.0f, marks[m].label);
            float lx = x - tw * 0.5f;
            if (lx < 2.0f) lx = 2.0f;
            if (lx + tw > w - 2.0f) lx = w - tw - 2.0f;
            glfall_font_draw(lx, y0 + 7.0f, 1.0f, marks[m].label,
                             0.90f, 0.74f, 1.0f, 0.98f);
        }
    }
}

static void draw_top_bar(const GlfallConfig *cfg, const GlfallFrameInfo *info,
                         const GlfallFFT *fft, const float *cur_db, float w, float h) {
    glDisable(GL_TEXTURE_2D);
    glColor4f(0.03f, 0.04f, 0.065f, 0.96f);
    glBegin(GL_QUADS);
    glVertex2f(0.0f, 0.0f);
    glVertex2f(w, 0.0f);
    glVertex2f(w, h);
    glVertex2f(0.0f, h);
    glEnd();

    glColor4f(0.22f, 0.28f, 0.38f, 0.7f);
    glBegin(GL_LINES);
    glVertex2f(0.0f, h);
    glVertex2f(w, h);
    glEnd();

    char left[256];
    char freq_str[64];
    if (info->is_vlf) {
        double f0 = 0.0, f1 = 1.0;
        float u_min = 0.0f, u_max = 1.0f;
        glfall_display_span(cfg, true, &f0, &f1, &u_min, &u_max);
        (void)u_min;
        (void)u_max;
        if (f0 >= 1000.0) {
            snprintf(freq_str, sizeof(freq_str), "%.1f-%.1f kHz", f0 / 1000.0, f1 / 1000.0);
        } else if (f0 > 0.5) {
            snprintf(freq_str, sizeof(freq_str), "%.0fHz-%.1f kHz", f0, f1 / 1000.0);
        } else {
            snprintf(freq_str, sizeof(freq_str), "0-%.1f kHz", f1 / 1000.0);
        }
    } else {
        snprintf(freq_str, sizeof(freq_str), "%.3f MHz", cfg->center_freq_hz / 1e6);
    }

    char rate_str[32];
    if (cfg->sample_rate_hz >= 1e6) {
        snprintf(rate_str, sizeof(rate_str), "%.2f MS/s", cfg->sample_rate_hz / 1e6);
    } else {
        snprintf(rate_str, sizeof(rate_str), "%.1f kS/s", cfg->sample_rate_hz / 1e3);
    }

    snprintf(left, sizeof(left),
             "GLFALL | %s | %s | %s | FFT %d | %s | %.0f..%.0f dB%s%s",
             info->status_text ? info->status_text : "IDLE",
             freq_str, rate_str, cfg->fft_size,
             glfall_cmap_name(cfg->cmap),
             cfg->min_db, cfg->max_db,
             cfg->peak_hold ? " | PEAK" : "",
             cfg->paused ? " | PAUSED" : "");

    GlfallRGBA acc = glfall_cmap_lookup(cfg->cmap, 0.85f);
    glfall_font_draw(8.0f, 8.0f, 1.0f, left,
                     0.72f + 0.25f * (acc.r / 255.0f),
                     0.78f + 0.20f * (acc.g / 255.0f),
                     0.84f + 0.14f * (acc.b / 255.0f),
                     0.95f);

    /* Right side: cursor freq/dB or FPS + hotkey hint */
    char right[128];
    double mf = 0.0;
    if (info->mouse_in_window &&
        glfall_render_mouse_to_freq(cfg, info->win_w, info->win_h,
                                    info->mouse_x, info->mouse_y, info->is_vlf, &mf)) {
        float db_val = cfg->min_db;
        if (fft && cur_db && fft->out_bins > 1) {
            int bin0 = 0;
            int bin1 = fft->out_bins - 1;
            glfall_display_bin_window(cfg, info->is_vlf, fft->out_bins, &bin0, &bin1);
            double frac = (double)info->mouse_x / (double)info->win_w;
            int bin = bin0 + (int)(frac * (double)(bin1 - bin0) + 0.5);
            if (bin < 0) bin = 0;
            if (bin >= fft->out_bins) bin = fft->out_bins - 1;
            db_val = fft->avg_db[bin];
        }
        if (info->is_vlf) {
            snprintf(right, sizeof(right), "%.2f kHz (%.1f dB) | %.0f FPS",
                     mf / 1000.0, db_val, info->fps);
        } else {
            snprintf(right, sizeof(right), "%.4f MHz (%.1f dB) | %.0f FPS",
                     mf / 1e6, db_val, info->fps);
        }
    } else {
        snprintf(right, sizeof(right), "[H] HUD  [1/2/3] VIEW  [C] CMAP  [M] VLF | %.0f FPS",
                 info->fps);
    }

    float rw = glfall_font_measure(1.0f, right);
    glfall_font_draw(w - rw - 8.0f, 8.0f, 1.0f, right, 0.72f, 0.80f, 0.90f, 0.88f);
}

void glfall_render_frame(GlfallRenderer *ren, const GlfallConfig *cfg,
                         const GlfallFFT *fft, const float *cur_db,
                         const GlfallFrameInfo *info) {
    if (!ren || !cfg || !info) return;
    int w = info->win_w > 0 ? info->win_w : 1;
    int h = info->win_h > 0 ? info->win_h : 1;

    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (double)w, (double)h, 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    glClearColor(0.015f, 0.018f, 0.03f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    Layout L = compute_layout(cfg, w, h);
    double f0 = 0.0, f1 = 1.0;
    float u_min = 0.0f, u_max = 1.0f;
    glfall_display_span(cfg, info->is_vlf, &f0, &f1, &u_min, &u_max);

    if (L.draw_spec) {
        draw_spectrum(cfg, fft, (float)w, L.spec_y0, L.spec_y1, info->is_vlf);
    }
    if (L.draw_wf) {
        draw_waterfall(ren, (float)w, L.wf_y0, L.wf_y1, u_min, u_max);
    }

    if (cfg->hud_enabled) {
        float axis_y = (cfg->view_mode == VIEW_WATERFALL_ONLY) ? L.top_bar_h :
                       (cfg->view_mode == VIEW_SPECTRUM_ONLY)  ? L.spec_y1 :
                       L.spec_y1;
        draw_freq_axis(cfg, (float)w, axis_y, L.axis_h, info->is_vlf);
        draw_top_bar(cfg, info, fft, cur_db, (float)w, L.top_bar_h);

        /* Subtle crosshair when hovering over plot */
        double mf = 0.0;
        if (info->mouse_in_window &&
            glfall_render_mouse_to_freq(cfg, w, h, info->mouse_x, info->mouse_y, info->is_vlf, &mf)) {
            glDisable(GL_TEXTURE_2D);
            glColor4f(0.85f, 0.92f, 1.0f, 0.28f);
            glBegin(GL_LINES);
            if (L.draw_spec) {
                glVertex2f((float)info->mouse_x, L.spec_y0);
                glVertex2f((float)info->mouse_x, L.spec_y1);
            }
            if (L.draw_wf) {
                glVertex2f((float)info->mouse_x, L.wf_y0);
                glVertex2f((float)info->mouse_x, L.wf_y1);
            }
            glEnd();
        }
    }
}

/* ============ Self-contained PNG Writer (zero libpng dep) ============ */

static uint32_t crc32_update(uint32_t crc, const uint8_t *buf, size_t len) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
        init = true;
    }
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        c = table[(c ^ buf[i]) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static bool write_png_chunk(FILE *fp, const char type[4], const uint8_t *data, uint32_t len) {
    uint8_t hdr[8];
    put_be32(hdr, len);
    memcpy(hdr + 4, type, 4);
    if (fwrite(hdr, 1, 8, fp) != 8) return false;
    if (len > 0 && fwrite(data, 1, len, fp) != len) return false;
    uint32_t crc = crc32_update(0, hdr + 4, 4);
    if (len > 0) crc = crc32_update(crc, data, len);
    uint8_t cbuf[4];
    put_be32(cbuf, crc);
    return fwrite(cbuf, 1, 4, fp) == 4;
}

bool glfall_save_png_gl(const char *path, int w, int h) {
    if (!path || w <= 0 || h <= 0) return false;

    size_t rgb_bytes = (size_t)w * (size_t)h * 3u;
    uint8_t *pixels = (uint8_t *)malloc(rgb_bytes);
    if (!pixels) return false;

    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, pixels);

    /* Build raw scanlines (top-to-bottom, filter byte 0 per row) */
    size_t row_bytes = (size_t)w * 3u + 1u;
    size_t raw_len = row_bytes * (size_t)h;
    uint8_t *raw = (uint8_t *)malloc(raw_len);
    if (!raw) {
        free(pixels);
        return false;
    }

    for (int y = 0; y < h; y++) {
        int src_y = h - 1 - y; /* flip GL bottom-up to PNG top-down */
        uint8_t *dst = raw + (size_t)y * row_bytes;
        dst[0] = 0; /* filter: None */
        memcpy(dst + 1, pixels + (size_t)src_y * (size_t)w * 3u, (size_t)w * 3u);
    }
    free(pixels);

    /* Wrap raw in valid zlib stream using uncompressed DEFLATE store blocks */
    size_t max_blocks = (raw_len / 65535u) + 1u;
    size_t zcap = 2u + raw_len + max_blocks * 5u + 4u;
    uint8_t *zbuf = (uint8_t *)malloc(zcap);
    if (!zbuf) {
        free(raw);
        return false;
    }

    size_t zpos = 0;
    zbuf[zpos++] = 0x78; /* zlib CMF */
    zbuf[zpos++] = 0x01; /* zlib FLG */

    uint32_t s1 = 1, s2 = 0;
    for (size_t i = 0; i < raw_len; i++) {
        s1 = (s1 + raw[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }

    size_t off = 0;
    while (off < raw_len) {
        size_t chunk = raw_len - off;
        if (chunk > 65535u) chunk = 65535u;
        bool last = (off + chunk >= raw_len);
        uint16_t len16 = (uint16_t)chunk;
        uint16_t nlen16 = (uint16_t)(~len16);
        zbuf[zpos++] = last ? 0x01 : 0x00;
        zbuf[zpos++] = (uint8_t)(len16 & 0xFFu);
        zbuf[zpos++] = (uint8_t)((len16 >> 8) & 0xFFu);
        zbuf[zpos++] = (uint8_t)(nlen16 & 0xFFu);
        zbuf[zpos++] = (uint8_t)((nlen16 >> 8) & 0xFFu);
        memcpy(zbuf + zpos, raw + off, chunk);
        zpos += chunk;
        off += chunk;
    }
    put_be32(zbuf + zpos, (s2 << 16) | s1);
    zpos += 4;
    free(raw);

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        free(zbuf);
        return false;
    }

    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    bool ok = (fwrite(sig, 1, 8, fp) == 8);

    uint8_t ihdr[13];
    put_be32(ihdr + 0, (uint32_t)w);
    put_be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8;  /* bit depth */
    ihdr[9] = 2;  /* color type: RGB */
    ihdr[10] = 0; /* compression */
    ihdr[11] = 0; /* filter */
    ihdr[12] = 0; /* interlace */

    if (ok) ok = write_png_chunk(fp, "IHDR", ihdr, 13);
    if (ok) ok = write_png_chunk(fp, "IDAT", zbuf, (uint32_t)zpos);
    if (ok) ok = write_png_chunk(fp, "IEND", NULL, 0);

    fclose(fp);
    free(zbuf);
    return ok;
}
