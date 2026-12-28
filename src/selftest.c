#include "glfall.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { \
        g_pass++; \
    } else { \
        g_fail++; \
        fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); \
    } \
} while (0)

static void test_fft_complex(void) {
    CHECK(glfall_is_valid_fft_size(512),  "fft size 512 valid");
    CHECK(glfall_is_valid_fft_size(1024), "fft size 1024 valid");
    CHECK(glfall_is_valid_fft_size(2048), "fft size 2048 valid");
    CHECK(glfall_is_valid_fft_size(4096), "fft size 4096 valid");
    CHECK(!glfall_is_valid_fft_size(256), "fft size 256 invalid");
    CHECK(!glfall_is_valid_fft_size(1000),"fft size 1000 invalid");

    GlfallFFT fft;
    CHECK(glfall_fft_init(&fft, 1024, false, WIN_HANN), "init complex 1024 Hann");
    CHECK(fft.out_bins == 1024, "complex out_bins == 1024");
    CHECK(fft.window_gain > 0.45f && fft.window_gain < 0.55f, "Hann window coherent gain ~0.5");

    /* Complex tone at +64 bins above DC -> shifted index 512 + 64 = 576 */
    float iq[2048];
    for (int i = 0; i < 1024; i++) {
        double a = 2.0 * M_PI * 64.0 * (double)i / 1024.0;
        iq[2 * i]     = (float)cos(a);
        iq[2 * i + 1] = (float)sin(a);
    }
    float db[1024];
    glfall_fft_compute_complex(&fft, iq, false, 1.0f, db);

    int peak_idx = 0;
    float peak_val = -200.0f;
    for (int i = 0; i < 1024; i++) {
        if (db[i] > peak_val) { peak_val = db[i]; peak_idx = i; }
    }
    CHECK(peak_idx == 576, "complex +64 bin tone lands at FFT-shifted bin 576");
    CHECK(peak_val > -3.0f && peak_val < 2.0f, "unit complex tone peak near 0 dB");
    CHECK(db[576 - 20] < -40.0f, "sidelobe 20 bins away below -40 dB");

    /* Negative frequency complex tone at -100 bins -> shifted index 512 - 100 = 412 */
    for (int i = 0; i < 1024; i++) {
        double a = -2.0 * M_PI * 100.0 * (double)i / 1024.0;
        iq[2 * i]     = (float)cos(a);
        iq[2 * i + 1] = (float)sin(a);
    }
    glfall_fft_compute_complex(&fft, iq, false, 1.0f, db);
    peak_idx = 0; peak_val = -200.0f;
    for (int i = 0; i < 1024; i++) {
        if (db[i] > peak_val) { peak_val = db[i]; peak_idx = i; }
    }
    CHECK(peak_idx == 412, "complex -100 bin tone lands at FFT-shifted bin 412");

    /* DC removal test: pure DC offset should be suppressed */
    for (int i = 0; i < 1024; i++) {
        iq[2 * i] = 0.75f;
        iq[2 * i + 1] = -0.50f;
    }
    glfall_fft_compute_complex(&fft, iq, true, 1.0f, db);
    CHECK(db[512] < -60.0f, "DC removal suppresses pure DC offset");

    /* Impulse test: flat spectrum across all bins */
    memset(iq, 0, sizeof(iq));
    iq[2 * 512] = 1.0f; /* center of Hann window where w[512] == 1.0 */
    glfall_fft_compute_complex(&fft, iq, false, 1.0f, db);
    float min_v = 1e9f, max_v = -1e9f;
    for (int i = 0; i < 1024; i++) {
        CHECK(isfinite(db[i]), "impulse bin finite");
        if (db[i] < min_v) min_v = db[i];
        if (db[i] > max_v) max_v = db[i];
        if (i >= 7) break; /* check first 8 explicitly via macro, loop rest below */
    }
    for (int i = 0; i < 1024; i++) {
        if (db[i] < min_v) min_v = db[i];
        if (db[i] > max_v) max_v = db[i];
    }
    CHECK((max_v - min_v) < 0.5f, "centered impulse produces flat spectrum");

    /* NaN/Inf input safety */
    iq[0] = NAN;
    iq[1] = INFINITY;
    iq[2] = -INFINITY;
    glfall_fft_compute_complex(&fft, iq, true, 0.5f, db);
    bool all_finite = true;
    for (int i = 0; i < 1024; i++) {
        if (!isfinite(db[i]) || !isfinite(fft.avg_db[i]) || !isfinite(fft.peak_db[i])) {
            all_finite = false;
            break;
        }
    }
    CHECK(all_finite, "NaN/Inf inputs sanitized cleanly");

    glfall_fft_free(&fft);
}

