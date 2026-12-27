#pragma once
#include "ui_storage.h"

// The host writes each active prefix before reading it. Keep the full limits,
// including complex text shaping, without faulting in megabytes of zeroes in
// the CRT for every new window. Windows supplies zero pages on first access.
typedef struct {
    QuadInst quads[MAX_QUADS];
    TriInst tris[MAX_TRIS];
    GlyphInst glyphs[MAX_GLYPHS];
    ClipRect clips[MAX_CLIPS];
    ImageInst imgs[MAX_IMAGE_INSTS];
} PpInstances;

_Static_assert(MAX_QUADS * sizeof(QuadInst) % PP_UI_BLOCK == 0 &&
               MAX_TRIS * sizeof(TriInst) % PP_UI_BLOCK == 0 &&
               MAX_GLYPHS * sizeof(GlyphInst) % PP_UI_BLOCK == 0 &&
               MAX_CLIPS * sizeof(ClipRect) % PP_UI_BLOCK == 0 &&
               MAX_IMAGE_INSTS * sizeof(ImageInst) % PP_UI_BLOCK == 0,
               "Frame storage boundaries must be page aligned");
extern void pp_bind_glyph_output(UiText *t, GlyphInst *output);

static void pp_create_instances(UiGpu *g) {
    PpInstances *data = VirtualAlloc(NULL, sizeof(*data), MEM_RESERVE, PAGE_READWRITE);
    if (!data) return;
    g->quads = data->quads;
    g->tris = data->tris;
    g->glyphs = data->glyphs;
    g->clips = data->clips;
    g->imgs = data->imgs;
}

static bool pp_instance_prefix(void *p, size_t *committed, uint64_t count, size_t stride, size_t max) {
    size_t need = count < max ? (size_t)count : max;
    return pp_commit_pages(p, committed, need * stride, max * stride);
}

static bool pp_reserve_instances(UiGpu *g, uint32_t q, uint32_t t, uint32_t images,
                                 uint32_t clips, uint32_t runs) {
    // The host prepends at most one sidebar quad. Each run belongs to a
    // single layer and band, and can append at most one text clip. Glyph
    // expansion is data-dependent and grows at the actual point of emission.
    size_t *bytes = g->pp_instance_bytes;
    return pp_instance_prefix(g->quads, &bytes[0], (uint64_t)q + 1, sizeof(QuadInst), MAX_QUADS) &&
           pp_instance_prefix(g->tris, &bytes[1], t, sizeof(TriInst), MAX_TRIS) &&
           pp_instance_prefix(g->imgs, &bytes[2], images, sizeof(ImageInst), MAX_IMAGE_INSTS) &&
           pp_instance_prefix(g->clips, &bytes[3], (uint64_t)clips + runs, sizeof(ClipRect), MAX_CLIPS);
}

// Resolve packed icon IDs before draw_images batches adjacent equal textures.
#include "ui_icon_sheet.h"

static uint32_t pp_texture_slot(uint32_t id) {
    return pp_palette_icon(id) ? pp_icon_slot(id) : id;
}

static void pp_icon_uv(UiGpu *g, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        ImageInst *im = &g->imgs[i];
        if ((im->image & 0xc0000000u) != 0x40000000u) continue;
        uint32_t slot = pp_icon_slot(im->image);
        if (slot == 0 || slot > MAX_IMAGES) continue;
        TexSlot *sheet = &g->images[slot - 1];
        if (!sheet->tex || !pp_icon_cell(im->image, sheet->w, sheet->h, &im->uv)) continue;
        // The pixel shader reads the palette index, while draw_images groups
        // these instances by their common texture slot.
        if (!pp_palette_icon(im->image)) im->image = slot;
    }
}

enum { PP_ATLAS_MIN_ROWS = 64 };
extern uint32_t pp_text_rows(const UiText *t);

// Both GPU hosts grow their R8 atlas by powers of two.
static void pp_scale_glyph_uvs(UiGpu *g, uint32_t count, uint32_t height) {
    // The host emits fresh UVs normalized to UI_ATLAS_DIM every frame.
    // Both V values are positive normal binary16 (at least 1/2048). Scaling
    // by a power of two changes only their exponents, with no rounding.
    uint16_t bias = 0;
    for (; height < UI_ATLAS_DIM; height *= 2) bias += 1u << 10;
    if (bias) {
        for (uint32_t i = 0; i < count; ++i) {
            GlyphInst *glyph = &g->glyphs[i];
            uint16_t pos[2], size[2];
            memcpy(pos, &glyph->uv_pos, sizeof pos);
            memcpy(size, &glyph->uv_size, sizeof size);
            pos[1] += bias;
            size[1] += bias;
            memcpy(&glyph->uv_pos, pos, sizeof pos);
            memcpy(&glyph->uv_size, size, sizeof size);
        }
    }
}
