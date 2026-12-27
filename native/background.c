#include "pp_win.h"
#include "background_upload.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

// Fixed 8x8 Bayer ranks. Each threshold controls a 2x2 block of device pixels.
static const uint8_t bayer[8][8] = {
    { 0,32, 8,40, 2,34,10,42}, {48,16,56,24,50,18,58,26},
    {12,44, 4,36,14,46, 6,38}, {60,28,52,20,62,30,54,22},
    { 3,35,11,43, 1,33, 9,41}, {51,19,59,27,49,17,57,25},
    {15,47, 7,39,13,45, 5,37}, {63,31,55,23,61,29,53,21}
};

// Keep the streaming scratch buffers on the stack up to 4K widths (cols <= 2048)
// so steady animation frames perform zero heap allocations.
enum { STACK_COLS = 2048 };

static float g_bell[1024];
static uint32_t g_palette[257];
// Exact inverted distance cutoffs for single-bell waves (top/middle/bottom)
// indexed by Bayer cell [y&7][x&7]. Zero means that rank can never pass.
static float g_lim_a[8][8];
static float g_lim_b[8][8];
static float g_lim_d[8][8];
static atomic_int g_tables_ready = 0;

static uint32_t ink(int level) {
    unsigned r = 23 + (23 * level + 128) / 256;
    unsigned g = 21 + (19 * level + 128) / 256;
    unsigned b = 27 + (27 * level + 128) / 256;
    return 0xff000000u | (b << 16) | (g << 8) | r;
}

static float bell_cutoff(float weight, float thresh) {
    int max_idx = -1;
    for (int i = 0; i < 1024; ++i) {
        if ((.033f + weight * g_bell[i]) * 64.f > thresh) {
            max_idx = i;
        } else {
            break;
        }
    }
    // Scaling by 1/256 is exact in IEEE-754 so fabsf(x) < (max_idx+1)/256
    // matches (int)(fabsf(x)*256) <= max_idx bit-for-bit.
    return max_idx >= 0 ? (float)(max_idx + 1) * (1.f / 256.f) : 0.f;
}

static void init_tables(void) {
    if (atomic_load_explicit(&g_tables_ready, memory_order_acquire) == 2) return;
    int expected = 0;
    if (atomic_compare_exchange_strong_explicit(
            &g_tables_ready, &expected, 1,
            memory_order_acq_rel, memory_order_acquire)) {
        for (int i = 0; i < 1024; ++i) {
            g_bell[i] = expf(-(i * i / 65536.f));
        }
        for (int i = 0; i <= 256; ++i) {
            g_palette[i] = ink(i);
        }
        for (int r = 0; r < 8; ++r) {
            for (int c = 0; c < 8; ++c) {
                float thresh = (float)bayer[r][c] + .5f;
                g_lim_a[r][c] = bell_cutoff(.36f, thresh);
                g_lim_b[r][c] = bell_cutoff(.32f, thresh);
                g_lim_d[r][c] = bell_cutoff(.40f, thresh);
            }
        }
        atomic_store_explicit(&g_tables_ready, 2, memory_order_release);
    } else {
        while (atomic_load_explicit(&g_tables_ready, memory_order_acquire) != 2) {}
    }
}

static inline float bell(float t) {
    int index = (int)(fabsf(t) * 256.f);
    return index < 1024 ? g_bell[index] : 0.f;
}

typedef struct {
    float min_a, max_a;
    float min_b, max_b;
    float min_c, max_c;
    float min_d, max_d;
} WaveBounds;

