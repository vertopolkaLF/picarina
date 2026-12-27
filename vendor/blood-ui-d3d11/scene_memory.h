#pragma once

// Scratch is rebuilt every frame. Never copy the previous frame on growth.
static void *scene_space(void *old, UINT *cap, uint64_t need, UINT limit, size_t stride) {
    if (need > limit) need = limit;
    if (*cap >= need) return old;
    UINT n = 16;
    while (n < need) n *= 2;
    if (n > limit) n = limit;
    void *next = malloc(n * stride);
    if (!next) return NULL;
    free(old);
    *cap = n;
    return next;
}

static bool reserve_scene(UiGpu *g, UINT q, UINT t, UINT i, UINT c, UINT runs) {
    // The sidebar can prepend one quad. Each run appends at most one clip.
#define RESERVE(field, cap, count, limit) do { \
    void *next = scene_space(g->field, &g->cap, count, limit, sizeof(*g->field)); \
    if (!next && (count)) return false; \
    g->field = next; \
} while (0)
    RESERVE(quads, quad_cap, (uint64_t)q + 1, MAX_QUADS);
    RESERVE(tris, tri_cap, t, MAX_TRIS);
    RESERVE(imgs, image_cap, i, MAX_IMAGE_INSTS);
    RESERVE(clips, clip_cap, (uint64_t)c + runs, MAX_CLIPS);
#undef RESERVE
    // Shaping has a fixed output limit and no reliable input-to-glyph ratio.
    if (runs && !g->glyphs) g->glyphs = malloc(MAX_GLYPHS * sizeof(*g->glyphs));
    return !runs || g->glyphs != NULL;
}

// Normalized Y and height are exact binary16 multiples of 1/2048.
// Nonzero values are normal, so a power-of-two scale changes only the exponent.
_Static_assert(UI_ATLAS_DIM == 2048, "Review glyph UV encoding for new atlas size");
_Static_assert(offsetof(GlyphInst, uv_size) == offsetof(GlyphInst, uv_pos) + 4,
               "Expected adjacent half2 UV fields");
static UINT atlas_row(uint16_t bits) {
    if (bits >= 0x3c00u) return UI_ATLAS_DIM;
    return bits ? ((bits & 1023u) | 1024u) >> (14u - (bits >> 10)) : 0;
}

static bool update_atlas(UiGpu *g, uint32_t count) {
    if (!count) return true;
    // Leave a gutter for fractional positioning at the bottom edge.
    UINT h = g->atlas.h ? g->atlas.h : 128;
    // A cached glyph can lie beyond the current texture after device recovery.
    for (UINT i = 0; i < count && h < UI_ATLAS_DIM; ++i) {
        uint16_t uv[4];
        memcpy(uv, (uint8_t *)&g->glyphs[i] + offsetof(GlyphInst, uv_pos), sizeof(uv));
        UINT end = atlas_row(uv[1]) + atlas_row(uv[3]);
        while (h < UI_ATLAS_DIM && h <= end) h *= 2;
    }
    const uint8_t *src = ui_text_atlas(g->text);
    uint32_t lo, hi;
    if (h != g->atlas.h) {
        if (!make_texture(g, &g->atlas, UI_ATLAS_DIM, h, DXGI_FORMAT_R8_UNORM, src, UI_ATLAS_DIM))
            return false;
        ui_text_take_dirty(g->text, &lo, &hi);
    } else if (ui_text_take_dirty(g->text, &lo, &hi) && lo < h) {
        // Full invalidation covers the CPU atlas. Growth always reloads its prefix.
        D3D11_BOX box = {0, lo, 0, UI_ATLAS_DIM, hi < h ? hi : h, 1};
        ID3D11DeviceContext_UpdateSubresource(g->shared->ctx, (ID3D11Resource *)g->atlas.tex,
            0, &box, src + (size_t)lo * UI_ATLAS_DIM, UI_ATLAS_DIM, 0);
    }
    if (h < UI_ATLAS_DIM) {
        UINT bias = 0;
        for (UINT n = h; n < UI_ATLAS_DIM; n *= 2) bias += 1024;
        for (UINT i = 0; i < count; ++i) {
            uint16_t uv[4];
            memcpy(uv, (uint8_t *)&g->glyphs[i] + offsetof(GlyphInst, uv_pos), sizeof(uv));
            if (uv[1]) uv[1] += bias;
            if (uv[3]) uv[3] += bias;
            memcpy((uint8_t *)&g->glyphs[i] + offsetof(GlyphInst, uv_pos), uv, sizeof(uv));
        }
    }
    return true;
}