static void test_fft_real_vlf(void) {
    GlfallFFT fft;
    CHECK(glfall_fft_init(&fft, 2048, true, WIN_BLACKMAN_HARRIS), "init real 2048 Blackman-Harris");
    CHECK(fft.out_bins == 1024, "real 2048 out_bins == 1024");
    CHECK(fft.window_gain > 0.30f && fft.window_gain < 0.42f, "Blackman-Harris gain ~0.36");

    /* Real sine at 12.0 kHz with Fs = 48.0 kHz -> bin = 12000 / 48000 * 2048 = 512 */
    float samples[2048];
    for (int i = 0; i < 2048; i++) {
        double a = 2.0 * M_PI * 12000.0 * (double)i / 48000.0;
        samples[i] = (float)sin(a);
    }
    float db[1024];
    glfall_fft_compute_real(&fft, samples, true, 1.0f, db);

    int peak_idx = 0;
    float peak_val = -200.0f;
    for (int i = 0; i < 1024; i++) {
        if (db[i] > peak_val) { peak_val = db[i]; peak_idx = i; }
    }
    CHECK(peak_idx == 512, "VLF 12 kHz real sine lands at bin 512");
    CHECK(peak_val > -3.0f && peak_val < 2.0f, "VLF unit sine peak near 0 dB");
    CHECK(db[200] < -60.0f, "Blackman-Harris sidelobe far from peak < -60 dB");

    /* Auto-level sanity */
    float mn = -95.0f, mx = -20.0f;
    glfall_fft_auto_level(db, 1024, &mn, &mx, true, 48000.0);
    CHECK(isfinite(mn) && isfinite(mx) && mx > mn + 20.0f, "auto_level produces valid range");

    glfall_fft_free(&fft);
}

static void test_colormaps(void) {
    glfall_cmap_init();
    const char *names[CMAP_COUNT] = { "phosphor", "plasma", "amber", "ice", "viridis", "mono" };
    for (int i = 0; i < CMAP_COUNT; i++) {
        GlfallColormap parsed = CMAP_PHOSPHOR;
        CHECK(glfall_cmap_parse(names[i], &parsed) && (int)parsed == i, "cmap parse roundtrip");
        CHECK(strcmp(glfall_cmap_name((GlfallColormap)i), names[i]) == 0, "cmap name matches");

        GlfallRGBA lo = glfall_cmap_lookup((GlfallColormap)i, 0.0f);
        GlfallRGBA hi = glfall_cmap_lookup((GlfallColormap)i, 1.0f);
        int lum_lo = lo.r + lo.g + lo.b;
        int lum_hi = hi.r + hi.g + hi.b;
        CHECK(lum_hi > lum_lo + 100, "cmap brightness increases from 0 to 1");
        CHECK(lo.a == 255 && hi.a == 255, "cmap alpha is opaque 255");
    }

    GlfallColormap bad = CMAP_PLASMA;
    CHECK(!glfall_cmap_parse("neon-bogus", &bad), "invalid cmap rejected");

    /* NaN/Inf dB clamping */
    GlfallRGBA c_nan = glfall_cmap_db_to_rgba(CMAP_PLASMA, NAN, -95.0f, -20.0f);
    GlfallRGBA c_lo  = glfall_cmap_lookup(CMAP_PLASMA, 0.0f);
    CHECK(c_nan.r == c_lo.r && c_nan.g == c_lo.g && c_nan.b == c_lo.b, "NaN dB maps safely to floor color");

    /* Row mapping */
    float row_db[4] = { -120.0f, -57.5f, -20.0f, INFINITY };
    uint8_t rgba[16];
    glfall_cmap_row(CMAP_MONO, row_db, 4, -95.0f, -20.0f, rgba);
    CHECK(rgba[0] == 0 && rgba[3] == 255, "mono row floor is black");
    CHECK(rgba[8] == 255 && rgba[11] == 255, "mono row ceiling is white");
    CHECK(rgba[12] == 0 && rgba[15] == 255, "mono row Inf clamped safely");
}

static void test_rtltcp_encoding(void) {
    uint8_t pkt[5];
    glfall_rtltcp_encode_cmd(RTLTCP_CMD_SET_FREQ, 100000000u, pkt);
    CHECK(pkt[0] == 0x01, "rtl_tcp freq cmd byte 0x01");
    CHECK(pkt[1] == 0x05 && pkt[2] == 0xF5 && pkt[3] == 0xE1 && pkt[4] == 0x00,
          "rtl_tcp 100 MHz big-endian encoding");

    glfall_rtltcp_encode_cmd(RTLTCP_CMD_SET_RATE, 2400000u, pkt);
    CHECK(pkt[0] == 0x02, "rtl_tcp rate cmd byte 0x02");
    CHECK(pkt[1] == 0x00 && pkt[2] == 0x24 && pkt[3] == 0x9F && pkt[4] == 0x00,
          "rtl_tcp 2.4 MS/s big-endian encoding");

    glfall_rtltcp_encode_cmd(RTLTCP_CMD_SET_GAIN_MODE, 1u, pkt);
    CHECK(pkt[0] == 0x03 && pkt[4] == 0x01, "rtl_tcp gain mode manual");

    glfall_rtltcp_encode_cmd(RTLTCP_CMD_SET_GAIN, 496u, pkt);
    CHECK(pkt[0] == 0x04 && pkt[3] == 0x01 && pkt[4] == 0xF0, "rtl_tcp gain 49.6 dB");
}

