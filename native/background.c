#include "pp_win.h"
#include "background_upload.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "wave_field.h"

int32_t pp_win_background(uint8_t *rgba, size_t cap, uint32_t width, uint32_t height,
                          float scale, float sidebar, float margin, uint32_t phase_ms, float nav_y) {
    if (width > 16384 || height > 16384 || cap < (size_t)width * height * 4) return 0;
    return pp_draw_wave(rgba, width * 4, width, height, &(PpWave){scale, sidebar, margin, phase_ms, nav_y});
}

uint32_t pp_win_upload_wave(uint64_t host, uint32_t image, uint32_t w, uint32_t h,
                            float scale, float sidebar, float margin, uint32_t phase, float nav_y) {
#ifdef PP_DIRECT_WAVE
    extern uint32_t pp_ui_upload_wave(uint64_t, uint32_t, uint32_t, uint32_t, const PpWave *);
    return pp_ui_upload_wave(host, image, w, h, &(PpWave){scale, sidebar, margin, phase, nav_y});
#else
    (void)host; (void)image; (void)w; (void)h;
    (void)scale; (void)sidebar; (void)margin; (void)phase; (void)nav_y;
    return 0;
#endif
}

int32_t pp_wave_valid(uint32_t w, uint32_t h, const PpWave *wave) {
    return wave && w && h && w <= 16384 && h <= 16384 &&
           wave->scale > 0 && wave->scale <= 32 &&
           wave->sidebar >= 0 && wave->sidebar <= 16384 &&
           wave->margin >= 0 && wave->margin <= 16384;
}

// Index zero is the flat sheet backing. Both ramps share one R8 texture.
static uint32_t palette[256];
static atomic_int palette_ready = 0;

static uint32_t blend_ink(unsigned from, unsigned to, unsigned step, unsigned count) {
    uint32_t rgba = 0xff000000u;
    for (int shift = 16; shift >= 0; shift -= 8) {
        unsigned a = (from >> shift) & 255, b = (to >> shift) & 255;
        rgba |= ((a * (count - step) + b * step + count / 2) / count) << (16 - shift);
    }
    return rgba;
}

const uint8_t *pp_wave_palette(void) {
    if (atomic_load(&palette_ready) == 2) return (const uint8_t *)palette;
    int expected = 0;
    if (atomic_compare_exchange_strong(&palette_ready, &expected, 1)) {
        static const struct { unsigned level, rgb; } stops[] = {
            {1,   0x090810}, {44,  0x2e213e}, {112, 0x684e78},
            {186, 0xb16b91}, {255, 0xe89bb7}
        };
        for (unsigned k = 1; k < sizeof(stops) / sizeof(stops[0]); ++k) {
            unsigned lo = stops[k-1].level, hi = stops[k].level;
            for (unsigned i = lo; i <= hi; ++i)
                palette[i] = blend_ink(stops[k-1].rgb, stops[k].rgb, i - lo, hi - lo);
        }
        for (unsigned i = WAVE_GLASS; i < 256; ++i)
            palette[i] = blend_ink(0x111219, 0x422445, i - WAVE_GLASS, WAVE_GLASS_RANGE);
        palette[0] = palette[WAVE_GLASS];
        atomic_store(&palette_ready, 2);
    } else {
        while (atomic_load(&palette_ready) != 2) {}
    }
    return (const uint8_t *)palette;
}

static float wave_extent(int h, float scale) {
    return fminf(590.f, .73f * h / scale);
}

static const float sheet_fade_width = 140.f;

// Keep the corner clear of the sidebar wave even on narrow surfaces.
static uint32_t wave_corner_start(uint32_t w, const PpWave *wave) {
    float available = w - (wave->sidebar + sheet_fade_width) * wave->scale;
    return w - (uint32_t)fmaxf(0.f, fminf(270.f * wave->scale, available));
}

static void wave_columns(PpWaveAxis *cols, int w, const PpWave *wave) {
    float q = (wave->phase % 32000) * (6.28318530718f / 32000.f);
    float drift = .6f * sinf(q);
    for (int x = 0; x < w; ++x) {
        float u = (x + .5f) / wave->scale;
        float a = WAVE_AX * u - 2.f * q + drift;
        float b = WAVE_BX * u + 3.f * q + 1.2f;
        float c = WAVE_CX * u + 4.f * q - drift;
        float fade = wave_clamp(1.f - (u - wave->sidebar) / sheet_fade_width);
        fade *= fade * (3.f - 2.f * fade);
        cols[x] = (PpWaveAxis){u, fade, sinf(a), cosf(a), sinf(b), cosf(b), sinf(c), cosf(c)};
    }
}

