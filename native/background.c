#include "pp_win.h"
#include "background_upload.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
// Match the separate operations in the precise compute shader.
#ifdef __clang__
#pragma clang fp contract(off)
#endif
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

static uint32_t wave_ceil_u32(float v, uint32_t max_v) {
    if (!(v > 0.f)) return 0u;
    float c = ceilf(v);
    return c >= (float)max_v ? max_v : (uint32_t)c;
}

static uint32_t wave_floor_u32(float v, uint32_t max_v) {
    if (!(v > 0.f)) return 0u;
    float f = floorf(v);
    return f >= (float)max_v ? max_v : (uint32_t)f;
}

// Keep the corner clear of the sidebar wave even on narrow surfaces.
static uint32_t wave_corner_start(uint32_t w, const PpWave *wave) {
    float available = w - (wave->sidebar + sheet_fade_width) * wave->scale;
    return w - (uint32_t)fmaxf(0.f, fminf(270.f * wave->scale, available));
}

// Beyond x.p > 452.62 (lx > 280) and outside the mirrored corner width,
// wave_index returns the static sky/sheet base without reading trig terms.
uint32_t pp_wave_active_cols(uint32_t w, const PpWave *wave) {
    if (!w || !wave || !(wave->scale > 0.f)) return w;
    uint32_t lx_max_x = wave_ceil_u32(453.f * wave->scale + 1.f, w);
    uint32_t corner_w = w - wave_corner_start(w, wave);
    uint32_t active = lx_max_x > corner_w ? lx_max_x : corner_w;
    return active < w ? active : w;
}

static void wave_push_rect(PpWaveRect *out, uint32_t *count,
                           uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    if (x0 >= x1 || y0 >= y1) return;
    if (*count < PP_WAVE_MAX_RECTS) out[*count] = (PpWaveRect){x0, y0, x1, y1};
    (*count)++;
}

// Carve out the top-right corner rect so every emitted dispatch rect is
// strictly pairwise disjoint (no UAV write races or inter-dispatch barriers).
static void wave_push_avoid_corner(PpWaveRect *out, uint32_t *count,
                                   uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                                   uint32_t corner_start, uint32_t corner_h) {
    if (x0 >= x1 || y0 >= y1) return;
    if (corner_h > 0 && corner_start < x1 && y0 < corner_h) {
        uint32_t split_y = y1 < corner_h ? y1 : corner_h;
        if (x0 < corner_start) wave_push_rect(out, count, x0, y0, corner_start, split_y);
        if (split_y < y1) wave_push_rect(out, count, x0, split_y, x1, y1);
        return;
    }
    wave_push_rect(out, count, x0, y0, x1, y1);
}

static void wave_nav_span(uint32_t limit_y, float scale, float nav_y, uint32_t *y0, uint32_t *y1) {
    if (!(nav_y > 0.f) || !limit_y) {
        *y0 = *y1 = 0u;
        return;
    }
    float lo = floorf((nav_y - 36.f) * scale) - 2.f;
    float hi = ceilf((nav_y + 36.f) * scale) + 2.f;
    if (!(hi > 0.f) || lo >= (float)limit_y) {
        *y0 = *y1 = 0u;
        return;
    }
    *y0 = lo > 0.f ? (uint32_t)lo : 0u;
    *y1 = hi < (float)limit_y ? (uint32_t)hi : limit_y;
}

