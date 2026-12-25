#include "pp_win.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

// Fixed 8x8 Bayer ranks. Each threshold controls a 2x2 block of device pixels.
static const uint8_t bayer[8][8] = {
    { 0,32, 8,40, 2,34,10,42}, {48,16,56,24,50,18,58,26},
    {12,44, 4,36,14,46, 6,38}, {60,28,52,20,62,30,54,22},
    { 3,35,11,43, 1,33, 9,41}, {51,19,59,27,49,17,57,25},
    {15,47, 7,39,13,45, 5,37}, {63,31,55,23,61,29,53,21}
};

static inline float bell(const float *table, float t) {
    int index = (int)(fabsf(t) * 256.f);
    return index < 1024 ? table[index] : 0.f;
}

static void wave(uint8_t *mask, int cols, int rows, int w, int h, float q) {
    float table[1024];
    for (int i = 0; i < 1024; ++i) table[i] = expf(-(i*i / 65536.f));
    float shift = sinf(q), offset = sinf(q + .6f);
    for (int x = 0; x < cols; ++x) {
        float u = (2*x + 1) * 9.9f / w;
        float a = 65 + 48*cosf(1.28f*u + .45f*shift) + 22*sinf(.56f*u - q);
        float b = 244 + 60*sinf(1.17f*u - 1 + .48f*offset) + 25*cosf(.41f*u + q);
        float c = 467 + 64*cosf(1.12f*u + .64f*shift) + 44*sinf(.54f*u - q + .15f);
        float d = 650 + 60*cosf(.98f*u + .6f*shift) + 28*sinf(.45f*u + q);
        float spread = 1.f / (65 + 12*sinf(u + q));
        for (int y = 0; y < rows; ++y) {
            float v = (2*y + 1) * 640.f / h;
            float t = (v-c)*spread;
            float peak = .53f*bell(table,t) + .17f*bell(table,(t-1.34f)*2.15f);
            float top = .36f*bell(table,(v-a)*.018f);
            float middle = .32f*bell(table,(v-b)*.017f);
            float bottom = .40f*bell(table,(v-d)*.016f);
            if (top > peak) peak = top;
            if (middle > peak) peak = middle;
            if (bottom > peak) peak = bottom;
            mask[y*cols+x] = (.033f+peak)*64.f > bayer[y&7][x&7]+.5f;
        }
    }
}

static uint32_t ink(int level) {
    unsigned r = 23 + (23*level+128)/256;
    unsigned g = 21 + (19*level+128)/256;
    unsigned b = 27 + (27*level+128)/256;
    return 0xff000000u | (b<<16) | (g<<8) | r;
}

// Blur only the backdrop inside the rounded sheet. For doubled pixels the
// binomial kernel [1 4 6 4 1] reduces to [5 10 1] or [1 10 5] on the cell grid.
int32_t pp_win_background(uint8_t *rgba, size_t cap, uint32_t width, uint32_t height,
                          float scale, float sidebar, float margin, uint32_t phase_ms) {
    if (!rgba || !width || !height || width > 16384 || height > 16384 ||
        !(scale > 0 && scale <= 32) || !(sidebar >= 0 && sidebar <= 16384) ||
        !(margin >= 0 && margin <= 16384) || cap < (size_t)width*height*4) return 0;
    int w = (int)width, h = (int)height;
    int cols = (w+1)/2, rows = (h+1)/2;
    uint8_t *mask = malloc((size_t)cols*rows + cols);
    if (!mask) return 0;
    uint8_t *vertical = mask + cols*rows;
    wave(mask, cols, rows, w, h, (phase_ms % 32000) * (6.28318530718f / 32000.f));
    uint32_t palette[257];
    for (int i = 0; i <= 256; ++i) palette[i] = ink(i);
    const float edge = margin * scale;
    const float left = sidebar * scale;
    const float fade = 64.f * scale;
    for (int y = 0; y < h; ++y) {
        const uint8_t *mid = mask + (y/2)*cols;
        const uint8_t *above = y < 2 ? mid : mid-cols;
        const uint8_t *below = y/2+1 < rows ? mid+cols : mid;
        int up = (y&1) ? 1 : 5;
        float py = y+.5f, gap = fminf(py, h-py) - edge;
        float radius = 14*scale, inset = 0;
        if (gap >= 0 && gap < radius) inset = radius - sqrtf(gap*(2*radius-gap));
        int start = gap < 0 ? w : (int)(left + inset + .5f);
        int end = (int)(w - edge - inset + .5f);
        float strength = .62f;
        float v = py/h;
        if (v > .45f) strength += .38f*fminf(1.f,(v-.45f)/.15f);
        if (v > .86f) strength -= .48f*fminf(1.f,(v-.86f)/.10f);
        int menu = (int)(strength*256+.5f);
        if (start < end) {
            for (int j = 0; j < cols; ++j)
                vertical[j] = up*above[j] + 10*mid[j] + (6-up)*below[j];
        }
        for (int x = 0; x < w; ++x) {
            int j = x/2;
            int level = mid[j] ? 256 : 0;
            // Fade the menu tint out before the sheet, including the exposed
            // strips above and below it. Both pixels share the cell's weight.
            float distance = left - (2*j + 1);
            if (level && menu < 256 && distance > 0) {
                float t = fminf(1.f, distance / fade);
                level -= (int)((256-menu)*t*t*(3.f-2.f*t) + .5f);
            }
            if (x >= start && x < end) {
                int a = (x&1) ? 1 : 5;
                level = a*vertical[j ? j-1 : j] + 10*vertical[j] +
                        (6-a)*vertical[j+1 < cols ? j+1 : j];
            }
            uint32_t color = palette[level];
            memcpy(rgba + ((size_t)y*w+x)*4, &color, 4);
        }
    }
    free(mask);
    return 1;
}
