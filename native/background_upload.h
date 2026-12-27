#pragma once
#include <stddef.h>
#include <stdint.h>

// Called synchronously while the shell holds the window and the upload is
// mapped. No GPU address escapes the renderer or crosses the Blood ABI.
typedef struct {
    float scale, sidebar, margin;
    uint32_t phase;
} PpWave;

int32_t pp_draw_wave(uint8_t *dst, uint32_t pitch, uint32_t w, uint32_t h, const PpWave *wave);

// Layout shared with wave.hlsl. The graphics path uploads only 1D tables.
typedef struct {
    float bell[1024];
    struct { float a, b, d; uint32_t rank; } cutoffs[64];
} PpWaveTables;

typedef struct {
    float center;
    uint32_t start, end, menu;
} PpWaveRow;

static inline size_t pp_wave_bytes(uint32_t w, uint32_t h) {
    return sizeof(PpWaveTables) + ((w + 1) / 2) * 6 * sizeof(float) + h * sizeof(PpWaveRow);
}

const uint8_t *pp_wave_palette(void);
int32_t pp_wave_valid(uint32_t w, uint32_t h, const PpWave *wave);
void pp_wave_inputs(void *dst, uint32_t w, uint32_t h, const PpWave *wave, const PpWave *previous);
