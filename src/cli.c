#include "glfall.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void glfall_config_defaults(GlfallConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->source = SRC_SIM_RF;
    cfg->rf_backup_source = SRC_SIM_RF;
    cfg->tcp_port = 1234;
    cfg->rtl_index = 0;
    cfg->stdin_format = FMT_U8;

    cfg->center_freq_hz = 100.0e6;
    cfg->sample_rate_hz = 2.4e6;
    cfg->gain_db = 0.0;
    cfg->auto_gain = true;

    cfg->fft_size = 1024;
    cfg->window_type = WIN_HANN;
    cfg->dc_remove = true;

    cfg->cmap = CMAP_PLASMA;
    cfg->view_mode = VIEW_BOTH;
    cfg->hud_enabled = true;
    cfg->fullscreen = false;
    cfg->peak_hold = false;
    cfg->paused = false;

    cfg->min_db = -95.0f;
    cfg->max_db = -20.0f;
    cfg->avg_alpha = 0.35f;

    cfg->width = 1280;
    cfg->height = 720;
}

bool glfall_parse_host_port(const char *spec, char *host_out, size_t host_cap, int *port_out) {
    if (!spec || !host_out || host_cap < 2 || !port_out) return false;

    const char *host_begin = spec;
    const char *colon = NULL;

    if (spec[0] == '[') {
        const char *close = strchr(spec, ']');
        if (!close || close == spec + 1) return false; /* unclosed or empty */
        if (close[1] != ':' || close[2] == '\0') return false;
        host_begin = spec + 1;
        colon = close; /* host is [host_begin, close) */
    } else {
        colon = strrchr(spec, ':');
        if (!colon || colon == spec || colon[1] == '\0') return false;
    }

    size_t hlen = (size_t)(colon - host_begin);
    if (hlen == 0 || hlen >= host_cap) return false;

    for (size_t i = 0; i < hlen; i++) {
        unsigned char ch = (unsigned char)host_begin[i];
        if (isspace(ch) || ch == '[' || ch == ']') return false;
    }

    const char *port_str = (spec[0] == '[') ? (colon + 2) : (colon + 1);
    char *end = NULL;
    errno = 0;
    long port = strtol(port_str, &end, 10);
    if (errno == ERANGE || !end || end == port_str || *end != '\0' || port < 1 || port > 65535) return false;

    memcpy(host_out, host_begin, hlen);
    host_out[hlen] = '\0';
    *port_out = (int)port;
    return true;
}

static bool parse_double_strict(const char *s, double *out) {
    if (!s || !s[0] || !out) return false;
    char *end = NULL;
    double v = strtod(s, &end);
    if (!end || end == s || !isfinite(v)) return false;
    /* Optional k/M/G suffix */
    if (*end == 'k' || *end == 'K') { v *= 1e3; end++; }
    else if (*end == 'm' || *end == 'M') { v *= 1e6; end++; }
    else if (*end == 'g' || *end == 'G') { v *= 1e9; end++; }
    if (*end != '\0') return false;
    *out = v;
    return true;
}

static bool parse_int_strict(const char *s, int *out) {
    if (!s || !s[0] || !out) return false;
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (!end || end == s || *end != '\0') return false;
    if (errno == ERANGE || v < (long)INT_MIN || v > (long)INT_MAX) return false;
    *out = (int)v;
    return true;
}

static void set_err(char *buf, size_t cap, const char *msg) {
    if (buf && cap > 0) snprintf(buf, cap, "%s", msg);
}

