#include "glfall.h"
#include <SDL.h>
#include <GL/gl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

static bool rebuild_pipeline(GlfallConfig *cfg, GlfallSource **src_io,
                             GlfallFFT *fft, GlfallRenderer *ren,
                             float **sample_buf, float **db_buf, uint8_t **rgba_buf) {
    if (*src_io) {
        glfall_source_destroy(*src_io);
        *src_io = NULL;
    }
    glfall_fft_free(fft);
    free(*sample_buf); *sample_buf = NULL;
    free(*db_buf);     *db_buf = NULL;
    free(*rgba_buf);   *rgba_buf = NULL;

    GlfallSource *s = glfall_source_create(cfg);
    if (!s) return false;

    double negotiated = glfall_source_get_rate(s);
    if (negotiated > 0.0) cfg->sample_rate_hz = negotiated;

    bool is_vlf = glfall_source_is_vlf(s);
    if (!glfall_fft_init(fft, cfg->fft_size, is_vlf, cfg->window_type)) {
        glfall_source_destroy(s);
        return false;
    }

    size_t s_floats = is_vlf ? (size_t)cfg->fft_size : (size_t)cfg->fft_size * 2u;
    *sample_buf = (float *)calloc(s_floats, sizeof(float));
    *db_buf     = (float *)calloc((size_t)fft->out_bins, sizeof(float));
    *rgba_buf   = (uint8_t *)calloc((size_t)fft->out_bins * 4u, 1);

    if (!*sample_buf || !*db_buf || !*rgba_buf) {
        glfall_source_destroy(s);
        glfall_fft_free(fft);
        return false;
    }

    if (ren) {
        glfall_render_resize_bins(ren, fft->out_bins);
        glfall_render_clear(ren);
    }

    *src_io = s;
    return true;
}

static bool pipeline_usable(const GlfallConfig *cfg, const GlfallSource *src) {
    if (!src) return false;
    /* USB VLF open is synchronous. A missing capture device leaves the source
       created but disconnected, which is a failed mode switch. */
    if (cfg->source == SRC_VLF_AUDIO && !glfall_source_is_connected(src)) return false;
    return true;
}

static void toggle_rf_vlf(GlfallConfig *cfg, GlfallSource **src_io,
                          GlfallFFT *fft, GlfallRenderer *ren,
                          float **sample_buf, float **db_buf, uint8_t **rgba_buf) {
    GlfallConfig prev = *cfg;
    bool currently_vlf = glfall_source_is_vlf(*src_io);
    if (currently_vlf) {
        cfg->source = cfg->rf_backup_source;
        if (!cfg->rate_explicit) cfg->sample_rate_hz = 2.4e6;
        if (!cfg->fft_explicit)  cfg->fft_size = 1024;
    } else {
        cfg->rf_backup_source = cfg->source;
        cfg->source = (cfg->source == SRC_SIM_RF) ? SRC_SIM_VLF : SRC_VLF_AUDIO;
        if (!cfg->rate_explicit) cfg->sample_rate_hz = 96000.0;
        if (!cfg->fft_explicit)  cfg->fft_size = 2048;
    }

    bool ok = rebuild_pipeline(cfg, src_io, fft, ren, sample_buf, db_buf, rgba_buf);
    if (ok && !pipeline_usable(cfg, *src_io)) ok = false;
    if (ok) return;

    fprintf(stderr, "glfall: mode switch failed; restoring previous pipeline\n");
    *cfg = prev;
    if (!rebuild_pipeline(cfg, src_io, fft, ren, sample_buf, db_buf, rgba_buf) || !*src_io) {
        fprintf(stderr, "glfall: failed to restore previous pipeline\n");
    }
}

static volatile sig_atomic_t g_quit_requested = 0;

static void on_quit_signal(int sig) {
    (void)sig;
    g_quit_requested = 1;
}

static void install_quit_handlers(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_quit_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
}

static bool source_is_live(const GlfallSource *src, const GlfallConfig *cfg) {
    (void)src;
    return cfg->source == SRC_RTL_TCP || cfg->source == SRC_RTL_DIRECT ||
           cfg->source == SRC_STDIN || cfg->source == SRC_VLF_AUDIO;
}