static WaveBounds wave_columns(int cols, int w, float q,
                               float *ca, float *cb, float *cc,
                               float *cd, float *cspread) {
    const float shift = sinf(q);
    const float offset = sinf(q + .6f);
    const float shift45 = .45f * shift;
    const float off48 = .48f * offset;
    const float shift64 = .64f * shift;
    const float shift60 = .6f * shift;
    WaveBounds b = { 1e9f, -1e9f, 1e9f, -1e9f, 1e9f, -1e9f, 1e9f, -1e9f };
    for (int x = 0; x < cols; ++x) {
        float u = (2 * x + 1) * 9.9f / w;
        float a = 65 + 48 * cosf(1.28f * u + shift45) + 22 * sinf(.56f * u - q);
        float mb = 244 + 60 * sinf(1.17f * u - 1 + off48) + 25 * cosf(.41f * u + q);
        float c = 467 + 64 * cosf(1.12f * u + shift64) + 44 * sinf(.54f * u - q + .15f);
        float d = 650 + 60 * cosf(.98f * u + shift60) + 28 * sinf(.45f * u + q);
        ca[x] = a;
        cb[x] = mb;
        cc[x] = c;
        cd[x] = d;
        cspread[x] = 1.f / (65 + 12 * sinf(u + q));
        if (a < b.min_a) b.min_a = a;
        if (a > b.max_a) b.max_a = a;
        if (mb < b.min_b) b.min_b = mb;
        if (mb > b.max_b) b.max_b = mb;
        if (c < b.min_c) b.min_c = c;
        if (c > b.max_c) b.max_c = c;
        if (d < b.min_d) b.min_d = d;
        if (d > b.max_d) b.max_d = d;
    }
    return b;
}

static inline void mark_wave(uint8_t *out, int cols, float v, float kscale,
                             const float *centers, const float lim[8]) {
    int x = 0;
    for (; x + 8 <= cols; x += 8) {
        for (int k = 0; k < 8; ++k)
            out[x + k] |= (uint8_t)(fabsf((v - centers[x + k]) * kscale) < lim[k]);
    }
    for (; x < cols; ++x)
        out[x] |= (uint8_t)(fabsf((v - centers[x]) * kscale) < lim[x & 7]);
}

static void wave_row(uint8_t *out, int cols, int y, int h,
                     const WaveBounds *wb,
                     const float *ca, const float *cb, const float *cc,
                     const float *cd, const float *cspread) {
    const float v = (2 * y + 1) * 640.f / h;
    const int by = y & 7;
    const uint8_t *br = bayer[by];
    // Skip entire wave bands whose support cannot reach this row.
    const int has_a = (v > wb->min_a - 223.f) && (v < wb->max_a + 223.f);
    const int has_b = (v > wb->min_b - 236.f) && (v < wb->max_b + 236.f);
    const int has_c = (v > wb->min_c - 309.f) && (v < wb->max_c + 309.f);
    const int has_d = (v > wb->min_d - 251.f) && (v < wb->max_d + 251.f);

    // Phase 1: branchless single-bell waves + fixed Bayer rank<=1 hits,
    // unrolled by 8 so the periodic Bayer cutoffs stay in registers.
    uint8_t base_hit[8];
    for (int k = 0; k < 8; ++k) base_hit[k] = (uint8_t)(br[k] <= 1u);
    int x = 0;
    for (; x + 8 <= cols; x += 8) {
        for (int k = 0; k < 8; ++k) out[x + k] = base_hit[k];
    }
    for (; x < cols; ++x) out[x] = base_hit[x & 7];

    if (has_a) mark_wave(out, cols, v, .018f, ca, g_lim_a[by]);
    if (has_b) mark_wave(out, cols, v, .017f, cb, g_lim_b[by]);
    if (has_d) mark_wave(out, cols, v, .016f, cd, g_lim_d[by]);

    // Phase 2: dual-bell main wave only on rows inside its vertical support
    // and only for cells not already lit and with reachable Bayer rank (< 47).
    if (!has_c) return;
    for (x = 0; x < cols; ++x) {
        if (out[x]) continue;
        const unsigned rank = br[x & 7];
        if (rank >= 47u) continue;
        const float t = (v - cc[x]) * cspread[x];
        if (fabsf(t) < 4.f) {
            float peak = .53f * bell(t);
            float t2 = (t - 1.34f) * 2.15f;
            if (fabsf(t2) < 4.f) peak += .17f * bell(t2);
            if ((.033f + peak) * 64.f > (float)rank + .5f) {
                out[x] = 1;
            }
        }
    }
}

static inline uint32_t sharp_faded_color(uint8_t on, int j, const float *cfade, int menu) {
    if (!on) return g_palette[0];
    float t = cfade[j];
    int level = 256 - (int)((256 - menu) * t * t * (3.f - 2.f * t) + .5f);
    return g_palette[level];
}

