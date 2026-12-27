// Headless regression tests for partial animated wave backdrop updates:
// verifies full-pass static regions, dirty-tile phase/tab/DPI/resize updates,
// phase return, buffer write/read bounds, and multi-slot ring buffer behavior.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../native/background.c"

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "WaveRegionTests failure at line %d: %s\n", __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

enum { CANARY_BYTES = 64, RING_SLOTS = 3 };

// Execute the exact wave.hlsl dispatch loop on CPU, checking every buffer read
// against data_len/max_col and every tile write for strict disjointness.
static uint32_t run_wave_shader(const uint8_t *data, size_t data_len,
                                uint32_t w, uint32_t h, uint32_t total_groups,
                                uint32_t max_col, uint8_t *tex, uint8_t *written) {
    CHECK(data_len >= sizeof(PpWaveHeader));
    const PpWaveHeader *hdr = (const PpWaveHeader *)data;
    CHECK(hdr->rect_count >= 1u && hdr->rect_count <= PP_WAVE_MAX_RECTS);
    CHECK(hdr->tiles[hdr->rect_count - 1u].group_end == total_groups);

    uint32_t gx = 0, gy = 0;
    pp_wave_dispatch_grid(total_groups, &gx, &gy);
    CHECK(gx >= 1u && gx <= 65535u && gy >= 1u && gy <= 65535u);
    CHECK((uint64_t)gx * gy >= total_groups);

    const PpWaveAxis *cols = (const PpWaveAxis *)(hdr + 1);
    const PpWaveRow *rows = (const PpWaveRow *)(cols + w);
    CHECK(data_len >= pp_wave_bytes(w, h));

    uint32_t touched = 0;
    memset(written, 0, (size_t)w * h);
    for (uint32_t g = 0; g < total_groups; ++g) {
        const PpWaveTile *tile = NULL;
        for (uint32_t i = 0; i < hdr->rect_count; ++i) {
            if (g < hdr->tiles[i].group_end) {
                tile = &hdr->tiles[i];
                break;
            }
        }
        CHECK(tile != NULL);
        uint32_t x0 = tile->origin & 0xffffu, y0 = tile->origin >> 16;
        uint32_t x1 = tile->limit & 0xffffu, y1 = tile->limit >> 16;
        CHECK(x0 < x1 && x1 <= w && y0 < y1 && y1 <= h);

        uint32_t tgx = (x1 - x0 + 31u) >> 5;
        uint32_t local = g - tile->group_start;
        uint32_t bx = x0 + (local % tgx) * 32u;
        uint32_t by = y0 + (local / tgx) * 32u;
        for (uint32_t ty = 0; ty < 16u; ++ty) {
            for (uint32_t tx = 0; tx < 16u; ++tx) {
                uint32_t px = bx + tx * 2u, py = by + ty * 2u;
                if (px >= x1 || py >= y1) continue;
                for (uint32_t dy = 0; dy < 2u; ++dy) {
                    uint32_t y = py + dy;
                    if (y >= y1) continue;
                    const PpWaveRow *row = &rows[y];
                    uint32_t split = y < h / 2u ? hdr->frame.corner_start : w;
                    for (uint32_t dx = 0; dx < 2u; ++dx) {
                        uint32_t x = px + dx;
                        if (x >= x1) continue;
                        size_t idx = (size_t)y * w + x;
                        CHECK(written[idx] == 0u); // Strictly disjoint tiles.
                        written[idx] = 1u;
                        ++touched;

                        bool inside = x >= row->start && x < row->end;
                        bool corner = x >= split;
                        uint32_t col_i = corner ? w - 1u - x : x;
                        CHECK(col_i < max_col && col_i < w);
                        PpWaveAxis col = cols[col_i];
                        if (inside && !corner && col.fade == 0.f) {
                            if (hdr->frame.reset) tex[idx] = 0u;
                            continue;
                        }
                        uint32_t row_i = corner ? h - 1u - y : y;
                        PpWaveAxis ry = rows[row_i].axis;
                        uint32_t v = wave_index(col, ry, hdr->frame.extent, hdr->inv_extent, hdr->frame.scale,
                                                inside, corner ? hdr->corner_span : 0.f, hdr->frame.nav_depth);
                        tex[idx] = (uint8_t)v;
                    }
                }
            }
        }
    }
    return touched;
}