int glfall_cli_parse(int argc, char **argv, GlfallConfig *cfg, char *err_buf, size_t err_cap) {
    glfall_config_defaults(cfg);
    if (err_buf && err_cap > 0) err_buf[0] = '\0';

    int source_count = 0;
    bool saw_vlf = false;
    bool saw_stdin = false;
    bool wf_only = false;
    bool sp_only = false;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];

        if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            cfg->show_help = true;
            return 0;
        } else if (strcmp(a, "--self-test") == 0) {
            cfg->self_test = true;
        } else if (strcmp(a, "--list-audio") == 0) {
            cfg->list_audio = true;
        } else if (strcmp(a, "--sim") == 0) {
            cfg->source = SRC_SIM_RF;
            cfg->source_explicit = true;
            source_count++;
        } else if (strcmp(a, "--sim-vlf") == 0) {
            cfg->source = SRC_SIM_VLF;
            cfg->source_explicit = true;
            source_count++;
        } else if (strcmp(a, "--tcp") == 0) {
            if (i + 1 >= argc) {
                set_err(err_buf, err_cap, "--tcp requires host:port");
                return 2;
            }
            if (!glfall_parse_host_port(argv[++i], cfg->tcp_host, sizeof(cfg->tcp_host), &cfg->tcp_port)) {
                set_err(err_buf, err_cap, "Invalid --tcp host:port");
                return 2;
            }
            cfg->source = SRC_RTL_TCP;
            cfg->source_explicit = true;
            source_count++;
        } else if (strcmp(a, "--rtl") == 0) {
            cfg->source = SRC_RTL_DIRECT;
            cfg->source_explicit = true;
            source_count++;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                int idx = 0;
                if (!parse_int_strict(argv[i + 1], &idx) || idx < 0 || idx > 64) {
                    set_err(err_buf, err_cap, "Invalid --rtl device index");
                    return 2;
                }
                cfg->rtl_index = idx;
                i++;
            }
        } else if (strcmp(a, "--stdin") == 0) {
            cfg->source = SRC_STDIN;
            cfg->source_explicit = true;
            saw_stdin = true;
            source_count++;
        } else if (strcmp(a, "--format") == 0) {
            if (i + 1 >= argc) {
                set_err(err_buf, err_cap, "--format requires u8|cf32|s16");
                return 2;
            }
            const char *f = argv[++i];
            if (strcmp(f, "u8") == 0) cfg->stdin_format = FMT_U8;
            else if (strcmp(f, "cf32") == 0) cfg->stdin_format = FMT_CF32;
            else if (strcmp(f, "s16") == 0) cfg->stdin_format = FMT_S16;
            else {
                set_err(err_buf, err_cap, "Invalid --format (use u8, cf32, or s16)");
                return 2;
            }
        } else if (strcmp(a, "--vlf") == 0) {
            cfg->source = SRC_VLF_AUDIO;
            cfg->source_explicit = true;
            saw_vlf = true;
            source_count++;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                snprintf(cfg->vlf_device, sizeof(cfg->vlf_device), "%s", argv[++i]);
                cfg->vlf_device_set = true;
            }
        } else if (strcmp(a, "--vlf-min-hz") == 0) {
            if (i + 1 >= argc) {
                set_err(err_buf, err_cap, "--vlf-min-hz requires frequency in Hz");
                return 2;
            }
            double v = 0.0;
            if (!parse_double_strict(argv[++i], &v) || v < 0.0 || v > 10000.0) {
                set_err(err_buf, err_cap, "Invalid --vlf-min-hz (0..10000)");
                return 2;
            }
            cfg->vlf_min_hz = v;
        } else if (strcmp(a, "--vlf-max") == 0) {
            if (i + 1 >= argc) {
                set_err(err_buf, err_cap, "--vlf-max requires frequency in Hz");
                return 2;
            }
            double v = 0.0;
            if (!parse_double_strict(argv[++i], &v) || v < 200.0 || v > 500000.0) {
                set_err(err_buf, err_cap, "Invalid --vlf-max Hz");
                return 2;
            }
            cfg->vlf_max_hz = v;
        } else if (strcmp(a, "--freq") == 0) {
            if (i + 1 >= argc) {
                set_err(err_buf, err_cap, "--freq requires Hz");
                return 2;
            }
            double v = 0.0;
            if (!parse_double_strict(argv[++i], &v) || v < 0.0 || v > 6.0e9) {
                set_err(err_buf, err_cap, "Invalid --freq value");
                return 2;
            }
            cfg->center_freq_hz = v;
        } else if (strcmp(a, "--rate") == 0) {
            if (i + 1 >= argc) {
                set_err(err_buf, err_cap, "--rate requires Hz");
                return 2;
            }
            double v = 0.0;
            if (!parse_double_strict(argv[++i], &v) || v < 8000.0 || v > 20.0e6) {
                set_err(err_buf, err_cap, "Invalid --rate value");
                return 2;
            }
            cfg->sample_rate_hz = v;
            cfg->rate_explicit = true;
        } else if (strcmp(a, "--gain") == 0) {
            if (i + 1 >= argc) {
                set_err(err_buf, err_cap, "--gain requires dB or 'auto'");
                return 2;
            }
            const char *g = argv[++i];
            if (strcmp(g, "auto") == 0) {
                cfg->auto_gain = true;
            } else {
                double v = 0.0;
                if (!parse_double_strict(g, &v) || v < 0.0 || v > 60.0) {
                    set_err(err_buf, err_cap, "Invalid --gain dB (0..60 or auto)");
                    return 2;
                }
                cfg->auto_gain = false;
                cfg->gain_db = v;
            }
        } else if (strcmp(a, "--fft") == 0) {
            if (i + 1 >= argc) {
                set_err(err_buf, err_cap, "--fft requires 512|1024|2048|4096");
                return 2;
            }
            int sz = 0;
            if (!parse_int_strict(argv[++i], &sz) || !glfall_is_valid_fft_size(sz)) {
                set_err(err_buf, err_cap, "Invalid --fft size (must be 512, 1024, 2048, or 4096)");
                return 2;
            }
            cfg->fft_size = sz;
            cfg->fft_explicit = true;
        } else if (strcmp(a, "--cmap") == 0) {
            if (i + 1 >= argc) {
                set_err(err_buf, err_cap, "--cmap requires colormap name");
                return 2;
            }
            GlfallColormap cm;
            if (!glfall_cmap_parse(argv[++i], &cm)) {
                set_err(err_buf, err_cap, "Invalid --cmap (phosphor|plasma|amber|ice|viridis|mono)");
                return 2;
            }
            cfg->cmap = cm;
        } else if (strcmp(a, "--waterfall-only") == 0) {
            wf_only = true;
            cfg->view_mode = VIEW_WATERFALL_ONLY;
        } else if (strcmp(a, "--spectrum-only") == 0) {
            sp_only = true;
            cfg->view_mode = VIEW_SPECTRUM_ONLY;
        } else if (strcmp(a, "--no-hud") == 0) {
            cfg->hud_enabled = false;
        } else if (strcmp(a, "--fullscreen") == 0) {
            cfg->fullscreen = true;
        } else if (strcmp(a, "--width") == 0) {
            if (i + 1 >= argc) {
                set_err(err_buf, err_cap, "--width requires pixels");
                return 2;
            }
            int w = 0;
            if (!parse_int_strict(argv[++i], &w) || w < 320 || w > 7680) {
                set_err(err_buf, err_cap, "Invalid --width (320..7680)");
                return 2;
            }
            cfg->width = w;
        } else if (strcmp(a, "--height") == 0) {
            if (i + 1 >= argc) {
                set_err(err_buf, err_cap, "--height requires pixels");
                return 2;
            }
            int h = 0;
            if (!parse_int_strict(argv[++i], &h) || h < 200 || h > 4320) {
                set_err(err_buf, err_cap, "Invalid --height (200..4320)");
                return 2;
            }
            cfg->height = h;
        } else if (strcmp(a, "--screenshot") == 0) {
            if (i + 1 >= argc) {
                set_err(err_buf, err_cap, "--screenshot requires output PNG path");
                return 2;
            }
            snprintf(cfg->screenshot_path, sizeof(cfg->screenshot_path), "%s", argv[++i]);
        } else {
            char msg[160];
            snprintf(msg, sizeof(msg), "Unknown argument: %s", a);
            set_err(err_buf, err_cap, msg);
            return 2;
        }
    }

    if (wf_only && sp_only) {
        set_err(err_buf, err_cap, "Conflicting flags: --waterfall-only and --spectrum-only");
        return 2;
    }

    /* Allow --vlf + --stdin together (forces s16 real stdin), reject other multi-source combos */
    if (source_count > 1) {
        if (saw_vlf && saw_stdin && source_count == 2) {
            cfg->source = SRC_STDIN;
            cfg->stdin_format = FMT_S16;
        } else {
            set_err(err_buf, err_cap, "Conflicting input sources specified");
            return 2;
        }
    }

    /* Apply VLF defaults if user did not explicitly set --rate or --fft.
       stdin s16 is real VLF audio, including --vlf --stdin. */
    bool stdin_vlf = (cfg->source == SRC_STDIN && cfg->stdin_format == FMT_S16);
    if (cfg->source == SRC_SIM_VLF || cfg->source == SRC_VLF_AUDIO || stdin_vlf) {
        if (!cfg->rate_explicit) cfg->sample_rate_hz = 96000.0;
        if (!cfg->fft_explicit) cfg->fft_size = 2048;
    }

    /* Remember RF source for live M/V switching */
    if (cfg->source != SRC_SIM_VLF && cfg->source != SRC_VLF_AUDIO && !stdin_vlf) {
        cfg->rf_backup_source = cfg->source;
    } else {
        cfg->rf_backup_source = SRC_SIM_RF;
    }

    return 0;
}