static PpWaveRow wave_geometry(int y, int w, int h, const PpWave *wave) {
    float py = y + .5f;
    float edge = wave->margin * wave->scale;
    float radius = 14.f * wave->scale;
    // Allow a device pixel underneath the antialiased rounded sheet edge.
    float gap = fminf(py, h - py) - edge - 1.f;
    float inset = gap >= 0 && gap < radius ? radius - sqrtf(gap * (2 * radius - gap)) : 0.f;
    float left = wave->sidebar * wave->scale;
    float d = (h - py) / wave->scale;
    float a = WAVE_AY * d - 1.f, b = WAVE_BY * d, c = WAVE_CY * d;
    // Let the raised parts cross behind the last navigation items, with
    // enough contrast left for their labels on the shorter layout.
    float nav_end = h < 580.f * wave->scale ? 316.f : 371.f;
    float fade = .66f + .34f * wave_clamp((py / wave->scale - nav_end) / 46.f);
    return (PpWaveRow){
        .axis = {d, fade, sinf(a), cosf(a), sinf(b), cosf(b), sinf(c), cosf(c)},
        .start = gap < 0 ? w : (int)(left + inset + 1.5f),
        .end = (int)fmaxf(0.f, w - edge - inset - .5f)
    };
}

static float wave_nav_depth(uint32_t h, const PpWave *wave) {
    return wave->nav_y > 0.f ? h / wave->scale - wave->nav_y : -100.f;
}

void pp_wave_inputs(void *dst, uint32_t w, uint32_t h, const PpWave *wave, const PpWave *previous) {
    _Static_assert(sizeof(PpWaveFrame) == 20 && sizeof(PpWaveAxis) == 32 && sizeof(PpWaveRow) == 40,
                   "Wave shader offsets");
    bool reset = !pp_wave_same_layout(wave, previous);
    PpWaveFrame *frame = dst;
    *frame = (PpWaveFrame){wave_extent(h, wave->scale), wave->scale, reset, wave_corner_start(w, wave),
                           wave_nav_depth(h, wave)};
    PpWaveAxis *cols = (PpWaveAxis *)(frame + 1);
    wave_columns(cols, w, wave);
    if (!reset) return;
    PpWaveRow *rows = (PpWaveRow *)(cols + w);
    for (uint32_t y = 0; y < h; ++y) rows[y] = wave_geometry(y, w, h, wave);
}

int32_t pp_draw_wave(uint8_t *rgba, uint32_t pitch, uint32_t width, uint32_t height, const PpWave *wave) {
    if (!rgba || !pp_wave_valid(width, height, wave) || pitch < width * 4) return 0;
    pp_wave_palette();
    enum { STACK_COLS = 2048 };
    PpWaveAxis stack[STACK_COLS];
    PpWaveAxis *cols = width <= STACK_COLS ? stack : malloc(width * sizeof(*cols));
    if (!cols) return 0;
    float extent = wave_extent(height, wave->scale);
    float nav_depth = wave_nav_depth(height, wave);
    uint32_t corner_start = wave_corner_start(width, wave);
    wave_columns(cols, width, wave);
    for (uint32_t y = 0; y < height; ++y) {
        PpWaveRow row = wave_geometry(y, width, height, wave);
        uint32_t split = y < height / 2 ? corner_start : width;
        PpWaveAxis top = split < width ? wave_geometry(height - 1 - y, width, height, wave).axis : row.axis;
        uint8_t *out = rgba + (size_t)y * pitch;
        for (uint32_t x = 0; x < width;) {
            bool sheet = x >= row.start && x < row.end;
            bool corner = x >= split;
            if (sheet && !corner && cols[x].fade == 0.f) {
                // A fresh CPU buffer still needs the solid backing on each row.
                for (; x < row.end && x < split; ++x) memcpy(out + x * 4, palette, 4);
                continue;
            }
            unsigned index = wave_index(cols[corner ? width - 1 - x : x], corner ? top : row.axis,
                                        extent, wave->scale, sheet, corner ? width - split : 0, nav_depth);
            memcpy(out + x * 4, &palette[index], 4);
            ++x;
        }
    }
    if (cols != stack) free(cols);
    return 1;
}