static bool canary_intact(const uint8_t *p, size_t n, uint8_t mark) {
    for (size_t i = 0; i < n; ++i)
        if (p[i] != mark) return false;
    return true;
}

static void check_matches_full_cpu(const uint8_t *r8, uint32_t w, uint32_t h, const PpWave *wave) {
    const uint32_t *pal = (const uint32_t *)pp_wave_palette();
    uint8_t *cpu = malloc((size_t)w * h * 4u);
    CHECK(cpu != NULL);
    CHECK(pp_draw_wave(cpu, w * 4u, w, h, wave) == 1);
    for (size_t i = 0; i < (size_t)w * h; ++i) {
        uint32_t expected;
        memcpy(&expected, cpu + i * 4u, 4u);
        CHECK(pal[r8[i]] == expected);
    }
    free(cpu);
}

typedef struct {
    uint32_t w, h;
    PpWave wave;
    bool expect_partial; // Expect strict group reduction on steady-state phase ticks.
} Step;

static void test_sequence_d3d11_and_d3d12_ring(void) {
    const Step steps[] = {
        // Default 125% Settings: full pass, phase steps, tab switches, phase wrap & return.
        {1125, 800, {1.25f, 180.f, 10.f,     0,  87.f}, false},
        {1125, 800, {1.25f, 180.f, 10.f,    40,  87.f}, true},
        {1125, 800, {1.25f, 180.f, 10.f,  1600,  87.f}, true},
        {1125, 800, {1.25f, 180.f, 10.f,  3200, 150.f}, true},
        {1125, 800, {1.25f, 180.f, 10.f,  4800, 320.f}, true},
        {1125, 800, {1.25f, 180.f, 10.f,  6400, 500.f}, true},
        {1125, 800, {1.25f, 180.f, 10.f,  8000,  42.f}, true},
        {1125, 800, {1.25f, 180.f, 10.f, 16000,   0.f}, true},
        {1125, 800, {1.25f, 180.f, 10.f, 32040,  87.f}, true}, // Wraps to phase 40.
        {1125, 800, {1.25f, 180.f, 10.f,     0,  87.f}, true}, // Return to initial phase + tab!
        // DPI switches on the same texture size (layout reset without resize).
        {1125, 800, {1.00f, 180.f, 10.f,   120,  87.f}, false},
        {1125, 800, {1.00f, 180.f, 10.f,   160, 200.f}, true},
        {1125, 800, {1.50f, 180.f, 10.f,   200,  87.f}, false},
        {1125, 800, {1.50f, 180.f, 10.f,   240,  42.f}, true},
        {1125, 800, {2.00f, 180.f, 10.f,   280,  87.f}, false},
        {1125, 800, {2.00f, 180.f, 10.f,   280,   0.f}, false}, // At 200% active_cols covers 907/1125.
        // Margin=0 and sidebar changes without resize.
        {1125, 800, {1.25f, 216.f,  0.f,   400,  87.f}, false},
        {1125, 800, {1.25f, 216.f,  0.f,   440, 140.f}, true},
        {1125, 800, {1.25f,   0.f, 12.f,   480,  87.f}, false},
        {1125, 800, {1.25f,   0.f, 12.f,   520,  42.f}, true},
        // Odd sizes, narrow corner overlap, wide maximized odd size, and tiny floors.
        { 601, 521, {1.00f, 180.f, 10.f,   700,  87.f}, false},
        { 601, 521, {1.00f, 180.f, 10.f,   740,  42.f}, true},
        { 257, 193, {1.00f,  64.f, 10.f,   800,  87.f}, false},
        { 257, 193, {1.00f,  64.f, 10.f,   840,  42.f}, false},
        { 257, 193, {1.25f,  48.f, 10.f,   880,  87.f}, false},
        {1921,1041, {1.00f, 180.f, 10.f,  1000,  87.f}, false},
        {1921,1041, {1.00f, 180.f, 10.f,  1040,  87.f}, true},
        {1921,1041, {1.00f, 180.f, 10.f,  1080, 240.f}, true},
        {   7,   9, {1.00f,   0.f,  0.f,   100,   4.f}, false},
        {   7,   9, {1.00f,   0.f,  0.f,   140,   0.f}, false},
        {   1,   1, {1.00f,   0.f,  0.f,   100,   0.f}, false},
        {   1,   1, {1.00f,   0.f,  0.f,   140,   0.f}, false},
    };

    uint32_t cur_w = 0, cur_h = 0;
    uint8_t *tex_ref = NULL, *tex_d11 = NULL, *tex_d12 = NULL, *written = NULL;
    uint8_t *frame0_snapshot = NULL;
    uint8_t *buf_ref = NULL, *buf_d11 = NULL, *scratch = NULL;
    uint8_t *ring_raw[RING_SLOTS] = {NULL};
    size_t buf_cap = 0;

    PpWave d11_prev = {0};
    PpWave d12_surface = {0}, d12_prev[RING_SLOTS] = {{0}};
    uint32_t d11_w = 0, d11_h = 0, d12_w = 0, d12_h = 0;

    for (size_t s = 0; s < sizeof(steps) / sizeof(steps[0]); ++s) {
        uint32_t w = steps[s].w, h = steps[s].h;
        PpWave wave = steps[s].wave;
        size_t need = pp_wave_bytes(w, h);
        if (w != cur_w || h != cur_h) {
            free(tex_ref); free(tex_d11); free(tex_d12); free(written);
            size_t px = (size_t)w * h;
            tex_ref = malloc(px); tex_d11 = malloc(px); tex_d12 = malloc(px); written = malloc(px);
            CHECK(tex_ref && tex_d11 && tex_d12 && written);
            // Poison uninitialized texture memory to catch missed full-pass pixels.
            memset(tex_ref, 0xcd, px);
            memset(tex_d11, 0xcd, px);
            memset(tex_d12, 0xcd, px);
            cur_w = w; cur_h = h;
            d11_w = d11_h = d12_w = d12_h = 0;
            d11_prev = (PpWave){0};
            d12_surface = (PpWave){0};
            memset(d12_prev, 0, sizeof(d12_prev));
        }
        if (need > buf_cap) {
            free(buf_ref); free(buf_d11); free(scratch);
            for (int r = 0; r < RING_SLOTS; ++r) free(ring_raw[r]);
            size_t alloc_sz = need + 2u * CANARY_BYTES;
            buf_ref = malloc(alloc_sz);
            buf_d11 = malloc(alloc_sz);
            scratch = malloc(alloc_sz);
            CHECK(buf_ref && buf_d11 && scratch);
            for (int r = 0; r < RING_SLOTS; ++r) {
                ring_raw[r] = malloc(alloc_sz);
                CHECK(ring_raw[r] != NULL);
            }
            buf_cap = need;
        }

        uint32_t full_groups = ((w + 31u) / 32u) * ((h + 31u) / 32u);

        // 1. Reference full pass (reset=1, full screen, fresh buffer with canaries).
        memset(buf_ref, 0xa5, need + 2u * CANARY_BYTES);
        uint32_t ref_groups = pp_wave_prepare(buf_ref + CANARY_BYTES, w, h, &wave, NULL, 1);
        CHECK(ref_groups == full_groups);
        CHECK(canary_intact(buf_ref, CANARY_BYTES, 0xa5));
        CHECK(canary_intact(buf_ref + CANARY_BYTES + need, CANARY_BYTES, 0xa5));
        uint32_t ref_touched = run_wave_shader(buf_ref + CANARY_BYTES, need, w, h, ref_groups, w, tex_ref, written);
        CHECK(ref_touched == w * h);
        // Verify full pass (including static regions) matches pp_draw_wave on every layout/resize/return.
        if (d11_w != w || d11_h != h || !pp_wave_same_layout(&wave, &d11_prev) || s == 1 || s == 9)
            check_matches_full_cpu(tex_ref, w, h, &wave);

        // 2. D3D11 path: partial UpdateSubresource(pp_wave_bytes(active_cols, 0)) + dirty tiles.
        bool d11_resized = d11_w != w || d11_h != h;
        bool phase_only = !d11_resized && pp_wave_same_layout(&wave, &d11_prev);
        const PpWave *prev11 = phase_only ? &d11_prev : NULL;
        uint32_t active_cols = pp_wave_active_cols(w, &wave);
        size_t upload_bytes = phase_only ? pp_wave_bytes(active_cols, 0) : need;
        CHECK(upload_bytes <= need);

        memset(scratch, 0x5a, need + 2u * CANARY_BYTES);
        uint32_t d11_groups = pp_wave_prepare(scratch + CANARY_BYTES, w, h, &wave, prev11, !phase_only);
        CHECK(canary_intact(scratch, CANARY_BYTES, 0x5a));
        CHECK(canary_intact(scratch + CANARY_BYTES + upload_bytes, need - upload_bytes + CANARY_BYTES, 0x5a));
        if (!phase_only) memset(buf_d11, 0xa5, need + 2u * CANARY_BYTES);
        memcpy(buf_d11 + CANARY_BYTES, scratch + CANARY_BYTES, upload_bytes);
        CHECK(canary_intact(buf_d11, CANARY_BYTES, 0xa5));
        CHECK(canary_intact(buf_d11 + CANARY_BYTES + need, CANARY_BYTES, 0xa5));

        uint32_t d11_touched = run_wave_shader(buf_d11 + CANARY_BYTES, need, w, h, d11_groups,
                                               phase_only ? active_cols : w, tex_d11, written);
        if (steps[s].expect_partial) {
            CHECK(d11_groups < full_groups);
            CHECK(d11_touched < w * h); // Static pixels genuinely skipped!
        }
        CHECK(memcmp(tex_ref, tex_d11, (size_t)w * h) == 0);
        d11_prev = wave;
        d11_w = w; d11_h = h;

        // 3. D3D12 RING_SLOTS path: separate surface_reset and per-slot buffer_reset.
        uint32_t ri = (uint32_t)(s % RING_SLOTS);
        bool d12_resized = d12_w != w || d12_h != h;
        bool surf_reset = d12_resized || !pp_wave_same_layout(&wave, &d12_surface);
        bool buf_reset = d12_resized || !pp_wave_same_layout(&wave, &d12_prev[ri]);
        if (buf_reset) memset(ring_raw[ri], 0xb6, need + 2u * CANARY_BYTES);
        uint32_t d12_groups = pp_wave_prepare(ring_raw[ri] + CANARY_BYTES, w, h, &wave,
                                              surf_reset ? NULL : &d12_surface, buf_reset);
        CHECK(canary_intact(ring_raw[ri], CANARY_BYTES, 0xb6));
        CHECK(canary_intact(ring_raw[ri] + CANARY_BYTES + need, CANARY_BYTES, 0xb6));
        CHECK(d12_groups == d11_groups);
        for (int k = 0; k < RING_SLOTS; ++k)
            if (d12_resized || !pp_wave_same_layout(&wave, &d12_prev[k])) d12_prev[k].scale = 0.f;
        d12_prev[ri] = wave;
        d12_surface = wave;
        d12_w = w; d12_h = h;

        (void)run_wave_shader(ring_raw[ri] + CANARY_BYTES, need, w, h, d12_groups,
                              surf_reset ? w : active_cols, tex_d12, written);
        CHECK(memcmp(tex_ref, tex_d12, (size_t)w * h) == 0);

        // Save frame 0 (1125x800, phase=0, nav_y=87) and check exact return at step 9.
        if (s == 0) {
            frame0_snapshot = malloc((size_t)w * h);
            CHECK(frame0_snapshot != NULL);
            memcpy(frame0_snapshot, tex_d11, (size_t)w * h);
            // Verify static sheet backing (0) and static dark outer margin (3) were initialized.
            CHECK(tex_d11[(size_t)(h / 2u) * w + (w - 40u)] == 0u);
            CHECK(tex_d11[(size_t)(h - 3u) * w + (w - 3u)] == 3u);
        } else if (s == 1) {
            // Confirm those static pixels were NOT touched during the phase tick.
            CHECK(written[(size_t)(h / 2u) * w + (w - 40u)] == 0u);
            CHECK(written[(size_t)(h - 3u) * w + (w - 3u)] == 0u);
        } else if (s == 9) {
            CHECK(memcmp(frame0_snapshot, tex_d11, (size_t)w * h) == 0);
            CHECK(memcmp(frame0_snapshot, tex_d12, (size_t)w * h) == 0);
        }
    }

    free(frame0_snapshot);
    free(tex_ref); free(tex_d11); free(tex_d12); free(written);
    free(buf_ref); free(buf_d11); free(scratch);
    for (int r = 0; r < RING_SLOTS; ++r) free(ring_raw[r]);
}

