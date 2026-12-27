#pragma once
#include <stddef.h>
#include <stdint.h>

// Called synchronously while the shell holds the window and the upload is
// mapped. No GPU address escapes the renderer or crosses the Blood ABI.
typedef struct {
    float scale, sidebar, margin;
    uint32_t phase;
    float nav_y; // Selected row center in logical pixels from the top, zero to disable.
} PpWave;

static inline int pp_wave_same_layout(const PpWave *a, const PpWave *b) {
    return b && a->scale == b->scale && a->margin == b->margin && a->sidebar == b->sidebar;
}

int32_t pp_draw_wave(uint8_t *dst, uint32_t pitch, uint32_t w, uint32_t h, const PpWave *wave);

enum { PP_WAVE_MAX_RECTS = 10 };

typedef struct {
    uint32_t x0, y0, x1, y1;
} PpWaveRect;

typedef struct {
    uint32_t origin, limit, group_start, group_end;
} PpWaveTile;

// Animated X samples precede the static Y samples and rounded sheet spans.
typedef struct {
    float extent, scale;
    uint32_t reset, corner_start;
    float nav_depth;
} PpWaveFrame;

typedef struct {
    PpWaveFrame frame;
    uint32_t rect_count;
    float inv_extent, corner_span;
    PpWaveTile tiles[PP_WAVE_MAX_RECTS];
} PpWaveHeader;

typedef struct {
    float p, fade, sa, ca, sb, cb, sc, cc;
} PpWaveAxis;

typedef struct {
    PpWaveAxis axis;
    uint32_t start, end;
} PpWaveRow;

static inline size_t pp_wave_bytes(uint32_t w, uint32_t h) {
    return sizeof(PpWaveHeader) + w * sizeof(PpWaveAxis) + h * sizeof(PpWaveRow);
}

static inline void pp_wave_dispatch_grid(uint32_t total_groups, uint32_t *gx, uint32_t *gy) {
    if (total_groups <= 65535u) {
        *gx = total_groups;
        *gy = 1u;
    } else {
        *gx = 32768u;
        *gy = (total_groups + 32767u) / 32768u;
    }
}

const uint8_t *pp_wave_palette(void);
int32_t pp_wave_valid(uint32_t w, uint32_t h, const PpWave *wave);
uint32_t pp_wave_active_cols(uint32_t w, const PpWave *wave);
uint32_t pp_wave_rects(uint32_t w, uint32_t h, const PpWave *wave, const PpWave *previous,
                       PpWaveRect out[PP_WAVE_MAX_RECTS]);
uint32_t pp_wave_prepare(void *dst, uint32_t w, uint32_t h, const PpWave *wave,
                         const PpWave *surface_prev, int buffer_reset);
void pp_wave_inputs(void *dst, uint32_t w, uint32_t h, const PpWave *wave, const PpWave *previous);