static void test_ring_buffer(void) {
    GlfallRing r;
    CHECK(!glfall_ring_init(&r, 1000), "non-pow2 ring rejected");
    CHECK(glfall_ring_init(&r, 1024),  "pow2 1024 ring initialized");

    float in[600], out[600];
    for (int i = 0; i < 600; i++) in[i] = (float)i;
    CHECK(glfall_ring_push(&r, in, 600) == 600, "ring push 600");
    CHECK(glfall_ring_available(&r) == 600, "ring avail 600");
    CHECK(glfall_ring_pop(&r, out, 600) == 600, "ring pop 600");
    CHECK(out[0] == 0.0f && out[599] == 599.0f, "ring FIFO data intact");

    /* Wrap-around test */
    for (int i = 0; i < 600; i++) in[i] = (float)(1000 + i);
    CHECK(glfall_ring_push(&r, in, 600) == 600, "ring wrap push 600");
    CHECK(glfall_ring_pop(&r, out, 600) == 600, "ring wrap pop 600");
    CHECK(out[0] == 1000.0f && out[599] == 1599.0f, "ring wrap data intact");

    /* Overflow drops oldest without crashing */
    CHECK(glfall_ring_push(&r, in, 600) == 600, "ring push 600 (1)");
    CHECK(glfall_ring_push(&r, in, 600) == 600, "ring push 600 (2, overflow)");
    CHECK(glfall_ring_available(&r) == 1024, "ring capped at capacity 1024");
    CHECK(r.dropped == 176, "ring recorded 176 dropped floats");

    glfall_ring_free(&r);
}

static void test_cli_and_modes(void) {
    GlfallConfig cfg;
    char err[128];

    char *argv_ok[] = { "glfall", "--tcp", "pinky.lan:1234", "--freq", "144.39M", "--rate", "2.4M",
                        "--fft", "2048", "--cmap", "phosphor", "--waterfall-only", "--no-hud" };
    CHECK(glfall_cli_parse(13, argv_ok, &cfg, err, sizeof(err)) == 0, "valid rtl_tcp CLI parses");
    CHECK(cfg.source == SRC_RTL_TCP && strcmp(cfg.tcp_host, "pinky.lan") == 0 && cfg.tcp_port == 1234,
          "tcp host:port parsed");
    CHECK(fabs(cfg.center_freq_hz - 144.39e6) < 1.0, "freq M suffix parsed");
    CHECK(cfg.fft_size == 2048 && cfg.cmap == CMAP_PHOSPHOR, "fft & cmap parsed");
    CHECK(cfg.view_mode == VIEW_WATERFALL_ONLY && !cfg.hud_enabled, "waterfall-only & no-hud parsed");

    /* VLF defaults */
    char *argv_vlf[] = { "glfall", "--sim-vlf", "--vlf-max", "20k" };
    CHECK(glfall_cli_parse(4, argv_vlf, &cfg, err, sizeof(err)) == 0, "valid sim-vlf CLI parses");
    CHECK(cfg.source == SRC_SIM_VLF && fabs(cfg.sample_rate_hz - 96000.0) < 1.0 && cfg.fft_size == 2048,
          "VLF defaults applied (96kHz, FFT 2048)");
    CHECK(fabs(cfg.vlf_max_hz - 20000.0) < 1.0, "vlf-max 20k parsed");

    /* Conflicting view flags -> exit 2 */
    char *argv_bad_view[] = { "glfall", "--waterfall-only", "--spectrum-only" };
    CHECK(glfall_cli_parse(3, argv_bad_view, &cfg, err, sizeof(err)) == 2,
          "conflicting view modes rejected (exit 2)");

    /* Conflicting sources -> exit 2 */
    char *argv_bad_src[] = { "glfall", "--sim", "--vlf" };
    CHECK(glfall_cli_parse(3, argv_bad_src, &cfg, err, sizeof(err)) == 2,
          "conflicting sources rejected (exit 2)");

    /* Bad host:port -> exit 2 */
    char *argv_bad_tcp[] = { "glfall", "--tcp", "pinky-no-port" };
    CHECK(glfall_cli_parse(3, argv_bad_tcp, &cfg, err, sizeof(err)) == 2,
          "missing port in --tcp rejected (exit 2)");

    char *argv_bad_port[] = { "glfall", "--tcp", "pinky:99999" };
    CHECK(glfall_cli_parse(3, argv_bad_port, &cfg, err, sizeof(err)) == 2,
          "out-of-range port in --tcp rejected (exit 2)");

    /* Bad FFT size -> exit 2 */
    char *argv_bad_fft[] = { "glfall", "--fft", "777" };
    CHECK(glfall_cli_parse(3, argv_bad_fft, &cfg, err, sizeof(err)) == 2,
          "non-pow2 --fft rejected (exit 2)");

    /* Unknown arg -> exit 2 */
    char *argv_unk[] = { "glfall", "--bogus-flag" };
    CHECK(glfall_cli_parse(2, argv_unk, &cfg, err, sizeof(err)) == 2,
          "unknown flag rejected (exit 2)");

    /* View & HUD transitions + mouse-to-freq */
    glfall_config_defaults(&cfg);
    double f = 0.0;
    cfg.view_mode = VIEW_WATERFALL_ONLY;
    cfg.hud_enabled = false;
    CHECK(glfall_render_mouse_to_freq(&cfg, 1280, 720, 640, 360, false, &f),
          "mouse center inside clean waterfall");
    CHECK(fabs(f - cfg.center_freq_hz) < 1.0, "center pixel maps to center_freq_hz");

    cfg.view_mode = VIEW_SPECTRUM_ONLY;
    cfg.hud_enabled = true;
    CHECK(glfall_render_mouse_to_freq(&cfg, 1280, 720, 0, 100, true, &f),
          "left pixel inside VLF spectrum");
    CHECK(fabs(f) < 1.0, "VLF left pixel maps to 0 Hz");
}


