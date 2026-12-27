// Native controls always need their pixels immediately. Piggyback the copy
// on the render submission, then pass its padded rows straight to GDI. The
// ordinary read_pixels path remains available to other headless callers.
// The same offscreen surface paints the toolbar, gallery, and status bar.
// A two-MiB target covers a 3840x128 strip. Larger one-off canvases always
// return to the normal exact-size allocation on the next resize. Keep the
// logical viewport and scissor exact, even when the backing store is larger.
static bool pp_fit_paint_target(UiGpu *g, uint32_t *w, uint32_t *h) {
    if (!g->pp_native || !g->headless || !g->target_tex) return false;
    uint32_t tw = *w > g->pp_target_w ? *w : g->pp_target_w;
    uint32_t th = *h > g->pp_target_h ? *h : g->pp_target_h;
    if ((uint64_t)tw * th > 512 * 1024) return false;
    if (tw == g->pp_target_w && th == g->pp_target_h) {
        g->px_w = *w;
        g->px_h = *h;
        return true;
    }
    *w = tw;
    *h = th;
    return false;
}

static uint32_t pp_blit_pitch(const UiGpu *g) {
    return (uint32_t)align_up((uint64_t)g->pp_blit_w * 4, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
}

static bool pp_record_blit(UiGpu *g) {
    uint32_t w = g->pp_blit_w, h = g->pp_blit_h;
    if (!g->headless || !g->target_tex || !w || !h || w > g->px_w || h > g->px_h) return false;
    uint32_t pitch = pp_blit_pitch(g);
    uint64_t bytes = (uint64_t)pitch * h;
    // Headless submissions finish before returning. The preceding readback
    // has already been unmapped, even if the next panel has another size.
    if (!g->readback_buf || g->readback_cap < bytes) {
        ID3D12Resource *buf = create_buffer(g->shared->device, D3D12_HEAP_TYPE_READBACK,
                                           bytes, D3D12_RESOURCE_STATE_COPY_DEST);
        if (!buf) return false;
        COM_RELEASE(g->readback_buf);
        g->readback_buf = buf;
        g->readback_cap = bytes;
    }
    D3D12_TEXTURE_COPY_LOCATION src = {
        .pResource = g->target_tex, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX
    };
    D3D12_TEXTURE_COPY_LOCATION dst = {
        .pResource = g->readback_buf, .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
        .PlacedFootprint.Footprint = {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, w, h, 1, pitch}
    };
    D3D12_BOX region = {0, 0, 0, w, h, 1};
    barrier_transition(g->cmd, g->target_tex, g->target_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyTextureRegion(g->cmd, &dst, 0, 0, 0, &src, &region);
    barrier_transition(g->cmd, g->target_tex, D3D12_RESOURCE_STATE_COPY_SOURCE, g->target_state);
    return true;
}

int32_t pp_gpu_finish_paint(UiGpu *g, HDC target, const RECT *rect) {
    if (!g || !g->headless || !target || !rect || !g->readback_buf || !g->fence ||
        g->device_lost || !g->pp_blit_fence || g->pp_blit_fence != g->fence_next) return 0;
    uint64_t complete = ID3D12Fence_GetCompletedValue(g->fence);
    if (complete < g->pp_blit_fence || complete == UINT64_MAX) return 0;
    int w = rect->right - rect->left, h = rect->bottom - rect->top;
    if (w != (int)g->pp_blit_w || h != (int)g->pp_blit_h) return 0;
    uint32_t pitch = pp_blit_pitch(g);
    g->pp_blit_w = g->pp_blit_h = 0;
    g->pp_blit_fence = 0;
    D3D12_RANGE read = {0, (SIZE_T)pitch * h}, no_writes = {0, 0};
    void *pixels = NULL;
    if (FAILED(ID3D12Resource_Map(g->readback_buf, 0, &read, &pixels)) || !pixels) return 0;
    // biWidth describes the stride. Only the requested rectangle is visible.
    BITMAPINFO info = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER),
        .biWidth = (LONG)(pitch / 4), .biHeight = -h, .biPlanes = 1,
        .biBitCount = 32, .biCompression = BI_RGB}};
    int lines = SetDIBitsToDevice(target, rect->left, rect->top, w, h, 0, 0, 0, h,
                                  pixels, &info, DIB_RGB_COLORS);
    ID3D12Resource_Unmap(g->readback_buf, 0, &no_writes);
    return lines > 0;
}