static void test_grid_and_edge_invariants(void) {
    // Dispatch grid must stay within D3D11/D3D12 65535 groups-per-dimension limit.
    const uint32_t totals[] = {1u, 65535u, 65536u, 262144u};
    for (size_t i = 0; i < sizeof(totals) / sizeof(totals[0]); ++i) {
        uint32_t gx = 0, gy = 0;
        pp_wave_dispatch_grid(totals[i], &gx, &gy);
        CHECK(gx >= 1u && gx <= 65535u && gy >= 1u && gy <= 65535u);
        CHECK((uint64_t)gx * gy >= totals[i]);
    }
    // Extreme nav_y and tiny scale must produce valid, disjoint rects without UB.
    const float scales[] = {0.01f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f, 3.0f};
    const float navs[] = {0.f, -10.f, 87.f, 400.f, 1e6f, NAN};
    for (size_t si = 0; si < sizeof(scales) / sizeof(scales[0]); ++si) {
        for (size_t ni = 0; ni < sizeof(navs) / sizeof(navs[0]); ++ni) {
            PpWave prev = {scales[si], 180.f, 10.f, 0, navs[ni]};
            PpWave curr = {scales[si], 180.f, 10.f, 40, navs[(ni + 1) % (sizeof(navs) / sizeof(navs[0]))]};
            PpWaveRect rects[PP_WAVE_MAX_RECTS];
            uint32_t n = pp_wave_rects(1125, 800, &curr, &prev, rects);
            CHECK(n >= 1u && n <= PP_WAVE_MAX_RECTS);
            for (uint32_t i = 0; i < n; ++i) {
                CHECK(rects[i].x0 < rects[i].x1 && rects[i].x1 <= 1125u);
                CHECK(rects[i].y0 < rects[i].y1 && rects[i].y1 <= 800u);
                for (uint32_t j = i + 1u; j < n; ++j)
                    CHECK(!(rects[i].x0 < rects[j].x1 && rects[j].x0 < rects[i].x1 &&
                            rects[i].y0 < rects[j].y1 && rects[j].y0 < rects[i].y1));
            }
        }
    }
}

int main(void) {
    test_grid_and_edge_invariants();
    test_sequence_d3d11_and_d3d12_ring();
    puts("WaveRegionTests passed");
    return 0;
}
