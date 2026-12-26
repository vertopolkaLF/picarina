// Included in the private copy of Blood's d3d12_win.c. Keep the stock shaders,
// three in-flight frames and scene limits. Size upload memory after shaping.
_Static_assert(RING_ALIGN % 256 == 0 && RING_ALIGN % sizeof(QuadInst) == 0 &&
               RING_ALIGN % sizeof(TriInst) == 0 && RING_ALIGN % sizeof(GlyphInst) == 0 &&
               RING_ALIGN % sizeof(ClipRect) == 0 && RING_ALIGN % sizeof(StrokeInst) == 0 &&
               RING_ALIGN % sizeof(ImageInst) == 0, "Blood UI frame strides changed");

// Resolve packed icon IDs before draw_images batches adjacent equal textures.
// Layout matches ICON_RASTER_PX and ICON_CELL in src/icons.blood.
static void pp_icon_uv(UiGpu *g, uint32_t count) {
    enum { side = 48, cell = side + 2 };
    for (uint32_t i = 0; i < count; ++i) {
        ImageInst *im = &g->imgs[i];
        if ((im->image & 0xc0000000u) != 0x40000000u) continue;
        uint32_t slot = im->image & 0xffffu;
        uint32_t index = (im->image >> 16) & 0x3fffu;
        if (slot == 0 || slot > MAX_IMAGES) continue;
        TexSlot *sheet = &g->images[slot - 1];
        if (!sheet->tex || sheet->w < cell || sheet->h < cell) continue;
        uint32_t cols = sheet->w / cell;
        if (index >= cols * (sheet->h / cell)) continue;
        float x = (float)(index % cols * cell + 1);
        float y = (float)(index / cols * cell + 1);
        im->uv = (blood_f32x4){x / sheet->w, y / sheet->h,
                               (x + side) / sheet->w, (y + side) / sheet->h};
        im->image = slot;
    }
}

enum { PP_ATLAS_MIN_ROWS = 64 };
extern uint32_t pp_text_rows(const UiText *t);

// The DirectWrite shelf stays 2048 pixels wide. Allocate its GPU mirror only
// as tall as the used rows require, preserving the full capacity at high DPI.
static bool pp_prepare_atlas(UiGpu *g, uint32_t count) {
    uint32_t required = pp_text_rows(g->text);
    uint32_t height = PP_ATLAS_MIN_ROWS;
    while (height < required) height *= 2;
    if (height != g->pp_atlas_height) {
        ID3D12Device *dev = g->shared->device;
        ID3D12Resource *next = create_tex2d(dev, UI_ATLAS_DIM, height, DXGI_FORMAT_R8_UNORM,
            D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, NULL);
        if (!next) return false;
        // The SRV is shared by all frame slots, even when no rows changed.
        wait_gpu_idle(g);
        COM_RELEASE(g->atlas_tex);
        g->atlas_tex = next;
        g->pp_atlas_height = height;
        write_tex_srv(dev, next, DXGI_FORMAT_R8_UNORM, srv_cpu(g, SRV_SLOT_ATLAS));
        ui_text_mark_all_dirty(g->text);
    }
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
    if (g->ring_buf) wait_gpu_idle(g);
    if (!pp_map_upload(dev, bytes * RING_COUNT, &g->ring_buf, &g->ring_ptr)) return false;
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
    for (unsigned slot = 0; slot < RING_COUNT; ++slot) {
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