static void fill_sharp_span(uint8_t *row_out, int x0, int x1, const uint8_t *mid,
                            int fade_cols, const float *cfade, int menu) {
    if (x0 >= x1) return;
    const uint32_t c_off = g_palette[0];
    const uint32_t c_on = g_palette[256];
    const int fade_end = (menu < 256) ? fade_cols * 2 : 0;

    if (x0 < fade_end) {
        int fx1 = x1 < fade_end ? x1 : fade_end;
        if (x0 & 1) {
            uint32_t c = sharp_faded_color(mid[x0 >> 1], x0 >> 1, cfade, menu);
            memcpy(row_out + (size_t)x0 * 4, &c, 4);
            ++x0;
        }
        int pair_end = fx1 & ~1;
        for (int x = x0; x < pair_end; x += 2) {
            int j = x >> 1;
            uint32_t c = sharp_faded_color(mid[j], j, cfade, menu);
            uint64_t pair = (uint64_t)c | ((uint64_t)c << 32);
            memcpy(row_out + (size_t)x * 4, &pair, 8);
        }
        if (pair_end > x0) x0 = pair_end;
        if (x0 < fx1) {
            uint32_t c = sharp_faded_color(mid[x0 >> 1], x0 >> 1, cfade, menu);
            memcpy(row_out + (size_t)x0 * 4, &c, 4);
            ++x0;
        }
        if (x0 >= x1) return;
    }

    if (x0 & 1) {
        uint32_t c = mid[x0 >> 1] ? c_on : c_off;
        memcpy(row_out + (size_t)x0 * 4, &c, 4);
        ++x0;
    }
    const uint64_t pair_off = (uint64_t)c_off | ((uint64_t)c_off << 32);
    const uint64_t pair_on = (uint64_t)c_on | ((uint64_t)c_on << 32);
    int pair_end = x1 & ~1;
    for (int x = x0; x < pair_end; x += 2) {
        uint64_t pair = mid[x >> 1] ? pair_on : pair_off;
        memcpy(row_out + (size_t)x * 4, &pair, 8);
    }
    if (pair_end > x0) x0 = pair_end;
    if (x0 < x1) {
        uint32_t c = mid[x0 >> 1] ? c_on : c_off;
        memcpy(row_out + (size_t)x0 * 4, &c, 4);
    }
}

static void fill_blur_span(uint8_t *row_out, int x0, int x1, int cols,
                           const uint8_t *vertical) {
    while (x0 < x1 && (x0 < 2 || (x0 & 1))) {
        int j = x0 >> 1;
        int a = (x0 & 1) ? 1 : 5;
        int level = a * vertical[j ? j - 1 : j] + 10 * vertical[j] +
                    (6 - a) * vertical[j + 1 < cols ? j + 1 : j];
        uint32_t c = g_palette[level];
        memcpy(row_out + (size_t)x0 * 4, &c, 4);
        ++x0;
    }
    int pair_end = x1 & ~1;
    if (pair_end > (cols - 1) * 2) pair_end = (cols - 1) * 2;
    for (int x = x0; x < pair_end; x += 2) {
        int j = x >> 1;
        int vl = vertical[j - 1];
        int vm10 = 10 * vertical[j];
        int vr = vertical[j + 1];
        uint32_t c0 = g_palette[5 * vl + vm10 + vr];
        uint32_t c1 = g_palette[vl + vm10 + 5 * vr];
        uint64_t pair = (uint64_t)c0 | ((uint64_t)c1 << 32);
        memcpy(row_out + (size_t)x * 4, &pair, 8);
    }
    if (pair_end > x0) x0 = pair_end;
    while (x0 < x1) {
        int j = x0 >> 1;
        int a = (x0 & 1) ? 1 : 5;
        int level = a * vertical[j ? j - 1 : j] + 10 * vertical[j] +
                    (6 - a) * vertical[j + 1 < cols ? j + 1 : j];
        uint32_t c = g_palette[level];
        memcpy(row_out + (size_t)x0 * 4, &c, 4);
        ++x0;
    }
}