static void test_periodic_window(void) {
    GlfallFFT fft;
    CHECK(glfall_fft_init(&fft, 1024, false, WIN_HANN), "init Hann for periodic check");
    CHECK(fft.window[0] < 1e-5f, "periodic Hann starts at 0");
    CHECK(fft.window[1023] > 1e-7f, "periodic Hann last sample is not the symmetric endpoint");
    bool sym = true;
    for (int i = 1; i < 1024; i++) {
        if (fabsf(fft.window[i] - fft.window[1024 - i]) > 1e-5f) {
            sym = false;
            break;
        }
    }
    CHECK(sym, "periodic Hann is symmetric about the period");
    glfall_fft_free(&fft);

    CHECK(glfall_fft_init(&fft, 1024, true, WIN_BLACKMAN_HARRIS), "init BH for periodic check");
    CHECK(fft.window[0] < 0.01f, "periodic Blackman-Harris starts near 0");
    CHECK(fft.window[1023] > fft.window[0] + 1e-8f, "periodic Blackman-Harris last sample differs from start");
    glfall_fft_free(&fft);
}

static void test_overlap_hop(void) {
    GlfallRing r;
    CHECK(glfall_ring_init(&r, 1024), "overlap ring init");
    float in[16];
    for (int i = 0; i < 16; i++) in[i] = (float)i;
    CHECK(glfall_ring_push(&r, in, 16) == 16, "overlap push 16");

    float out[8];
    CHECK(glfall_ring_peek_hop(&r, out, 8, 4) == 8, "50% overlap hop returns full window");
    CHECK(out[0] == 0.0f && out[7] == 7.0f, "first overlapped window is samples 0..7");
    CHECK(glfall_ring_available(&r) == 12, "hop of 4 leaves 12 samples");

    CHECK(glfall_ring_peek_hop(&r, out, 8, 4) == 8, "second overlapped window available");
    CHECK(out[0] == 4.0f && out[7] == 11.0f, "second window starts at sample 4");
    CHECK(glfall_ring_available(&r) == 8, "second hop leaves 8 samples");

    CHECK(glfall_ring_peek_hop(&r, out, 8, 8) == 8, "hop equal to window consumes fully");
    CHECK(out[0] == 8.0f && out[7] == 15.0f, "non-overlap hop reads samples 8..15");
    CHECK(glfall_ring_available(&r) == 0, "full hop drains the ring");
    CHECK(glfall_ring_peek_hop(&r, out, 8, 4) == 0, "hop returns 0 when window is incomplete");

    /* Wrap-around overlap */
    float big[900];
    for (int i = 0; i < 900; i++) big[i] = (float)i;
    CHECK(glfall_ring_push(&r, big, 900) == 900, "push 900 to approach wrap");
    float dump[900];
    CHECK(glfall_ring_pop(&r, dump, 900) == 900, "drain 900 so tail is near the end");
    float seq[40];
    for (int i = 0; i < 40; i++) seq[i] = (float)(2000 + i);
    CHECK(glfall_ring_push(&r, seq, 40) == 40, "push wrapped sequence");
    float wout[16];
    CHECK(glfall_ring_peek_hop(&r, wout, 16, 8) == 16, "wrapped overlap window");
    CHECK(wout[0] == 2000.0f && wout[15] == 2015.0f, "wrapped overlap window data intact");
    CHECK(glfall_ring_peek_hop(&r, wout, 16, 8) == 16, "second wrapped overlap window");
    CHECK(wout[0] == 2008.0f && wout[15] == 2023.0f, "second wrapped window advanced by hop 8");

    glfall_ring_free(&r);
}

