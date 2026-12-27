// Adapted from Blood pkg/ui/win/d3d12_win.c, Copyright (c) 2026 Anomaly
// SPDX-License-Identifier: MIT
// 1. Partition quads (base then overlay, band-sorted), prepending opaque sidebar backing if requested.
    uint32_t qn = 0u;
    if (isfinite(sidebar_w_pt) && sidebar_w_pt > 0.0f) {
        QuadInst bg;
        memset(&bg, 0, sizeof(bg));
        bg.rect = (blood_f32x4){ 0.0f, 0.0f, sidebar_w_pt, (float)g->height_pt };
        bg.fill = ui_f16x4(ui_win_srgb_to_lin(24u), ui_win_srgb_to_lin(24u), ui_win_srgb_to_lin(26u), 1.0f);
        g->quads[qn++] = bg;
    }
    // Copy frame clips into slots 0..fb_cn first (text shaping appends after fb_cn).
    uint32_t fb_cn = clips ? (clip_count < MAX_CLIPS ? clip_count : MAX_CLIPS) : 0u;
    if (fb_cn > 0u) memcpy(g->clips, clips, (size_t)fb_cn * sizeof(ClipRect));

    uint32_t base_mask[UI_BAND_MASK_WORDS], ov_mask[UI_BAND_MASK_WORDS];
    uint32_t part_base_m[UI_BAND_MASK_WORDS], part_ov_m[UI_BAND_MASK_WORDS];
    uint32_t part_base_q = 0u, base_q_max = 0u, ov_q = 0u, ov_q_max = 0u;
    uint32_t q_cap = (MAX_QUADS > qn) ? (MAX_QUADS - qn) : 0u;
    ui_partition_quads_banded(quads, quad_count, fb_cn, g->quads + qn, q_cap,
        &part_base_q, &base_q_max, base_mask, &ov_q, &ov_q_max, ov_mask);
    if (qn > 0u) ui_band_mask_set(base_mask, 0u);
    uint32_t base_q = qn + part_base_q;
    qn = base_q + ov_q;

    // 2. Partition images (base then overlay, band-sorted).
    uint32_t base_i = 0u, base_i_max = 0u, ov_i = 0u, ov_i_max = 0u;
    ui_partition_images_banded(images, image_count, fb_cn, g->imgs, MAX_IMAGE_INSTS,
        &base_i, &base_i_max, part_base_m, &ov_i, &ov_i_max, part_ov_m);
    ui_band_mask_or(base_mask, part_base_m);
    ui_band_mask_or(ov_mask, part_ov_m);
    uint32_t in_n = base_i + ov_i;
#ifdef UI11_CUSTOM_HOST
    ui11_host_images(g, in_n);