// Blur only the backdrop inside the rounded sheet. For doubled pixels the
// binomial kernel [1 4 6 4 1] reduces to [5 10 1] or [1 10 5] on the cell grid.
int32_t pp_win_background(uint8_t *rgba, size_t cap, uint32_t width, uint32_t height,
                          float scale, float sidebar, float margin, uint32_t phase_ms) {
    if (width > 16384 || height > 16384 || cap < (size_t)width * height * 4) return 0;
    return pp_draw_wave(rgba, width * 4, width, height, &(PpWave){scale, sidebar, margin, phase_ms});
}

uint32_t pp_win_upload_wave(uint64_t host, uint32_t image, uint32_t w, uint32_t h,
                            float scale, float sidebar, float margin, uint32_t phase) {
#ifdef PP_DIRECT_WAVE
    extern uint32_t pp_ui_upload_wave(uint64_t, uint32_t, uint32_t, uint32_t, const PpWave *);
    return pp_ui_upload_wave(host, image, w, h, &(PpWave){scale, sidebar, margin, phase});
#else
    (void)host; (void)image; (void)w; (void)h;
    (void)scale; (void)sidebar; (void)margin; (void)phase;
    return 0;
#endif
}

int32_t pp_wave_valid(uint32_t w, uint32_t h, const PpWave *wave) {
    return wave && w && h && w <= 16384 && h <= 16384 &&
           wave->scale > 0 && wave->scale <= 32 &&
           wave->sidebar >= 0 && wave->sidebar <= 16384 &&
           wave->margin >= 0 && wave->margin <= 16384;
}

static int wave_fade(float *fade, int cols, const PpWave *wave) {
    const float left = wave->sidebar * wave->scale;
    const float span = 64.f * wave->scale;
    int n = 0;
    for (; n < cols && left > 2 * n + 1; ++n)
        fade[n] = fminf(1.f, (left - (2 * n + 1)) / span);
    return n;
}

static inline PpWaveRow wave_geometry(int y, int w, int h, const PpWave *wave) {
    float edge = wave->margin * wave->scale;
    float left = wave->sidebar * wave->scale;
    float radius = 14.f * wave->scale;
    float py = y + .5f;
    float gap = fminf(py, h - py) - edge;
    float inset = 0;
    if (gap >= 0 && gap < radius) inset = radius - sqrtf(gap * (2 * radius - gap));
    int start = gap < 0 ? w : (int)(left + inset + .5f);
    int end = (int)(w - edge - inset + .5f);
    float strength = .62f;
    float v = py / h;
    if (v > .45f) strength += .38f * fminf(1.f, (v - .45f) / .15f);
    if (v > .86f) strength -= .48f * fminf(1.f, (v - .86f) / .10f);
    return (PpWaveRow){
        .center = (2 * (y >> 1) + 1) * 640.f / h,
        .start = start < 0 ? 0 : (start > w ? w : start),
        .end = end < 0 ? 0 : (end > w ? w : end),
        .menu = (uint32_t)(strength * 256 + .5f)
    };
}

const uint8_t *pp_wave_palette(void) {
    init_tables();
    // Ink rounds levels 255 and 256 to the same RGB triple.
    return (const uint8_t *)g_palette;
}

void pp_wave_inputs(void *dst, uint32_t w, uint32_t h, const PpWave *wave, const PpWave *previous) {
    _Static_assert(sizeof(PpWaveTables) == 5120 && sizeof(PpWaveRow) == 16, "Wave shader offsets");
    init_tables();
    PpWaveTables *tables = dst;
    int n = (w + 1) / 2;
    float *cols = (float *)(tables + 1);
    float q = (wave->phase % 32000) * (6.28318530718f / 32000.f);
    wave_columns(n, w, q, cols, cols + n, cols + 2*n, cols + 3*n, cols + 4*n);
    if (previous && wave->scale == previous->scale && wave->margin == previous->margin &&
        wave->sidebar == previous->sidebar) return;
    memcpy(tables->bell, g_bell, sizeof(g_bell));
    for (int i = 0; i < 64; ++i) {
        int r = i / 8, c = i % 8;
        tables->cutoffs[i].a = g_lim_a[r][c];
        tables->cutoffs[i].b = g_lim_b[r][c];
        tables->cutoffs[i].d = g_lim_d[r][c];
        tables->cutoffs[i].rank = bayer[r][c];
    }
    int fade = wave_fade(cols + 5*n, n, wave);
    memset(cols + 5*n + fade, 0, (n - fade) * sizeof(float));
    PpWaveRow *rows = (PpWaveRow *)(cols + 6*n);
    for (uint32_t y = 0; y < h; ++y) rows[y] = wave_geometry(y, w, h, wave);
}

