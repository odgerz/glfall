#ifndef GLFALL_H
#define GLFALL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GLFALL_VERSION "1.0.0"
#define GLFALL_MAX_FFT 4096
#define GLFALL_MIN_FFT 512
#define GLFALL_WATERFALL_ROWS 1024
#define GLFALL_RING_SAMPLES (1u << 19) /* 524288 complex or real floats */

typedef enum {
    VIEW_BOTH = 0,
    VIEW_WATERFALL_ONLY = 1,
    VIEW_SPECTRUM_ONLY = 2
} GlfallViewMode;

typedef enum {
    SRC_SIM_RF = 0,
    SRC_SIM_VLF = 1,
    SRC_RTL_TCP = 2,
    SRC_RTL_DIRECT = 3,
    SRC_STDIN = 4,
    SRC_VLF_AUDIO = 5
} GlfallSourceKind;

typedef enum {
    FMT_U8 = 0,
    FMT_CF32 = 1,
    FMT_S16 = 2
} GlfallSampleFormat;

typedef enum {
    CMAP_PHOSPHOR = 0,
    CMAP_PLASMA = 1,
    CMAP_AMBER = 2,
    CMAP_ICE = 3,
    CMAP_VIRIDIS = 4,
    CMAP_MONO = 5,
    CMAP_COUNT = 6
} GlfallColormap;

typedef enum {
    WIN_HANN = 0,
    WIN_BLACKMAN_HARRIS = 1
} GlfallWindowType;

typedef struct {
    GlfallSourceKind source;
    GlfallSourceKind rf_backup_source;
    bool source_explicit;

    char tcp_host[256];
    int tcp_port;

    int rtl_index;
    GlfallSampleFormat stdin_format;

    char vlf_device[256];
    bool vlf_device_set;
    double vlf_max_hz; /* 0 = auto Fs/2 */
    double vlf_min_hz; /* crop below this in VLF (0 = show down to DC) */

    double center_freq_hz;
    double sample_rate_hz;
    bool rate_explicit;
    double gain_db;
    bool auto_gain;

    int fft_size;
    bool fft_explicit;
    GlfallWindowType window_type;
    bool dc_remove;

    GlfallColormap cmap;
    GlfallViewMode view_mode;
    bool hud_enabled;
    bool fullscreen;
    bool peak_hold;
    bool paused;

    float min_db;
    float max_db;
    float avg_alpha;

    int width;
    int height;

    bool list_audio;
    bool self_test;
    bool show_help;
    char screenshot_path[512];
} GlfallConfig;

/* ---- FFT (src/fft.c) ---- */
typedef struct {
    int size;
    bool is_real;
    GlfallWindowType win_type;
    float *window;
    float window_gain;
    float *re;
    float *im;
    float *avg_db;
    float *peak_db;
    bool avg_init;
    int out_bins;
} GlfallFFT;

bool glfall_fft_init(GlfallFFT *fft, int size, bool is_real, GlfallWindowType win_type);
void glfall_fft_free(GlfallFFT *fft);
void glfall_fft_reset_peak(GlfallFFT *fft);
void glfall_fft_compute_complex(GlfallFFT *fft, const float *iq_interleaved,
                                bool dc_remove, float avg_alpha, float *out_db);
void glfall_fft_compute_real(GlfallFFT *fft, const float *samples,
                             bool dc_remove, float avg_alpha, float *out_db);
void glfall_fft_auto_level(const float *db, int n, float *min_db, float *max_db,
                           bool vlf_mode, double sample_rate_hz);
bool glfall_is_valid_fft_size(int size);

/* ---- Colormap (src/colormap.c) ---- */
typedef struct {
    uint8_t r, g, b, a;
} GlfallRGBA;

void glfall_cmap_init(void);
const char *glfall_cmap_name(GlfallColormap cm);
bool glfall_cmap_parse(const char *name, GlfallColormap *out);
GlfallRGBA glfall_cmap_lookup(GlfallColormap cm, float norm_t);
GlfallRGBA glfall_cmap_db_to_rgba(GlfallColormap cm, float db, float min_db, float max_db);
void glfall_cmap_row(GlfallColormap cm, const float *db, int n,
                     float min_db, float max_db, uint8_t *rgba_out);

/* ---- Ring Buffer & Sources (src/source.c) ---- */
typedef struct {
    float *data;
    uint32_t capacity; /* in floats (power of two) */
    uint32_t mask;
    uint32_t head;
    uint32_t tail;
    uint64_t dropped;
    void *mutex; /* pthread_mutex_t* */
} GlfallRing;

bool glfall_ring_init(GlfallRing *r, uint32_t capacity_pow2);
void glfall_ring_free(GlfallRing *r);
void glfall_ring_clear(GlfallRing *r);
uint32_t glfall_ring_available(GlfallRing *r);
uint32_t glfall_ring_push(GlfallRing *r, const float *src, uint32_t count);
uint32_t glfall_ring_pop(GlfallRing *r, float *dst, uint32_t count);
/* Copy n_frames floats from the tail without requiring a full consume, then
   advance the tail by hop_frames (hop == n_frames is a normal pop; hop == n/2
   is 50% overlap). Returns n_frames on success, 0 if fewer than n_frames are
   available. Thread-safe with the ring mutex. */
