#include "glfall.h"
#include <ctype.h>
#include <math.h>
#include <string.h>

typedef struct {
    float pos;
    uint8_t r, g, b;
} ColorStop;

static GlfallRGBA g_lut[CMAP_COUNT][256];
static bool g_lut_ready = false;

static const char *g_cmap_names[CMAP_COUNT] = {
    "phosphor",
    "plasma",
    "amber",
    "ice",
    "viridis",
    "mono"
};

static void build_ramp(GlfallRGBA out[256], const ColorStop *stops, int count) {
    for (int i = 0; i < 256; i++) {
        float t = (float)i / 255.0f;
        int s = 0;
        while (s + 1 < count && t > stops[s + 1].pos) {
            s++;
        }
        if (s + 1 >= count) {
            out[i].r = stops[count - 1].r;
            out[i].g = stops[count - 1].g;
            out[i].b = stops[count - 1].b;
            out[i].a = 255;
        } else {
            float span = stops[s + 1].pos - stops[s].pos;
            float f = (span > 1e-6f) ? ((t - stops[s].pos) / span) : 0.0f;
            if (f < 0.0f) f = 0.0f;
            if (f > 1.0f) f = 1.0f;
            out[i].r = (uint8_t)(stops[s].r + f * (stops[s + 1].r - stops[s].r) + 0.5f);
            out[i].g = (uint8_t)(stops[s].g + f * (stops[s + 1].g - stops[s].g) + 0.5f);
            out[i].b = (uint8_t)(stops[s].b + f * (stops[s + 1].b - stops[s].b) + 0.5f);
            out[i].a = 255;
        }
    }
}

void glfall_cmap_init(void) {
    if (g_lut_ready) return;

    static const ColorStop s_phosphor[] = {
        { 0.00f,   2,   8,   4 },
        { 0.25f,   4,  38,  16 },
        { 0.50f,  12, 118,  44 },
        { 0.75f,  64, 218,  96 },
        { 0.92f, 180, 255, 170 },
        { 1.00f, 245, 255, 245 }
    };
    static const ColorStop s_plasma[] = {
        { 0.00f,   4,   3,  16 },
        { 0.20f,  26,  10,  78 },
        { 0.42f,  98,  20, 148 },
        { 0.65f, 198,  52, 120 },
        { 0.85f, 248, 152,  52 },
        { 1.00f, 255, 248, 196 }
    };
    static const ColorStop s_amber[] = {
        { 0.00f,   8,   4,   1 },
        { 0.28f,  52,  22,   3 },
        { 0.56f, 155,  72,   8 },
        { 0.82f, 245, 158,  24 },
        { 1.00f, 255, 240, 175 }
    };
    static const ColorStop s_ice[] = {
        { 0.00f,   3,   8,  20 },
        { 0.28f,   8,  36,  86 },
        { 0.58f,  18, 124, 188 },
        { 0.84f, 108, 224, 248 },
        { 1.00f, 245, 255, 255 }
    };
    static const ColorStop s_viridis[] = {
        { 0.00f,  16,   4,  34 },
        { 0.25f,  59,  82, 139 },
        { 0.50f,  33, 145, 140 },
        { 0.75f,  94, 201,  98 },
        { 1.00f, 253, 231,  37 }
    };
    static const ColorStop s_mono[] = {
        { 0.00f,   0,   0,   0 },
        { 0.50f, 118, 118, 118 },
        { 1.00f, 255, 255, 255 }
    };

    build_ramp(g_lut[CMAP_PHOSPHOR], s_phosphor, (int)(sizeof(s_phosphor) / sizeof(s_phosphor[0])));
    build_ramp(g_lut[CMAP_PLASMA],   s_plasma,   (int)(sizeof(s_plasma)   / sizeof(s_plasma[0])));
    build_ramp(g_lut[CMAP_AMBER],    s_amber,    (int)(sizeof(s_amber)    / sizeof(s_amber[0])));
    build_ramp(g_lut[CMAP_ICE],      s_ice,      (int)(sizeof(s_ice)      / sizeof(s_ice[0])));
    build_ramp(g_lut[CMAP_VIRIDIS],  s_viridis,  (int)(sizeof(s_viridis)  / sizeof(s_viridis[0])));
    build_ramp(g_lut[CMAP_MONO],     s_mono,     (int)(sizeof(s_mono)     / sizeof(s_mono[0])));
    g_lut_ready = true;
}

const char *glfall_cmap_name(GlfallColormap cm) {
    if ((int)cm < 0 || cm >= CMAP_COUNT) return "plasma";
    return g_cmap_names[cm];
}

bool glfall_cmap_parse(const char *name, GlfallColormap *out) {
    if (!name || !out) return false;
    char low[32];
    size_t len = strlen(name);
    if (len == 0 || len >= sizeof(low)) return false;
    for (size_t i = 0; i < len; i++) {
        low[i] = (char)tolower((unsigned char)name[i]);
    }
    low[len] = '\0';
    for (int i = 0; i < CMAP_COUNT; i++) {
        if (strcmp(low, g_cmap_names[i]) == 0) {
            *out = (GlfallColormap)i;
            return true;
        }
    }
    return false;
}

GlfallRGBA glfall_cmap_lookup(GlfallColormap cm, float norm_t) {
    if (!g_lut_ready) glfall_cmap_init();
    if ((int)cm < 0 || cm >= CMAP_COUNT) cm = CMAP_PLASMA;
    if (!isfinite(norm_t) || norm_t <= 0.0f) return g_lut[cm][0];
    if (norm_t >= 1.0f) return g_lut[cm][255];
    int idx = (int)(norm_t * 255.0f + 0.5f);
    if (idx < 0) idx = 0;
    if (idx > 255) idx = 255;
    return g_lut[cm][idx];
}

GlfallRGBA glfall_cmap_db_to_rgba(GlfallColormap cm, float db, float min_db, float max_db) {
    if (!isfinite(db) || !isfinite(min_db) || !isfinite(max_db)) {
        return glfall_cmap_lookup(cm, 0.0f);
    }
    float span = max_db - min_db;
    if (span < 1e-3f) span = 1.0f;
    float t = (db - min_db) / span;
    return glfall_cmap_lookup(cm, t);
}

void glfall_cmap_row(GlfallColormap cm, const float *db, int n,
                     float min_db, float max_db, uint8_t *rgba_out) {
    if (!g_lut_ready) glfall_cmap_init();
    if (!db || !rgba_out || n <= 0) return;
    if ((int)cm < 0 || cm >= CMAP_COUNT) cm = CMAP_PLASMA;

    float span = max_db - min_db;
    if (!isfinite(span) || span < 1e-3f) span = 1.0f;
    float inv_span = 255.0f / span;

    for (int i = 0; i < n; i++) {
        float v = db[i];
        int idx = 0;
        if (isfinite(v)) {
            float f = (v - min_db) * inv_span;
            if (f <= 0.0f) idx = 0;
            else if (f >= 255.0f) idx = 255;
            else idx = (int)(f + 0.5f);
        }
        GlfallRGBA c = g_lut[cm][idx];
        rgba_out[4 * i + 0] = c.r;
        rgba_out[4 * i + 1] = c.g;
        rgba_out[4 * i + 2] = c.b;
        rgba_out[4 * i + 3] = 255;
    }
}
