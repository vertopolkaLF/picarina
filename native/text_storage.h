// Included after UiText in the private Windows host. Reserve stable addresses
// for the atlas and shape cache, but commit only the portions used by this
// window. A cache miss can safely fall back to the host's scratch glyphs.
enum {
    PP_TEXT_BLOCK = 64 * 1024,
    PP_ATLAS_BYTES = UI_ATLAS_DIM * UI_ATLAS_DIM,
    PP_GLYPH_BYTES = SHAPE_CACHE_GLYPH_CAP * sizeof(ShapedGlyph)
};
_Static_assert(PP_ATLAS_BYTES % PP_TEXT_BLOCK == 0 &&
               PP_GLYPH_BYTES % PP_TEXT_BLOCK == 0 &&
               SHAPE_CACHE_TEXT_CAP % PP_TEXT_BLOCK == 0,
               "Text cache boundaries must be page aligned");

static void pp_reserve_text(UiText *t) {
    t->atlas = VirtualAlloc(NULL, PP_ATLAS_BYTES + PP_GLYPH_BYTES + SHAPE_CACHE_TEXT_CAP,
                            MEM_RESERVE, PAGE_READWRITE);
    if (!t->atlas) return;
    t->sc_glyphs = (ShapedGlyph *)(t->atlas + PP_ATLAS_BYTES);
    t->sc_text = t->atlas + PP_ATLAS_BYTES + PP_GLYPH_BYTES;
}

static bool pp_commit_text(void *base, size_t *committed, size_t bytes, size_t limit) {
    if (bytes > limit) return false;
    if (bytes <= *committed) return true;
    size_t next = (bytes + PP_TEXT_BLOCK - 1) / PP_TEXT_BLOCK * PP_TEXT_BLOCK;
    if (!VirtualAlloc((uint8_t *)base + *committed, next - *committed,
                      MEM_COMMIT, PAGE_READWRITE)) return false;
    *committed = next;
    return true;
}

static bool pp_cache_shape(UiText *t, size_t glyphs, size_t bytes) {
    return pp_commit_text(t->sc_glyphs, &t->pp_glyph_bytes,
                          glyphs * sizeof(ShapedGlyph), PP_GLYPH_BYTES) &&
           pp_commit_text(t->sc_text, &t->pp_text_bytes, bytes, SHAPE_CACHE_TEXT_CAP);
}

static void pp_reset_atlas(UiText *t) {
    if (!t->pp_atlas_bytes) return;
    // A font or DPI change invalidates every glyph. New pages are zeroed by
    // Windows, including the one-pixel gutters used for bilinear filtering.
    if (VirtualFree(t->atlas, t->pp_atlas_bytes, MEM_DECOMMIT)) {
        t->pp_atlas_bytes = 0;
    } else {
        memset(t->atlas, 0, t->pp_atlas_bytes);
    }
}

// Includes the last row's bilinear gutter and any page alignment padding.
uint32_t pp_text_rows(const UiText *t) {
    return (uint32_t)(t->pp_atlas_bytes / UI_ATLAS_DIM);
}