void glfall_cli_print_help(void) {
    printf(
        "glfall v%s - Bare-metal OpenGL 2.1 RF & VLF Waterfall + FFT Spectrum\n"
        "\n"
        "Usage: glfall [OPTIONS]\n"
        "\n"
        "Input Sources:\n"
        "  --sim                    Synthetic 2.4 MHz RF band (default)\n"
        "  --sim-vlf                Synthetic VLF band (sferics, whistlers, NWC/NPM/NAA/NLK)\n"
        "  --tcp <host:port>        Over-LAN rtl_tcp IQ stream with live tuning\n"
        "  --rtl [index]            Direct local RTL-SDR dongle via rtl_sdr pipe\n"
        "  --stdin                  Read raw IQ/audio from stdin\n"
        "  --format <u8|cf32|s16>   Sample format for --stdin (default: u8)\n"
        "  --vlf [dev|index]        USB audio card VLF capture via SDL2 audio\n"
        "  --vlf-max <hz>           Upper frequency zoom for VLF mode (default: Fs/2)\n"
        "  --vlf-min-hz <hz>        Crop VLF display below this frequency (0..10000, default 0)\n"
        "  --list-audio             List detected audio capture devices and exit\n"
        "\n"
        "Tuning & DSP:\n"
        "  --freq <hz>              Center frequency in Hz (supports k/M/G suffix, default 100M)\n"
        "  --rate <hz>              Sample rate in Hz (default 2.4M RF / 96k VLF)\n"
        "  --gain <db|auto>         RF tuner gain in dB or 'auto' (default: auto)\n"
        "  --fft <512|1024|2048|4096>  FFT size (default: 1024 RF / 2048 VLF)\n"
        "\n"
        "Display & Minimalist Mode:\n"
        "  --cmap <name>            phosphor|plasma|amber|ice|viridis|mono (default: plasma)\n"
        "  --waterfall-only         100%% GPU waterfall view (no top spectrum)\n"
        "  --spectrum-only          100%% FFT spectrum view (no waterfall)\n"
        "  --no-hud                 Zero-burn-in mode: strip ALL static HUD/grid/labels\n"
        "  --fullscreen             Launch in fullscreen desktop mode\n"
        "  --width <px>             Window width (default: 1280)\n"
        "  --height <px>            Window height (default: 720)\n"
        "\n"
        "Diagnostics:\n"
        "  --screenshot <path.png>  Pre-warm waterfall, render one PNG, and exit\n"
        "  --self-test              Run built-in DSP/protocol/CLI self-test suite\n"
        "  -h, --help               Show this help\n"
        "\n"
        "Hotkeys:\n"
        "  1 / 2 / 3   Both / Waterfall-Only / Spectrum-Only\n"
        "  H           Toggle HUD completely OFF/ON (zero burn-in)\n"
        "  F           Toggle Fullscreen\n"
        "  C           Cycle colormap\n"
        "  M / V       Switch between RF and VLF mode\n"
        "  P           Toggle peak-hold trace\n"
        "  A           Auto-level dB floor/ceiling\n"
        "  [ / ]       Adjust dB floor   |   - / +   Adjust dB ceiling\n"
        "  Left/Right  Step RF center frequency (or mouse wheel / click)\n"
        "  Space       Pause/resume      |   Esc/Q   Quit\n",
        GLFALL_VERSION);
}
