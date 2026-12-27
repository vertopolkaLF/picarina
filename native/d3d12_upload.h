// Included in the private copy of Blood's d3d12_win.c. Keep three in-flight
// frames for visible surfaces and the original scene limits.
// A headless render waits for its own fence before returning.
_Static_assert(RING_ALIGN % 256 == 0 && RING_ALIGN % sizeof(QuadInst) == 0 &&
               RING_ALIGN % sizeof(TriInst) == 0 && RING_ALIGN % sizeof(GlyphInst) == 0 &&
               RING_ALIGN % sizeof(ClipRect) == 0 && RING_ALIGN % sizeof(StrokeInst) == 0 &&
               RING_ALIGN % sizeof(ImageInst) == 0, "Blood UI frame strides changed");

static uint32_t pp_frame_slots(const UiGpu *g) {
    return g->headless ? 1u : RING_COUNT;
}

#include "ui_instances.h"

// The DirectWrite shelf stays 2048 pixels wide. Allocate its GPU mirror only
// as tall as the used rows require, preserving the full capacity at high DPI.
static bool pp_prepare_atlas(UiGpu *g, uint32_t count) {
    uint32_t required = pp_text_rows(g->text);
    if (!required && !count && !g->atlas_tex) return true;
    uint32_t height = PP_ATLAS_MIN_ROWS;
    while (height < required) height *= 2;
    if (height != g->pp_atlas_height) {
        ID3D12Device *dev = g->shared->device;
        ID3D12Resource *next = create_tex2d(dev, UI_ATLAS_DIM, height, DXGI_FORMAT_R8_UNORM,
            D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, NULL);
        if (!next) return false;
        // The SRV is shared by all frame slots, even when no rows changed.
        if (!wait_gpu_idle(g)) {
            COM_RELEASE(next);
            return false;
        }
        COM_RELEASE(g->atlas_tex);
        g->atlas_tex = next;
        g->pp_atlas_height = height;
        write_tex_srv(dev, next, DXGI_FORMAT_R8_UNORM, srv_cpu(g, SRV_SLOT_ATLAS));
        ui_text_mark_all_dirty(g->text);
    }
    pp_scale_glyph_uvs(g, count, height);
    return true;
}

static bool pp_map_upload(ID3D12Device *dev, uint64_t bytes,
                          ID3D12Resource **buffer, uint8_t **mapped) {
    ID3D12Resource *next = create_buffer(dev, D3D12_HEAP_TYPE_UPLOAD, bytes,
                                       D3D12_RESOURCE_STATE_GENERIC_READ);
    if (!next) return false;
    D3D12_RANGE no_reads = {0, 0};
    void *ptr = NULL;
    if (FAILED(ID3D12Resource_Map(next, 0, &no_reads, &ptr)) || !ptr) {
        COM_RELEASE(next);
        return false;
    }
    if (*buffer) ID3D12Resource_Unmap(*buffer, 0, NULL);
    COM_RELEASE(*buffer);
    *buffer = next;
    *mapped = ptr;
    return true;
}

static bool pp_reserve_frame(UiGpu *g, uint32_t q, uint32_t t, uint32_t glyphs,
                             uint32_t clips, uint32_t strokes, uint32_t images) {
    const uint32_t need[] = {q, t, glyphs, clips, strokes, images};
    const uint32_t stride[] = {sizeof(QuadInst), sizeof(TriInst), sizeof(GlyphInst),
                               sizeof(ClipRect), sizeof(StrokeInst), sizeof(ImageInst)};
    uint32_t cap[6];
    bool grow = !g->ring_buf;
    for (unsigned i = 0; i < 6; ++i) {
        cap[i] = g->ring_buf ? g->pp_capacity[i] : 0;
        if (need[i] > cap[i]) grow = true;
    }
    if (!grow) return true;

    // Each SRV starts on a whole element, each frame on a CBV boundary.
    uint64_t offsets[6], bytes = RING_ALIGN;
    for (unsigned i = 0; i < 6; ++i) {
        if (!cap[i]) cap[i] = 16;
        while (cap[i] < need[i]) cap[i] *= 2;
        offsets[i] = bytes;
        bytes = align_up_any(bytes + (uint64_t)cap[i] * stride[i], RING_ALIGN);
    }
    ID3D12Device *dev = g->shared->device;
    // Growing replaces the descriptors of ALL slots, including in-flight ones.
    if (g->ring_buf && !wait_gpu_idle(g)) return false;
    if (!pp_map_upload(dev, bytes * pp_frame_slots(g), &g->ring_buf, &g->ring_ptr)) return false;
    memcpy(g->pp_capacity, cap, sizeof cap);
    g->ring_slot_bytes = bytes;
    g->ring_gpu = ID3D12Resource_GetGPUVirtualAddress(g->ring_buf);
    g->off_uni = 0;
    g->off_quads = offsets[0];
    g->off_tris = offsets[1];
    g->off_glyphs = offsets[2];
    g->off_clips = offsets[3];
    g->off_strokes = offsets[4];
    g->off_images = offsets[5];
    for (unsigned slot = 0; slot < pp_frame_slots(g); ++slot) {
        for (unsigned i = 0; i < 6; ++i) {
            write_buf_srv(dev, g->ring_buf, slot * bytes + offsets[i], cap[i], stride[i],
                          srv_cpu(g, slot * SRV_RING_STRIDE + i));
        }
    }
    return true;
}

// Called after the previous atlas copy fence. Stage changed rows contiguously
// at offset zero even when their destination is near the bottom of the atlas.
static bool pp_reserve_rows(UiGpu *g, uint32_t rows) {
    if (g->atlas_upload && g->pp_rows >= rows) return true;
    uint32_t capacity = 32;
    while (capacity < rows) capacity *= 2;
    if (!pp_map_upload(g->shared->device, (uint64_t)capacity * UI_ATLAS_DIM,
                       &g->atlas_upload, &g->atlas_upload_ptr)) return false;
    g->pp_rows = capacity;
    return true;
}
