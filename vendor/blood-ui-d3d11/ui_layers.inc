// Adapted from Blood pkg/ui/win/d3d12_win.c, Copyright (c) 2026 Anomaly
// SPDX-License-Identifier: MIT
// Whether strokes[0..sn) can upload directly without partitioning: base before overlay, every clip
// slot valid, no overlay stroke cut off past cap, and non-decreasing draw bands within each layer.
static bool strokes_direct_banded(
    const StrokeInst *strokes, uint32_t sn, uint64_t stroke_count, uint32_t cap, uint32_t fb_cn,
    uint32_t *out_base, uint32_t *out_base_max_band, uint32_t base_mask[UI_BAND_MASK_WORDS],
    uint32_t *out_ov_max_band, uint32_t ov_mask[UI_BAND_MASK_WORDS]
) {
    uint32_t bm[UI_BAND_MASK_WORDS] = { 0 };
    uint32_t om[UI_BAND_MASK_WORDS] = { 0 };
    bool seen_ov = false;
    uint32_t base = 0u, base_max = 0u, ov_max = 0u, prev_b = 0u;
    for (uint32_t i = 0u; i < sn; i++) {
        if (!clip_ok(strokes[i].meta[0], fb_cn)) return false;
        uint32_t b = ui_stroke_band(&strokes[i]);
        if ((strokes[i].meta[2] & UI_STROKE_OVERLAY) != 0u) {
            if (!seen_ov) {
                seen_ov = true;
                prev_b = 0u;
            }
            if (b < prev_b) return false;
            prev_b = b;
            if (b > ov_max) ov_max = b;
            ui_band_mask_set(om, b);
        } else if (seen_ov) {
            return false;
        } else {
            if (b < prev_b) return false;
            prev_b = b;
            if (b > base_max) base_max = b;
            ui_band_mask_set(bm, b);
            base++;
        }
    }
    if (seen_ov && stroke_count > cap) return false;
    memcpy(base_mask, bm, sizeof(bm));
    memcpy(ov_mask, om, sizeof(om));
    *out_base = base;
    *out_base_max_band = base_max;
    *out_ov_max_band = ov_max;
    return true;
}

typedef struct UiGlyphBand {
    uint32_t band;
    uint32_t first;
    uint32_t count;
} UiGlyphBand;

static uint32_t shape_layer_glyphs(
    UiText *text,
    const TextRun *runs, uint32_t run_count,
    const uint8_t *text_bytes, uint64_t text_len,
    bool overlay, uint32_t max_band, const uint32_t run_mask[UI_BAND_MASK_WORDS],
    GlyphInst *glyphs, uint32_t start,
    ClipRect *clips, uint32_t *clip_count, uint32_t fb_cn,
    UiGlyphBand *out_bands, uint32_t *out_band_n
) {
    *out_band_n = 0u;
    if (max_band == 0u) {
        return ui_text_shape(
            text, runs, run_count, text_bytes, text_len, overlay,
            glyphs, start, MAX_GLYPHS, clips, clip_count, MAX_CLIPS, fb_cn
        );
    }
    uint32_t cur = start;
    uint32_t bn = 0u;
    for (uint32_t b = ui_band_mask_next(run_mask, 0u); b <= max_band; b = ui_band_mask_next(run_mask, b + 1u)) {
        if (cur >= MAX_GLYPHS) break;
        uint32_t n = ui_text_shape_band(
            text, runs, run_count, text_bytes, text_len, overlay, b,
            glyphs, cur, MAX_GLYPHS, clips, clip_count, MAX_CLIPS, fb_cn
        );
        if (n > 0u) {
            out_bands[bn++] = (UiGlyphBand){ .band = b, .first = cur, .count = n };
            cur += n;
        }
    }
    *out_band_n = bn;
    return cur - start;
}

static void draw_layer(
    UiGpu *g, UiEncoder *cmd,
    uint32_t max_band, const uint32_t mask[UI_BAND_MASK_WORDS],
    uint32_t q_first, uint32_t q_count,
    uint32_t t_first, uint32_t t_count,
    uint32_t i_first, uint32_t i_count,
    const StrokeInst *s_src, uint32_t s_first, uint32_t s_count,
    uint32_t ig_first, uint32_t ig_count,
    const UiGlyphBand *ig_bands, uint32_t ig_band_n,
    uint32_t g_first, uint32_t g_count,
    const UiGlyphBand *g_bands, uint32_t g_band_n,
    uint32_t clip_cnt
) {
    if (max_band == 0u) {
        draw_quads(g, cmd, q_first, q_count, clip_cnt);
        draw_simple(cmd, UI11_TRI, t_first, t_count, clip_cnt);
        draw_images(g, cmd, i_first, i_count, clip_cnt);
        draw_simple(cmd, UI11_STROKE, s_first, s_count, clip_cnt);
        draw_simple(cmd, UI11_GLYPH, ig_first, ig_count, clip_cnt);
        draw_simple(cmd, UI11_GLYPH, g_first, g_count, clip_cnt);
        return;
    }
    uint32_t qi = q_first, qe = q_first + q_count;
    uint32_t ti = t_first, te = t_first + t_count;
    uint32_t ii = i_first, ie = i_first + i_count;
    uint32_t si = s_first, se = s_first + s_count;
    uint32_t igi = 0u, gi = 0u;
    for (uint32_t b = ui_band_mask_next(mask, 0u); b <= max_band; b = ui_band_mask_next(mask, b + 1u)) {
        if (qi < qe && ui_draw_band(g->quads[qi].flags) == b) {
            uint32_t q_end = ui_quad_band_end(g->quads, qi, qe, b);
            draw_quads(g, cmd, qi, q_end - qi, clip_cnt);
            qi = q_end;
        }
        if (ti < te && ui_tri_band(&g->tris[ti]) == b) {
            uint32_t t_end = ui_tri_band_end(g->tris, ti, te, b);
            draw_simple(cmd, UI11_TRI, ti, t_end - ti, clip_cnt);
            ti = t_end;
        }
        if (ii < ie && ui_draw_band(g->imgs[ii].flags) == b) {
            uint32_t i_end = ui_image_band_end(g->imgs, ii, ie, b);
            draw_images(g, cmd, ii, i_end - ii, clip_cnt);
            ii = i_end;
        }
        if (si < se && ui_stroke_band(&s_src[si]) == b) {
            uint32_t s_end = ui_stroke_band_end(s_src, si, se, b);
            draw_simple(cmd, UI11_STROKE, si, s_end - si, clip_cnt);
            si = s_end;
        }
        if (igi < ig_band_n && ig_bands[igi].band == b) {
            draw_simple(cmd, UI11_GLYPH, ig_bands[igi].first, ig_bands[igi].count, clip_cnt);
            igi++;
        }
        if (gi < g_band_n && g_bands[gi].band == b) {
            draw_simple(cmd, UI11_GLYPH, g_bands[gi].first, g_bands[gi].count, clip_cnt);
            gi++;
        }
    }
}

void ui_gpu_set_icon_run_prefix(UiGpu *g, uint32_t count) {
    if (g) g->icon_run_prefix = count;
}