uint32_t glfall_ring_peek_hop(GlfallRing *r, float *dst, uint32_t n_frames, uint32_t hop_frames);

/* rtl_tcp 5-byte big-endian command encoder */
enum {
    RTLTCP_CMD_SET_FREQ = 0x01,
    RTLTCP_CMD_SET_RATE = 0x02,
    RTLTCP_CMD_SET_GAIN_MODE = 0x03,
    RTLTCP_CMD_SET_GAIN = 0x04,
    RTLTCP_CMD_SET_FREQ_CORR = 0x05
};

void glfall_rtltcp_encode_cmd(uint8_t cmd, uint32_t param, uint8_t out[5]);

/* Partial-read carry: keeps up to 7 leftover bytes so odd/short reads never
   drop a byte or desynchronize I/Q framing.
   Frame sizes: u8 IQ = 2 bytes, s16 real = 2 bytes, cf32 IQ = 8 bytes. */
typedef struct {
    uint8_t carry[8];
    size_t carry_len;
} GlfallByteCarry;

void glfall_carry_init(GlfallByteCarry *c);
/* Append `n` bytes, convert every complete sample/frame into floats, and keep
   any trailing partial frame in `c`. Returns the number of floats written. */
size_t glfall_carry_feed(GlfallByteCarry *c, GlfallSampleFormat fmt,
                        const uint8_t *data, size_t n,
                        float *out, size_t out_cap);

typedef struct GlfallSource GlfallSource;

GlfallSource *glfall_source_create(const GlfallConfig *cfg);
void glfall_source_destroy(GlfallSource *src);
bool glfall_source_is_vlf(const GlfallSource *src);
double glfall_source_get_rate(const GlfallSource *src);
bool glfall_source_is_connected(const GlfallSource *src);
void glfall_source_status_text(const GlfallSource *src, char *buf, size_t cap);
/* Fills out_samples with fft_size complex pairs (2*fft_size floats) for RF,
   or fft_size real floats for VLF. Returns true if a new frame was produced. */
bool glfall_source_read_frame(GlfallSource *src, float *out_samples, int fft_size);
bool glfall_source_set_freq(GlfallSource *src, double freq_hz);
bool glfall_source_set_gain(GlfallSource *src, bool auto_gain, double gain_db);
void glfall_list_audio_devices(void);

/* ---- Font (src/font.c) ---- */
void glfall_font_draw(float x, float y, float scale, const char *text,
                      float r, float g, float b, float a);
void glfall_font_draw_box(float x, float y, float scale, const char *text,
                          float r, float g, float b, float a,
                          float bg_a);
float glfall_font_measure(float scale, const char *text);

/* ---- Renderer (src/render.c) ---- */
typedef struct GlfallRenderer GlfallRenderer;

GlfallRenderer *glfall_render_create(int fft_bins, int history_rows);
void glfall_render_destroy(GlfallRenderer *ren);
void glfall_render_resize_bins(GlfallRenderer *ren, int fft_bins);
void glfall_render_clear(GlfallRenderer *ren);
void glfall_render_push_row(GlfallRenderer *ren, const uint8_t *rgba_row, int bins);

typedef struct {
    int win_w;
    int win_h;
    int mouse_x;
    int mouse_y;
    bool mouse_in_window;
    double fps;
    const char *status_text;
    bool is_vlf;
    bool connected;
} GlfallFrameInfo;

void glfall_render_frame(GlfallRenderer *ren, const GlfallConfig *cfg,
                         const GlfallFFT *fft, const float *cur_db,
                         const GlfallFrameInfo *info);
/* Convert mouse X in window to frequency in Hz. Returns true if inside plot area. */
bool glfall_render_mouse_to_freq(const GlfallConfig *cfg, int win_w, int win_h,
                                 int mx, int my, bool is_vlf, double *out_freq_hz);
/* Visible frequency span and texture U range. VLF honors vlf_min_hz / vlf_max_hz. */
void glfall_display_span(const GlfallConfig *cfg, bool is_vlf,
                         double *f_start, double *f_end,
                         float *u_min, float *u_max);
/* Inclusive bin window [bin0, bin1] covering the visible span. */
void glfall_display_bin_window(const GlfallConfig *cfg, bool is_vlf, int out_bins,
                               int *bin0, int *bin1);
bool glfall_save_png_gl(const char *path, int w, int h);

/* ---- CLI (src/cli.c) ---- */
void glfall_config_defaults(GlfallConfig *cfg);
/* Returns 0 on success, 2 on invalid args */
int glfall_cli_parse(int argc, char **argv, GlfallConfig *cfg, char *err_buf, size_t err_cap);
void glfall_cli_print_help(void);
bool glfall_parse_host_port(const char *spec, char *host_out, size_t host_cap, int *port_out);

/* ---- Self-test (src/selftest.c) ---- */
int glfall_run_self_test(void);

#endif /* GLFALL_H */