int32_t pp_draw_wave(uint8_t *rgba, uint32_t pitch, uint32_t width, uint32_t height, const PpWave *wave) {
    if (!rgba || !pp_wave_valid(width, height, wave) || pitch < width * 4) return 0;
    const uint32_t phase_ms = wave->phase;
    init_tables();

    const int w = (int)width;
    const int h = (int)height;
    const int cols = (w + 1) / 2;
    const int rows = (h + 1) / 2;

    float fstack[STACK_COLS * 6];
    uint8_t bstack[STACK_COLS * 4];
    void *heap = NULL;
    float *fbuf = fstack;
    uint8_t *bbuf = bstack;
    if (cols > STACK_COLS) {
        const size_t fbytes = (size_t)cols * 6 * sizeof(float);
        const size_t bbytes = (size_t)cols * 4;
        heap = malloc(fbytes + bbytes);
        if (!heap) return 0;
        fbuf = (float *)heap;
        bbuf = (uint8_t *)heap + fbytes;
    }

    float *ca = fbuf;
    float *cb = ca + cols;
    float *cc = cb + cols;
    float *cd = cc + cols;
    float *cspread = cd + cols;
    float *cfade = cspread + cols;
    uint8_t *ring[3] = { bbuf, bbuf + cols, bbuf + 2 * cols };
    uint8_t *vertical = bbuf + 3 * cols;

    const float q = (phase_ms % 32000) * (6.28318530718f / 32000.f);
    const WaveBounds wb = wave_columns(cols, w, q, ca, cb, cc, cd, cspread);

    int fade_cols = wave_fade(cfade, cols, wave);

    // Stream cell rows through a 3-row ring buffer (above, mid, below).
    wave_row(ring[0], cols, 0, h, &wb, ca, cb, cc, cd, cspread);
    if (rows > 1) {
        wave_row(ring[1], cols, 1, h, &wb, ca, cb, cc, cd, cspread);
    }

    for (int y = 0; y < h; ++y) {
        const int r = y >> 1;
        if ((y & 1) == 0 && r > 0 && r + 1 < rows) {
            wave_row(ring[(r + 1) % 3], cols, r + 1, h, &wb, ca, cb, cc, cd, cspread);
        }
        const uint8_t *mid = ring[r % 3];
        const uint8_t *above = r > 0 ? ring[(r - 1) % 3] : mid;
        const uint8_t *below = r + 1 < rows ? ring[(r + 1) % 3] : mid;
        const int up = (y & 1) ? 1 : 5;
        const int down = 6 - up;

        PpWaveRow row = wave_geometry(y, w, h, wave);
        int menu = row.menu;
        uint8_t *row_out = rgba + (size_t)y * pitch;
        int seg_start = row.start, seg_end = row.end;
        if (seg_start < seg_end) {
            int j_lo = (seg_start >> 1) - 1;
            if (j_lo < 0) j_lo = 0;
            int j_hi = ((seg_end - 1) >> 1) + 1;
            if (j_hi >= cols) j_hi = cols - 1;
            for (int j = j_lo; j <= j_hi; ++j) {
                vertical[j] = (uint8_t)(up * above[j] + 10 * mid[j] + down * below[j]);
            }
            fill_sharp_span(row_out, 0, seg_start, mid, fade_cols, cfade, menu);
            fill_blur_span(row_out, seg_start, seg_end, cols, vertical);
            fill_sharp_span(row_out, seg_end, w, mid, fade_cols, cfade, menu);
        } else {
            fill_sharp_span(row_out, 0, w, mid, fade_cols, cfade, menu);
        }
    }

    free(heap);
    return 1;
}