uint32_t pp_wave_rects(uint32_t w, uint32_t h, const PpWave *wave, const PpWave *previous,
                       PpWaveRect out[PP_WAVE_MAX_RECTS]) {
    if (!w || !h || !out) return 0u;
    if (!pp_wave_valid(w, h, wave) || !pp_wave_same_layout(wave, previous)) {
        out[0] = (PpWaveRect){0u, 0u, w, h};
        return 1u;
    }
    uint32_t count = 0u;
    float scale = wave->scale;
    float extent = wave_extent((int)h, scale);
    uint32_t corner_start = wave_corner_start(w, wave);
    uint32_t corner_w = w - corner_start;
    uint32_t corner_h = corner_w
        ? wave_ceil_u32((1.07f * .5f * extent + 36.f) * scale + 1.f, h / 2u) : 0u;
    wave_push_rect(out, &count, corner_start, 0u, w, corner_h);

    uint32_t lx_max_x = wave_ceil_u32(453.f * scale + 1.f, w);
    uint32_t main_h = wave_ceil_u32((1.07f * extent + 36.f) * scale + 1.f, h);
    uint32_t wave_y0 = h - main_h;

    // Cover both the new nav highlight and the previous one above wave_y0.
    // Rows at or below wave_y0 already include [0, nav_x) because nav_x <= left_w.
    uint32_t nav_x = wave_ceil_u32(110.f * scale + 1.f, w);
    uint32_t a0 = 0u, a1 = 0u, b0 = 0u, b1 = 0u;
    wave_nav_span(wave_y0, scale, wave->nav_y, &a0, &a1);
    if (previous->nav_y != wave->nav_y)
        wave_nav_span(wave_y0, scale, previous->nav_y, &b0, &b1);
    if (a0 < a1 && b0 < b1) {
        if (b0 < a0) {
            uint32_t t0 = a0, t1 = a1;
            a0 = b0; a1 = b1; b0 = t0; b1 = t1;
        }
        if (b0 <= a1) {
            if (b1 > a1) a1 = b1;
            b0 = b1 = 0u;
        }
    } else if (b0 < b1) {
        a0 = b0; a1 = b1; b0 = b1 = 0u;
    }
    if (a0 < a1) wave_push_avoid_corner(out, &count, 0u, a0, nav_x, a1, corner_start, corner_h);
    if (b0 < b1) wave_push_avoid_corner(out, &count, 0u, b0, nav_x, b1, corner_start, corner_h);

    // Inside the settings sheet where col.fade == 0, pixels are flat backing.
    // Keep the top and bottom margin strips outside the rounded sheet intact.
    uint32_t sheet_fade_x = wave_ceil_u32((wave->sidebar + sheet_fade_width) * scale + 1.f, lx_max_x);
    uint32_t max_row_start = wave_ceil_u32((wave->sidebar + 14.f) * scale + 2.f, lx_max_x);
    uint32_t left_w = sheet_fade_x > max_row_start ? sheet_fade_x : max_row_start;
    uint32_t top_margin_y1 = wave_ceil_u32(wave->margin * scale + 2.f, h);
    uint32_t bot_margin_y0 = h > top_margin_y1 ? h - top_margin_y1 : 0u;
    uint32_t min_row_end = wave_floor_u32((float)w - (wave->margin + 14.f) * scale - 2.f, w);
    if (lx_max_x > min_row_end || bot_margin_y0 <= top_margin_y1) left_w = lx_max_x;

    wave_push_avoid_corner(out, &count, 0u, wave_y0, left_w, h, corner_start, corner_h);
    if (left_w < lx_max_x) {
        uint32_t top_y1 = top_margin_y1 < h ? top_margin_y1 : h;
        if (wave_y0 < top_y1)
            wave_push_avoid_corner(out, &count, left_w, wave_y0, lx_max_x, top_y1, corner_start, corner_h);
        uint32_t bot_y0 = bot_margin_y0;
        if (bot_y0 < wave_y0) bot_y0 = wave_y0;
        if (bot_y0 < top_y1) bot_y0 = top_y1;
        if (bot_y0 < h)
            wave_push_avoid_corner(out, &count, left_w, bot_y0, lx_max_x, h, corner_start, corner_h);
    }

    if (count == 0u || count > PP_WAVE_MAX_RECTS) {
        out[0] = (PpWaveRect){0u, 0u, w, h};
        return 1u;
    }
    uint32_t full_groups = ((w + 31u) / 32u) * ((h + 31u) / 32u);
    uint32_t rect_groups = 0u;
    for (uint32_t i = 0u; i < count; ++i)
        rect_groups += ((out[i].x1 - out[i].x0 + 31u) / 32u) * ((out[i].y1 - out[i].y0 + 31u) / 32u);
    if (count > 1u && rect_groups >= full_groups) {
        out[0] = (PpWaveRect){0u, 0u, w, h};
        return 1u;
    }
    return count;
}