#endif

    // 3. Partition triangles (base then overlay, band-sorted, dropping out-of-range clip slots).
    uint32_t base_t = 0u, base_t_max = 0u, ov_t = 0u, ov_t_max = 0u;
    ui_partition_tris_banded(tris, tri_count, fb_cn, g->tris, MAX_TRIS,
        &base_t, &base_t_max, part_base_m, &ov_t, &ov_t_max, part_ov_m);
    ui_band_mask_or(base_mask, part_base_m);
    ui_band_mask_or(ov_mask, part_ov_m);
    uint32_t tn = base_t + ov_t;

    // 4. Partition strokes (fast direct path when base-before-overlay, valid clip slots, and
    // non-decreasing bands; otherwise lazy CPU buffer via ui_partition_strokes_banded).
    uint32_t sn = strokes ? (stroke_count < MAX_STROKES ? stroke_count : MAX_STROKES) : 0u;
    uint32_t base_s = 0u, base_s_max = 0u, ov_s = 0u, ov_s_max = 0u;
    bool strokes_sorted = true;
    if (sn > 0u) {
        strokes_sorted = strokes_direct_banded(strokes, sn, stroke_count, MAX_STROKES, fb_cn,
            &base_s, &base_s_max, part_base_m, &ov_s_max, part_ov_m);
        if (strokes_sorted) {
            ov_s = sn - base_s;
            ui_band_mask_or(base_mask, part_base_m);
            ui_band_mask_or(ov_mask, part_ov_m);
        } else {
            if (!g->strokes) g->strokes = calloc(MAX_STROKES, sizeof(StrokeInst));
            if (g->strokes) {
                ui_partition_strokes_banded(strokes, stroke_count, fb_cn, g->strokes, MAX_STROKES,
                    &base_s, &base_s_max, part_base_m, &ov_s, &ov_s_max, part_ov_m);
                ui_band_mask_or(base_mask, part_base_m);
                ui_band_mask_or(ov_mask, part_ov_m);
                sn = base_s + ov_s;
            } else {
                sn = 0u;
                base_s = 0u;
                ov_s = 0u;
            }
        }
    }

    // 5. Pre-scan text runs to populate per-layer band masks and compute max bands.
    uint32_t base_r_mask[UI_BAND_MASK_WORDS] = { 0 }, ov_r_mask[UI_BAND_MASK_WORDS] = { 0 };
    uint32_t base_r_max = 0u, ov_r_max = 0u;
    if (runs && text_bytes) {
        for (uint32_t i = 0u; i < run_count; i++) {
            const TextRun *tr = &runs[i];
            if (tr->size_milli == 0u || tr->byte_len == 0u || tr->rgba[3] == 0u) continue;
            uint32_t rb = ui_run_band(tr);
            if ((tr->align & UI_RUN_OVERLAY) != 0u) {
                ui_band_mask_set(ov_r_mask, rb);
                if (rb > ov_r_max) ov_r_max = rb;
            } else {
                ui_band_mask_set(base_r_mask, rb);
                if (rb > base_r_max) base_r_max = rb;
            }
        }
        ui_band_mask_or(base_mask, base_r_mask);
        ui_band_mask_or(ov_mask, ov_r_mask);
    }

    uint32_t base_max_band = base_q_max;
    if (base_i_max > base_max_band) base_max_band = base_i_max;
    if (base_t_max > base_max_band) base_max_band = base_t_max;
    if (base_s_max > base_max_band) base_max_band = base_s_max;
    if (base_r_max > base_max_band) base_max_band = base_r_max;

    uint32_t ov_max_band = ov_q_max;
    if (ov_i_max > ov_max_band) ov_max_band = ov_i_max;
    if (ov_t_max > ov_max_band) ov_max_band = ov_t_max;
    if (ov_s_max > ov_max_band) ov_max_band = ov_s_max;
    if (ov_r_max > ov_max_band) ov_max_band = ov_r_max;

    // 6. Shape DirectWrite text runs into base + overlay glyphs (ascending by band when banded).
    uint32_t cn = fb_cn;
    UiGlyphBand base_g_bands[UI_MAX_DRAW_BAND + 1u];
    UiGlyphBand ov_g_bands[UI_MAX_DRAW_BAND + 1u];
    uint32_t base_g_band_n = 0u, ov_g_band_n = 0u;
    const TextRun *caller_runs = runs ? (runs + ic_prefix) : NULL;
    uint32_t caller_rn = run_count - ic_prefix;
    uint32_t base_g = shape_layer_glyphs(
        g->text, caller_runs, caller_rn, text_bytes, text_len, false, base_max_band, base_r_mask,
        g->glyphs, 0u, g->clips, &cn, fb_cn, base_g_bands, &base_g_band_n
    );
    uint32_t ov_g = shape_layer_glyphs(
        g->text, caller_runs, caller_rn, text_bytes, text_len, true, ov_max_band, ov_r_mask,
        g->glyphs, base_g, g->clips, &cn, fb_cn, ov_g_bands, &ov_g_band_n
    );
    UiGlyphBand base_ig_bands[UI_MAX_DRAW_BAND + 1u];
    UiGlyphBand ov_ig_bands[UI_MAX_DRAW_BAND + 1u];
    uint32_t base_ig_band_n = 0u, ov_ig_band_n = 0u;
    uint32_t base_ig = 0u, ov_ig = 0u;
    if (ic_prefix > 0u && runs) {
        base_ig = shape_layer_glyphs(
            g->text, runs, ic_prefix, text_bytes, text_len, false, base_max_band, base_r_mask,
            g->glyphs, base_g + ov_g, g->clips, &cn, fb_cn, base_ig_bands, &base_ig_band_n
        );
        ov_ig = shape_layer_glyphs(
            g->text, runs, ic_prefix, text_bytes, text_len, true, ov_max_band, ov_r_mask,
            g->glyphs, base_g + ov_g + base_ig, g->clips, &cn, fb_cn, ov_ig_bands, &ov_ig_band_n
        );
    }
    uint32_t gn = base_g + ov_g + base_ig + ov_ig;