int main(int argc, char **argv) {
    GlfallConfig cfg;
    char err_buf[256];
    int rc = glfall_cli_parse(argc, argv, &cfg, err_buf, sizeof(err_buf));
    if (rc != 0) {
        fprintf(stderr, "glfall: %s\nTry 'glfall --help' for usage.\n", err_buf);
        return rc;
    }

    if (cfg.show_help) {
        glfall_cli_print_help();
        return 0;
    }
    if (cfg.self_test) {
        return glfall_run_self_test();
    }
    if (cfg.list_audio) {
        glfall_list_audio_devices();
        return 0;
    }

    glfall_cmap_init();

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "glfall: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);

    Uint32 win_flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_SHOWN;
    if (cfg.fullscreen) win_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;

    SDL_Window *win = SDL_CreateWindow(
        "glfall - OpenGL SDR & VLF Waterfall",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        cfg.width, cfg.height, win_flags);
    if (!win) {
        fprintf(stderr, "glfall: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    SDL_GLContext glctx = SDL_GL_CreateContext(win);
    if (!glctx) {
        fprintf(stderr, "glfall: SDL_GL_CreateContext failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    SDL_GL_SetSwapInterval(1); /* VSync locked 60 FPS */

    GlfallSource *src = NULL;
    GlfallFFT fft;
    memset(&fft, 0, sizeof(fft));
    float *sample_buf = NULL;
    float *db_buf = NULL;
    uint8_t *rgba_buf = NULL;

    int init_bins = (cfg.source == SRC_SIM_VLF || cfg.source == SRC_VLF_AUDIO)
                    ? (cfg.fft_size / 2) : cfg.fft_size;
    GlfallRenderer *ren = glfall_render_create(init_bins, GLFALL_WATERFALL_ROWS);

    if (!ren || !rebuild_pipeline(&cfg, &src, &fft, ren, &sample_buf, &db_buf, &rgba_buf)) {
        fprintf(stderr, "glfall: failed to initialize DSP/render pipeline\n");
        glfall_render_destroy(ren);
        SDL_GL_DeleteContext(glctx);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    /* Screenshot mode: pre-warm waterfall so the PNG has a rich full history, then save & exit */
    if (cfg.screenshot_path[0] != '\0') {
        bool is_vlf = glfall_source_is_vlf(src);
        int warm_rows = cfg.height + 64;
        if (warm_rows > GLFALL_WATERFALL_ROWS - 16) warm_rows = GLFALL_WATERFALL_ROWS - 16;
        bool live = source_is_live(src, &cfg);
        int got_rows = 0;
        Uint32 warm_t0 = SDL_GetTicks();
        const Uint32 warm_timeout_ms = 2500;
        while (got_rows < warm_rows) {
            if (glfall_source_read_frame(src, sample_buf, cfg.fft_size)) {
                if (is_vlf) {
                    glfall_fft_compute_real(&fft, sample_buf, cfg.dc_remove, cfg.avg_alpha, db_buf);
                } else {
                    glfall_fft_compute_complex(&fft, sample_buf, cfg.dc_remove, cfg.avg_alpha, db_buf);
                }
                glfall_cmap_row(cfg.cmap, db_buf, fft.out_bins, cfg.min_db, cfg.max_db, rgba_buf);
                glfall_render_push_row(ren, rgba_buf, fft.out_bins);
                got_rows++;
                continue;
            }
            if (!live) break;
            if (SDL_GetTicks() - warm_t0 >= warm_timeout_ms) break;
            SDL_Delay(5);
        }

        int dw = cfg.width, dh = cfg.height;
        SDL_GL_GetDrawableSize(win, &dw, &dh);
        char status_txt[160];
        glfall_source_status_text(src, status_txt, sizeof(status_txt));
        GlfallFrameInfo fi;
        memset(&fi, 0, sizeof(fi));
        fi.win_w = dw;
        fi.win_h = dh;
        fi.fps = 60.0;
        fi.status_text = status_txt;
        fi.is_vlf = is_vlf;
        fi.connected = glfall_source_is_connected(src);

        glfall_render_frame(ren, &cfg, &fft, db_buf, &fi);
        glFinish();
        bool saved = glfall_save_png_gl(cfg.screenshot_path, dw, dh);
        SDL_GL_SwapWindow(win);

        glfall_source_destroy(src);
        glfall_fft_free(&fft);
        glfall_render_destroy(ren);
        free(sample_buf);
        free(db_buf);
        free(rgba_buf);
        SDL_GL_DeleteContext(glctx);
        SDL_DestroyWindow(win);
        SDL_Quit();

        if (!saved) {
            fprintf(stderr, "glfall: failed to save screenshot to %s\n", cfg.screenshot_path);
            return 1;
        }
        return 0;
    }

    install_quit_handlers();

    bool running = true;
    int mouse_x = 0, mouse_y = 0;
    bool mouse_in = false;
    Uint64 perf_freq = SDL_GetPerformanceFrequency();
    Uint64 fps_t0 = SDL_GetPerformanceCounter();
    int fps_frames = 0;
    double fps = 60.0;

    while (running) {
        if (g_quit_requested) running = false;
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                running = false;
            } else if (ev.type == SDL_WINDOWEVENT) {
                if (ev.window.event == SDL_WINDOWEVENT_LEAVE) mouse_in = false;
                else if (ev.window.event == SDL_WINDOWEVENT_ENTER) mouse_in = true;
            } else if (ev.type == SDL_MOUSEMOTION) {
                mouse_x = ev.motion.x;
                mouse_y = ev.motion.y;
                mouse_in = true;
            } else if (ev.type == SDL_MOUSEWHEEL) {
                if (!glfall_source_is_vlf(src)) {
                    double step = cfg.sample_rate_hz * 0.05;
                    cfg.center_freq_hz += (double)ev.wheel.y * step;
                    if (cfg.center_freq_hz < 100e3) cfg.center_freq_hz = 100e3;
                    glfall_source_set_freq(src, cfg.center_freq_hz);
                    glfall_fft_reset_peak(&fft);
                } else {
                    double nyq = cfg.sample_rate_hz * 0.5;
                    double cur = (cfg.vlf_max_hz > 100.0) ? cfg.vlf_max_hz : nyq;
                    cur *= (ev.wheel.y > 0) ? 0.85 : 1.18;
                    if (cur < 1000.0) cur = 1000.0;
                    if (cur >= nyq) cur = 0.0;
                    cfg.vlf_max_hz = cur;
                }
            } else if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) {
                int dw = 1, dh = 1;
                SDL_GL_GetDrawableSize(win, &dw, &dh);
                double clicked_f = 0.0;
                if (!glfall_source_is_vlf(src) &&
                    glfall_render_mouse_to_freq(&cfg, dw, dh, ev.button.x, ev.button.y, false, &clicked_f)) {
                    if (clicked_f >= 100e3) {
                        cfg.center_freq_hz = clicked_f;
                        glfall_source_set_freq(src, cfg.center_freq_hz);
                        glfall_fft_reset_peak(&fft);
                    }
                }
            } else if (ev.type == SDL_KEYDOWN) {
                SDL_Keycode k = ev.key.keysym.sym;
                if (k == SDLK_ESCAPE || k == SDLK_q) {
                    running = false;
                } else if (k == SDLK_1) {
                    cfg.view_mode = VIEW_BOTH;
                } else if (k == SDLK_2) {
                    cfg.view_mode = VIEW_WATERFALL_ONLY;
                } else if (k == SDLK_3) {
                    cfg.view_mode = VIEW_SPECTRUM_ONLY;
                } else if (k == SDLK_h) {
                    cfg.hud_enabled = !cfg.hud_enabled;
                } else if (k == SDLK_f) {
                    cfg.fullscreen = !cfg.fullscreen;
                    SDL_SetWindowFullscreen(win, cfg.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                } else if (k == SDLK_c) {
                    cfg.cmap = (GlfallColormap)((cfg.cmap + 1) % CMAP_COUNT);
                } else if (k == SDLK_p) {
                    cfg.peak_hold = !cfg.peak_hold;
                    if (cfg.peak_hold) glfall_fft_reset_peak(&fft);
                } else if (k == SDLK_SPACE) {
                    cfg.paused = !cfg.paused;
                } else if (k == SDLK_a) {
                    glfall_fft_auto_level(fft.avg_db, fft.out_bins, &cfg.min_db, &cfg.max_db,
                                          glfall_source_is_vlf(src), cfg.sample_rate_hz);
                } else if (k == SDLK_LEFTBRACKET) {
                    cfg.min_db -= 3.0f;
                    if (cfg.min_db < -135.0f) cfg.min_db = -135.0f;
                } else if (k == SDLK_RIGHTBRACKET) {
                    cfg.min_db += 3.0f;
                    if (cfg.min_db > cfg.max_db - 10.0f) cfg.min_db = cfg.max_db - 10.0f;
                } else if (k == SDLK_MINUS) {
                    cfg.max_db -= 3.0f;
                    if (cfg.max_db < cfg.min_db + 10.0f) cfg.max_db = cfg.min_db + 10.0f;
                } else if (k == SDLK_EQUALS || k == SDLK_PLUS) {
                    cfg.max_db += 3.0f;
                    if (cfg.max_db > 15.0f) cfg.max_db = 15.0f;
                } else if (k == SDLK_LEFT || k == SDLK_RIGHT) {
                    if (!glfall_source_is_vlf(src)) {
                        double step = cfg.sample_rate_hz * 0.10;
                        cfg.center_freq_hz += (k == SDLK_RIGHT) ? step : -step;
                        if (cfg.center_freq_hz < 100e3) cfg.center_freq_hz = 100e3;
                        glfall_source_set_freq(src, cfg.center_freq_hz);
                        glfall_fft_reset_peak(&fft);
                    }
                } else if (k == SDLK_m || k == SDLK_v) {
                    toggle_rf_vlf(&cfg, &src, &fft, ren, &sample_buf, &db_buf, &rgba_buf);
                }
            }
        }

        bool is_vlf = glfall_source_is_vlf(src);
        if (!cfg.paused) {
            if (glfall_source_read_frame(src, sample_buf, cfg.fft_size)) {
                if (is_vlf) {
                    glfall_fft_compute_real(&fft, sample_buf, cfg.dc_remove, cfg.avg_alpha, db_buf);
                } else {
                    glfall_fft_compute_complex(&fft, sample_buf, cfg.dc_remove, cfg.avg_alpha, db_buf);
                }
                glfall_cmap_row(cfg.cmap, db_buf, fft.out_bins, cfg.min_db, cfg.max_db, rgba_buf);
                glfall_render_push_row(ren, rgba_buf, fft.out_bins);
            }
        }

        int dw = 1, dh = 1;
        SDL_GL_GetDrawableSize(win, &dw, &dh);

        char status_txt[160];
        glfall_source_status_text(src, status_txt, sizeof(status_txt));

        GlfallFrameInfo fi;
        fi.win_w = dw;
        fi.win_h = dh;
        fi.mouse_x = mouse_x;
        fi.mouse_y = mouse_y;
        fi.mouse_in_window = mouse_in;
        fi.fps = fps;
        fi.status_text = status_txt;
        fi.is_vlf = is_vlf;
        fi.connected = glfall_source_is_connected(src);

        glfall_render_frame(ren, &cfg, &fft, db_buf, &fi);
        SDL_GL_SwapWindow(win);

        fps_frames++;
        Uint64 now = SDL_GetPerformanceCounter();
        double dt = (double)(now - fps_t0) / (double)perf_freq;
        if (dt >= 0.5) {
            fps = (double)fps_frames / dt;
            fps_frames = 0;
            fps_t0 = now;
        }
    }

    glfall_source_destroy(src);
    glfall_fft_free(&fft);
    glfall_render_destroy(ren);
    free(sample_buf);
    free(db_buf);
    free(rgba_buf);
    SDL_GL_DeleteContext(glctx);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
