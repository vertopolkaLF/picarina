#pragma once
#include <stdint.h>

// Called synchronously while the shell holds the window and the upload is
// mapped. No GPU address escapes the renderer or crosses the Blood ABI.
typedef struct {
    float scale, sidebar, margin;
    uint32_t phase;
} PpWave;

int32_t pp_draw_wave(uint8_t *dst, uint32_t pitch, uint32_t w, uint32_t h, const PpWave *wave);