static void test_percentile_autolevel(void) {
    /* 1024 VLF bins, Fs = 96000 -> df = 96000 / 2048 = 46.875 Hz.
       Bins below 500 Hz are about i < 11. */
    float db[1024];
    for (int i = 0; i < 1024; i++) db[i] = -100.0f;
    for (int i = 0; i < 11; i++) db[i] = -10.0f; /* blazing hum */
    db[529] = -20.0f; /* ~24.8 kHz carrier */

    float mn = 0.0f, mx = 0.0f;
    glfall_fft_auto_level(db, 1024, &mn, &mx, true, 96000.0);
    CHECK(mn < -90.0f, "VLF auto-level floor ignores <500 Hz hum");
    CHECK(mx > mn + 29.0f, "auto-level keeps at least 30 dB span");
    CHECK(mn >= -140.0f && mx <= 10.0f, "auto-level stays inside [-140, 10]");

    float mn_rf = 0.0f, mx_rf = 0.0f;
    float rf[1024];
    for (int i = 0; i < 1024; i++) rf[i] = -90.0f;
    rf[512] = 5.0f; /* DC spike in FFT-shifted complex spectrum */
    glfall_fft_auto_level(rf, 1024, &mn_rf, &mx_rf, false, 2.4e6);
    CHECK(isfinite(mn_rf) && isfinite(mx_rf) && mx_rf >= mn_rf + 29.0f,
          "RF auto-level skips DC and keeps span");
    CHECK(mn_rf < -70.0f, "RF auto-level floor follows noise, not DC spike");
}

