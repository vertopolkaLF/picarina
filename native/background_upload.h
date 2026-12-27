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

// Animated X samples precede the static Y samples and rounded sheet spans.
typedef struct {
    float extent, scale;
    uint32_t reset, corner_start;
    float nav_depth;
} PpWaveFrame;

typedef struct {
    float p, fade, sa, ca, sb, cb, sc, cc;
} PpWaveAxis;

typedef struct {
    PpWaveAxis axis;
    uint32_t start, end;
} PpWaveRow;

static inline size_t pp_wave_bytes(uint32_t w, uint32_t h) {
    return sizeof(PpWaveFrame) + w * sizeof(PpWaveAxis) + h * sizeof(PpWaveRow);
}

const uint8_t *pp_wave_palette(void);
int32_t pp_wave_valid(uint32_t w, uint32_t h, const PpWave *wave);
void pp_wave_inputs(void *dst, uint32_t w, uint32_t h, const PpWave *wave, const PpWave *previous);
