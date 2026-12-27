// Adapted from Blood pkg/ui/win/d3d12_win.c, Copyright (c) 2026 Anomaly
// SPDX-License-Identifier: MIT
#define MAX_QUADS          4096u
#define MAX_TRIS           4096u
#define MAX_GLYPHS         32768u
#define MAX_CLIPS          16384u
_Static_assert(MAX_CLIPS == UI_CLIP_CAP, "MAX_CLIPS must match ui_clips.h UI_CLIP_CAP");
#define MAX_STROKES        4096u
#define MAX_IMAGE_INSTS    1024u
#define MAX_IMAGES         256u
#define MAX_IMAGE_DIM      16384u

static uint64_t now_us(void) {
    static _Thread_local LARGE_INTEGER freq = { 0 };
    if (freq.QuadPart <= 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER ctr = { 0 };
    if (!QueryPerformanceCounter(&ctr) || freq.QuadPart <= 0 || ctr.QuadPart <= 0) return 0uLL;
    uint64_t ticks = (uint64_t)ctr.QuadPart;
    uint64_t f = (uint64_t)freq.QuadPart;
    return (ticks / f) * 1000000uLL + ((ticks % f) * 1000000uLL) / f;
}

// -----------------------------------------------------------------------------