static void test_rate_and_vlf_defaults(void) {
    GlfallConfig cfg;
    char err[128];
    char *argv_vlf[] = { "glfall", "--vlf" };
    CHECK(glfall_cli_parse(2, argv_vlf, &cfg, err, sizeof(err)) == 0, "--vlf parses");
    CHECK(fabs(cfg.sample_rate_hz - 96000.0) < 1.0, "--vlf defaults to 96000 Hz");

    char *argv_forced[] = { "glfall", "--sim-vlf", "--rate", "48000" };
    CHECK(glfall_cli_parse(4, argv_forced, &cfg, err, sizeof(err)) == 0, "explicit VLF rate parses");
    CHECK(cfg.rate_explicit && fabs(cfg.sample_rate_hz - 48000.0) < 1.0,
          "explicit --rate 48000 is preserved in VLF");

    char *argv_sim[] = { "glfall", "--sim-vlf" };
    CHECK(glfall_cli_parse(2, argv_sim, &cfg, err, sizeof(err)) == 0, "--sim-vlf parses");
    CHECK(fabs(cfg.sample_rate_hz - 96000.0) < 1.0, "--sim-vlf defaults to 96000 Hz");

    GlfallSource *src = glfall_source_create(&cfg);
    CHECK(src != NULL, "sim VLF source created");
    CHECK(src && fabs(glfall_source_get_rate(src) - 96000.0) < 1.0,
          "glfall_source_get_rate reports 96000 Hz sim VLF");
    CHECK(src && glfall_source_is_vlf(src), "sim VLF source reports VLF");

    GlfallFFT fft;
    CHECK(glfall_fft_init(&fft, cfg.fft_size, true, WIN_BLACKMAN_HARRIS), "init FFT for NLK peak");
    float *samples = (float *)calloc((size_t)cfg.fft_size, sizeof(float));
    float *db = (float *)calloc((size_t)fft.out_bins, sizeof(float));
    CHECK(samples && db, "NLK test buffers allocated");
    if (src && samples && db) {
        /* Average a few overlapped frames so the beacon is stable. */
        double acc[1024];
        memset(acc, 0, sizeof(acc));
        int frames = 0;
        for (int f = 0; f < 8; f++) {
            if (!glfall_source_read_frame(src, samples, cfg.fft_size)) continue;
            glfall_fft_compute_real(&fft, samples, true, 1.0f, db);
            for (int i = 0; i < fft.out_bins && i < 1024; i++) acc[i] += (double)db[i];
            frames++;
        }
        CHECK(frames > 0, "sim VLF produced frames");
        int peak = 0;
        double peak_v = -1e9;
        /* Search near 24.8 kHz: bin = f / Fs * fft_size */
        int expect = (int)(24800.0 / 96000.0 * (double)cfg.fft_size + 0.5);
        int lo = expect - 6;
        int hi = expect + 6;
        if (lo < 1) lo = 1;
        if (hi >= fft.out_bins) hi = fft.out_bins - 1;
        for (int i = lo; i <= hi; i++) {
            if (acc[i] > peak_v) {
                peak_v = acc[i];
                peak = i;
            }
        }
        CHECK(abs(peak - expect) <= 2, "sim VLF at 96 kHz has NLK 24.8 kHz peak");
        double noise = 0.0;
        int nn = 0;
        for (int i = 200; i < 300; i++) {
            noise += acc[i];
            nn++;
        }
        noise /= (double)nn;
        CHECK(peak_v > noise + 15.0 * (double)frames, "NLK peak stands above nearby noise");
    }
    free(samples);
    free(db);
    glfall_fft_free(&fft);
    if (src) glfall_source_destroy(src);

    char *argv_min[] = { "glfall", "--sim-vlf", "--vlf-min-hz", "300" };
    CHECK(glfall_cli_parse(4, argv_min, &cfg, err, sizeof(err)) == 0, "--vlf-min-hz 300 parses");
    CHECK(fabs(cfg.vlf_min_hz - 300.0) < 1e-6, "vlf_min_hz stored as 300");

    char *argv_bad[] = { "glfall", "--vlf-min-hz", "20000" };
    CHECK(glfall_cli_parse(3, argv_bad, &cfg, err, sizeof(err)) == 2, "--vlf-min-hz above 10000 rejected");
    CHECK(glfall_cli_parse(4, argv_min, &cfg, err, sizeof(err)) == 0, "reparse --vlf-min-hz 300 after rejection");

    double f0 = 0, f1 = 0;
    float u0 = 0, u1 = 0;
    glfall_display_span(&cfg, true, &f0, &f1, &u0, &u1);
    CHECK(fabs(f0 - 300.0) < 1.0, "VLF span starts at vlf_min_hz");
    CHECK(u0 > 0.0f && u0 < 0.02f, "VLF texture u_min crops 300 Hz");

    int b0 = 0, b1 = 0;
    glfall_display_bin_window(&cfg, true, 1024, &b0, &b1);
    int expect_b0 = (int)(300.0 / 48000.0 * 1023.0 + 0.5);
    CHECK(abs(b0 - expect_b0) <= 1, "vlf-min-hz 300 maps to the expected start bin");
    CHECK(b1 > b0 + 2, "cropped bin window still has span");

    cfg.view_mode = VIEW_WATERFALL_ONLY;
    cfg.hud_enabled = false;
    double mf = 0.0;
    CHECK(glfall_render_mouse_to_freq(&cfg, 1280, 720, 0, 360, true, &mf),
          "left pixel inside cropped VLF waterfall");
    CHECK(fabs(mf - 300.0) < 2.0, "cropped VLF left edge maps to vlf_min_hz");
}


