// Included after UiText in the private Windows host. Reserve stable addresses
// for the atlas, shape cache, and optional compact glyph storage, committing
// only the portions used by this window. A cache miss can safely fall back to
// the host's scratch glyphs.
#include "ui_storage.h"
enum {
    PP_ATLAS_BYTES = UI_ATLAS_DIM * UI_ATLAS_DIM,
    PP_GLYPH_BYTES = SHAPE_CACHE_GLYPH_CAP * sizeof(ShapedGlyph)
};
_Static_assert(PP_ATLAS_BYTES % PP_UI_BLOCK == 0 &&
               PP_GLYPH_BYTES % PP_UI_BLOCK == 0 &&
               SHAPE_CACHE_TEXT_CAP % PP_UI_BLOCK == 0,
               "Text cache boundaries must be page aligned");
#ifdef PP_GLYPH_STORAGE
enum {
    PP_GLYPH_ENTRY_BYTES = GLYPH_CAP * sizeof(GlyphEntry),
    PP_GLYPH_INDEX_BYTES = GLYPH_CAP * sizeof(uint16_t)
};
_Static_assert(GLYPH_CAP <= UINT16_MAX,
               "1-based glyph indices must fit in uint16_t");
_Static_assert(PP_GLYPH_ENTRY_BYTES % PP_UI_BLOCK == 0 &&
               PP_GLYPH_INDEX_BYTES % PP_UI_BLOCK == 0,
               "Glyph storage boundaries must be page aligned");
#endif

static void pp_reserve_text(UiText *t) {
    size_t total = (size_t)PP_ATLAS_BYTES + PP_GLYPH_BYTES + SHAPE_CACHE_TEXT_CAP;
#ifdef PP_GLYPH_STORAGE
    total += (size_t)PP_GLYPH_ENTRY_BYTES + PP_GLYPH_INDEX_BYTES;
#endif
    t->atlas = VirtualAlloc(NULL, total, MEM_RESERVE, PAGE_READWRITE);
    if (!t->atlas) return;
    t->sc_glyphs = (ShapedGlyph *)(t->atlas + PP_ATLAS_BYTES);
    t->sc_text = t->atlas + PP_ATLAS_BYTES + PP_GLYPH_BYTES;
#ifdef PP_GLYPH_STORAGE
    t->pp_glyph_entries = (GlyphEntry *)(t->sc_text + SHAPE_CACHE_TEXT_CAP);
    t->pp_glyph_ix = (uint16_t *)((uint8_t *)t->pp_glyph_entries + PP_GLYPH_ENTRY_BYTES);
#endif
}

// Only the renderer output buffer is reserved virtual memory. Text measurement
// and standalone callers supply their own already writable glyph arrays.
void pp_bind_glyph_output(UiText *t, GlyphInst *output) {
    if (t) t->pp_output = output;
}

static bool pp_cache_shape(UiText *t, size_t glyphs, size_t bytes) {
    return pp_commit_pages(t->sc_glyphs, &t->pp_glyph_bytes,
                          glyphs * sizeof(ShapedGlyph), PP_GLYPH_BYTES) &&
           pp_commit_pages(t->sc_text, &t->pp_text_bytes, bytes, SHAPE_CACHE_TEXT_CAP);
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

#ifdef PP_GLYPH_STORAGE
static void pp_reset_glyphs(UiText *t) {
    t->pp_glyph_count = 0u;
    if (t->pp_glyph_ix_ready) {
        if (VirtualFree(t->pp_glyph_ix, PP_GLYPH_INDEX_BYTES, MEM_DECOMMIT)) {
            t->pp_glyph_ix_ready = false;
        } else {
            memset(t->pp_glyph_ix, 0, PP_GLYPH_INDEX_BYTES);
        }
    }
    if (t->pp_glyph_entry_bytes) {
        if (VirtualFree(t->pp_glyph_entries, t->pp_glyph_entry_bytes, MEM_DECOMMIT)) {
            t->pp_glyph_entry_bytes = 0u;
        }
    }
}

static const GlyphEntry *pp_glyph_find(const UiText *t, uint64_t key, uint32_t *out_ix) {
    uint32_t home = (uint32_t)((key * 0x9E3779B97F4A7C15uLL) >> (64u - GLYPH_BITS));
    if (!t->pp_glyph_count) {
        *out_ix = home;
        return NULL;
    }
    uint32_t ix = GLYPH_CAP;
    for (uint32_t probe = 0u; probe < 64u; probe++) {
        uint32_t i = (home + probe) & (GLYPH_CAP - 1u);
        uint16_t id = t->pp_glyph_ix[i];
        if (!id) { ix = i; break; }
        const GlyphEntry *e = &t->pp_glyph_entries[id - 1u];
        if (e->key == key) return e;
    }
    *out_ix = ix;
    return NULL;
}

static GlyphEntry *pp_glyph_prepare(UiText *t) {
    if (t->pp_glyph_count >= GLYPH_CAP) {
        t->atlas_full = true;
        return NULL;
    }
    if (!t->pp_glyph_ix_ready) {
        if (!VirtualAlloc(t->pp_glyph_ix, PP_GLYPH_INDEX_BYTES, MEM_COMMIT, PAGE_READWRITE)) {
            return NULL;
        }
        t->pp_glyph_ix_ready = true;
    }
    size_t need = (size_t)(t->pp_glyph_count + 1u) * sizeof(GlyphEntry);
    if (!pp_commit_pages(t->pp_glyph_entries, &t->pp_glyph_entry_bytes, need, PP_GLYPH_ENTRY_BYTES)) return NULL;
    return &t->pp_glyph_entries[t->pp_glyph_count];
}

static const GlyphEntry *pp_glyph_commit(UiText *t, uint32_t ix, const GlyphEntry *e) {
    t->pp_glyph_ix[ix] = (uint16_t)(++t->pp_glyph_count);
    return e;
}
#endif