static void wave_columns(PpWaveAxis *cols, uint32_t total, uint32_t trig_limit, const PpWave *wave) {
    uint32_t n = trig_limit < total ? trig_limit : total;
    float q = (wave->phase % 32000) * (6.28318530718f / 32000.f);
    float drift = .6f * sinf(q);
    for (uint32_t x = 0; x < n; ++x) {
        float u = (x + .5f) / wave->scale;
        float a = WAVE_AX * u - 2.f * q + drift;
        float b = WAVE_BX * u + 3.f * q + 1.2f;
        float c = WAVE_CX * u + 4.f * q - drift;
        float fade = wave_clamp(1.f - (u - wave->sidebar) / sheet_fade_width);
        fade *= fade * (3.f - 2.f * fade);
        cols[x] = (PpWaveAxis){u, fade, sinf(a), cosf(a), sinf(b), cosf(b), sinf(c), cosf(c)};
    }
    for (uint32_t x = n; x < total; ++x) {
        float u = (x + .5f) / wave->scale;
        float fade = wave_clamp(1.f - (u - wave->sidebar) / sheet_fade_width);
        fade *= fade * (3.f - 2.f * fade);
        cols[x] = (PpWaveAxis){u, fade, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f};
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

uint32_t pp_wave_prepare(void *dst, uint32_t w, uint32_t h, const PpWave *wave,
                         const PpWave *surface_prev, int buffer_reset) {
    _Static_assert(sizeof(PpWaveFrame) == 20 && sizeof(PpWaveTile) == 16 &&
                   sizeof(PpWaveHeader) == 192 && sizeof(PpWaveAxis) == 32 && sizeof(PpWaveRow) == 40,
                   "Wave shader offsets");
    int surface_reset = !pp_wave_same_layout(wave, surface_prev);
    PpWaveRect rects[PP_WAVE_MAX_RECTS];
    uint32_t rect_count = pp_wave_rects(w, h, wave, surface_reset ? NULL : surface_prev, rects);
    PpWaveHeader *hdr = dst;
    hdr->frame = (PpWaveFrame){wave_extent(h, wave->scale), wave->scale, surface_reset ? 1u : 0u,
                               wave_corner_start(w, wave), wave_nav_depth(h, wave)};
    hdr->rect_count = rect_count;
    // Compute once on the host so both paths share the same rounded values.
    hdr->inv_extent = 1.f / hdr->frame.extent;
    hdr->corner_span = (w - hdr->frame.corner_start) / wave->scale;
    uint32_t total_groups = 0u;
    for (uint32_t i = 0u; i < rect_count; ++i) {
        const PpWaveRect r = rects[i];
        uint32_t gx = (r.x1 - r.x0 + 31u) / 32u;
        uint32_t gy = (r.y1 - r.y0 + 31u) / 32u;
        uint32_t next_groups = total_groups + gx * gy;
        hdr->tiles[i] = (PpWaveTile){
            r.x0 | (r.y0 << 16), r.x1 | (r.y1 << 16), total_groups, next_groups
        };
        total_groups = next_groups;
    }
    PpWaveAxis *cols = (PpWaveAxis *)(hdr + 1);
    uint32_t active = pp_wave_active_cols(w, wave);
    wave_columns(cols, buffer_reset ? w : active, active, wave);
    if (!buffer_reset) return total_groups;
    PpWaveRow *rows = (PpWaveRow *)(cols + w);
    for (uint32_t y = 0; y < h; ++y) rows[y] = wave_geometry(y, w, h, wave);
    return total_groups;
}

void pp_wave_inputs(void *dst, uint32_t w, uint32_t h, const PpWave *wave, const PpWave *previous) {
    (void)pp_wave_prepare(dst, w, h, wave, previous, !pp_wave_same_layout(wave, previous));
}

int32_t pp_draw_wave(uint8_t *rgba, uint32_t pitch, uint32_t width, uint32_t height, const PpWave *wave) {
    if (!rgba || !pp_wave_valid(width, height, wave) || pitch < width * 4) return 0;
    pp_wave_palette();
    enum { STACK_COLS = 2048 };
    PpWaveAxis stack[STACK_COLS];
    PpWaveAxis *cols = width <= STACK_COLS ? stack : malloc(width * sizeof(*cols));
    if (!cols) return 0;
    float extent = wave_extent(height, wave->scale);
    float inv_extent = 1.f / extent;
    float nav_depth = wave_nav_depth(height, wave);
    uint32_t corner_start = wave_corner_start(width, wave);
    float corner_span = (width - corner_start) / wave->scale;
    wave_columns(cols, width, pp_wave_active_cols(width, wave), wave);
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
                                        extent, inv_extent, wave->scale, sheet, corner ? corner_span : 0.f, nav_depth);
            memcpy(out + x * 4, &palette[index], 4);
            ++x;
        }
    }
    if (cols != stack) free(cols);
    return 1;
}