static bool floats_equal(const float *a, const float *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

static void feed_split(GlfallSampleFormat fmt, const uint8_t *bytes, size_t nbytes,
                       size_t split, float *out, size_t *out_n) {
    GlfallByteCarry c;
    glfall_carry_init(&c);
    size_t n = 0;
    n += glfall_carry_feed(&c, fmt, bytes, split, out + n, 256 - n);
    n += glfall_carry_feed(&c, fmt, bytes + split, nbytes - split, out + n, 256 - n);
    *out_n = n;
}

static void test_carry_framing(void) {
    /* u8 IQ: 6 bytes = 3 pairs. A leading odd byte must be carried, not dropped. */
    uint8_t u8[6] = { 200, 40, 180, 60, 160, 80 };
    float whole[16];
    float split[16];
    GlfallByteCarry c;
    glfall_carry_init(&c);
    size_t nw = glfall_carry_feed(&c, FMT_U8, u8, sizeof(u8), whole, 16);
    CHECK(nw == 6, "u8 carry of 6 aligned bytes yields 6 floats");
    CHECK(c.carry_len == 0, "u8 aligned feed leaves no carry");

    size_t ns = 0;
    feed_split(FMT_U8, u8, sizeof(u8), 1, split, &ns);
    CHECK(ns == nw && floats_equal(whole, split, nw),
          "u8 odd-byte split matches aligned decode");

    glfall_carry_init(&c);
    float one[8];
    size_t n1 = glfall_carry_feed(&c, FMT_U8, u8, 1, one, 8);
    CHECK(n1 == 0 && c.carry_len == 1, "u8 single leading byte is carried");
    size_t n2 = glfall_carry_feed(&c, FMT_U8, u8 + 1, 5, one, 8);
    CHECK(n2 == 6 && floats_equal(whole, one, 6), "u8 carried byte completes the I/Q pairs");

    /* s16 real: 3 samples = 6 bytes. Split inside a sample. */
    int16_t sv[3] = { 1000, -2000, 3000 };
    uint8_t s16[6];
    memcpy(s16, sv, sizeof(s16));
    glfall_carry_init(&c);
    nw = glfall_carry_feed(&c, FMT_S16, s16, sizeof(s16), whole, 16);
    CHECK(nw == 3, "s16 carry of 6 bytes yields 3 floats");
    feed_split(FMT_S16, s16, sizeof(s16), 1, split, &ns);
    CHECK(ns == nw && floats_equal(whole, split, nw),
          "s16 odd-byte split matches aligned decode");
    feed_split(FMT_S16, s16, sizeof(s16), 3, split, &ns);
    CHECK(ns == nw && floats_equal(whole, split, nw),
          "s16 split at byte 3 matches aligned decode");

    /* cf32 IQ: 2 frames = 16 bytes. Split at 1, 3, and 7. */
    float cv[4] = { 0.25f, -0.5f, 0.75f, -1.0f };
    uint8_t cf[16];
    memcpy(cf, cv, sizeof(cf));
    glfall_carry_init(&c);
    nw = glfall_carry_feed(&c, FMT_CF32, cf, sizeof(cf), whole, 16);
    CHECK(nw == 4 && floats_equal(whole, cv, 4), "cf32 carry of 16 bytes yields 4 floats");
    const size_t splits[3] = { 1, 3, 7 };
    for (int i = 0; i < 3; i++) {
        feed_split(FMT_CF32, cf, sizeof(cf), splits[i], split, &ns);
        CHECK(ns == nw && floats_equal(whole, split, nw),
              "cf32 partial split matches aligned decode");
    }

    /* Byte-at-a-time cf32 must reassemble both frames. */
    glfall_carry_init(&c);
    ns = 0;
    for (size_t i = 0; i < sizeof(cf); i++) {
        ns += glfall_carry_feed(&c, FMT_CF32, cf + i, 1, split + ns, 16 - ns);
    }
    CHECK(ns == 4 && floats_equal(split, cv, 4) && c.carry_len == 0,
          "cf32 byte-at-a-time feed reassembles frames");
}

static void test_cli_regression(void) {
    GlfallConfig cfg;
    char err[160];

    char *w[] = { "glfall", "--width", "4294967616" };
    CHECK(glfall_cli_parse(3, w, &cfg, err, sizeof(err)) == 2,
          "--width 4294967616 rejected (long to int overflow)");
    char *h[] = { "glfall", "--height", "4294967496" };
    CHECK(glfall_cli_parse(3, h, &cfg, err, sizeof(err)) == 2,
          "--height 4294967496 rejected (long to int overflow)");
    char *f[] = { "glfall", "--fft", "4294968320" };
    CHECK(glfall_cli_parse(3, f, &cfg, err, sizeof(err)) == 2,
          "--fft 4294968320 rejected (long to int overflow)");
    char *r[] = { "glfall", "--rtl", "4294967296" };
    CHECK(glfall_cli_parse(3, r, &cfg, err, sizeof(err)) == 2,
          "--rtl 4294967296 rejected (long to int overflow)");

    char host[256];
    int port = 0;
    CHECK(glfall_parse_host_port("[::1]:1234", host, sizeof(host), &port),
          "bracketed IPv6 [::1]:1234 parses");
    CHECK(strcmp(host, "::1") == 0 && port == 1234,
          "bracketed IPv6 host is ::1 and port is 1234");
    CHECK(!glfall_parse_host_port("[::1:1234", host, sizeof(host), &port),
          "unclosed bracketed IPv6 rejected");
    CHECK(!glfall_parse_host_port("[]:1234", host, sizeof(host), &port),
          "empty bracketed host rejected");
    CHECK(glfall_parse_host_port("pinky:1234", host, sizeof(host), &port) &&
          strcmp(host, "pinky") == 0 && port == 1234,
          "plain host:port still parses");
    CHECK(glfall_parse_host_port("::1:18903", host, sizeof(host), &port) &&
          strcmp(host, "::1") == 0 && port == 18903,
          "unbracketed IPv6 host:port still parses");

    char *vs[] = { "glfall", "--vlf", "--stdin" };
    CHECK(glfall_cli_parse(3, vs, &cfg, err, sizeof(err)) == 0, "--vlf --stdin accepted");
    CHECK(cfg.source == SRC_STDIN && cfg.stdin_format == FMT_S16,
          "--vlf --stdin selects s16 stdin");
    CHECK(fabs(cfg.sample_rate_hz - 96000.0) < 1.0 && cfg.fft_size == 2048,
          "--vlf --stdin applies 96000 Hz / FFT 2048 defaults");

    char *sv[] = { "glfall", "--stdin", "--vlf" };
    CHECK(glfall_cli_parse(3, sv, &cfg, err, sizeof(err)) == 0, "--stdin --vlf accepted");
    CHECK(cfg.source == SRC_STDIN && cfg.stdin_format == FMT_S16,
          "--stdin --vlf selects s16 stdin");

    char *s16[] = { "glfall", "--stdin", "--format", "s16" };
    CHECK(glfall_cli_parse(4, s16, &cfg, err, sizeof(err)) == 0, "--stdin --format s16 parses");
    CHECK(fabs(cfg.sample_rate_hz - 96000.0) < 1.0 && cfg.fft_size == 2048,
          "--stdin --format s16 applies VLF defaults");

    char *s16r[] = { "glfall", "--stdin", "--format", "s16", "--rate", "48000", "--fft", "1024" };
    CHECK(glfall_cli_parse(8, s16r, &cfg, err, sizeof(err)) == 0, "explicit s16 rate/fft parses");
    CHECK(fabs(cfg.sample_rate_hz - 48000.0) < 1.0 && cfg.fft_size == 1024,
          "explicit --rate/--fft override s16 VLF defaults");

    char *u8[] = { "glfall", "--stdin", "--format", "u8" };
    CHECK(glfall_cli_parse(4, u8, &cfg, err, sizeof(err)) == 0, "--stdin --format u8 parses");
    CHECK(fabs(cfg.sample_rate_hz - 2.4e6) < 1.0 && cfg.fft_size == 1024,
          "--stdin u8 keeps RF defaults");

    char *conflict[] = { "glfall", "--sim", "--stdin" };
    CHECK(glfall_cli_parse(3, conflict, &cfg, err, sizeof(err)) == 2,
          "other multi-source combos still rejected");
}

static void test_stdin_flags_unchanged(void) {
    int saved = dup(STDIN_FILENO);
    int pfd[2] = { -1, -1 };
    CHECK(saved >= 0 && pipe(pfd) == 0, "stdin flag test pipe created");
    if (saved < 0 || pfd[0] < 0) {
        if (saved >= 0) close(saved);
        return;
    }
    CHECK(dup2(pfd[0], STDIN_FILENO) == STDIN_FILENO, "pipe installed as stdin");
    close(pfd[0]);

    int before = fcntl(STDIN_FILENO, F_GETFL, 0);
    uint8_t bytes[8] = { 128, 128, 200, 40, 180, 60, 160, 80 };
    CHECK(write(pfd[1], bytes, sizeof(bytes)) == (ssize_t)sizeof(bytes), "wrote stdin test bytes");

    GlfallConfig cfg;
    glfall_config_defaults(&cfg);
    cfg.source = SRC_STDIN;
    cfg.stdin_format = FMT_U8;
    GlfallSource *src = glfall_source_create(&cfg);
    CHECK(src != NULL, "stdin source created for flag test");

    float frame[2048];
    bool got = false;
    for (int i = 0; i < 100 && !got; i++) {
        if (src && glfall_source_read_frame(src, frame, 1024)) got = true;
        else { struct timespec ts = {0, 5000000L}; nanosleep(&ts, NULL); }
    }
    /* Not enough samples for a full 1024 IQ frame; just give the reader time to touch stdin. */
    { struct timespec ts = {0, 80000000L}; nanosleep(&ts, NULL); }
    if (src) glfall_source_destroy(src);

    int after = fcntl(STDIN_FILENO, F_GETFL, 0);
    CHECK(before >= 0 && after == before, "STDIN_FILENO flags unchanged after stdin source");
    CHECK((after & O_NONBLOCK) == (before & O_NONBLOCK),
          "STDIN_FILENO O_NONBLOCK not leaked");

    dup2(saved, STDIN_FILENO);
    close(saved);
    close(pfd[1]);
}

int glfall_run_self_test(void) {
    g_pass = 0;
    g_fail = 0;

    test_fft_complex();
    test_fft_real_vlf();
    test_colormaps();
    test_rtltcp_encoding();
    test_ring_buffer();
    test_cli_and_modes();
    test_periodic_window();
    test_overlap_hop();
    test_percentile_autolevel();
    test_rate_and_vlf_defaults();
    test_carry_framing();
    test_cli_regression();
    test_stdin_flags_unchanged();

    printf("glfall v%s self-test: %d passed, %d failed\n",
           GLFALL_VERSION, g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
