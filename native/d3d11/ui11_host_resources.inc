#include "ui_instances.h"
#include "background_upload.h"
#include "wave.h"

#define ui11_host_allocate pp_create_instances
#define ui11_host_reserve pp_reserve_instances
#define ui11_host_images pp_icon_uv
#define ui11_host_texture_id pp_texture_slot
#define ui11_host_record pp_record_wave

static void ui11_host_bind_text(UiGpu *g) {
    pp_bind_glyph_output(g->text, g->glyphs);
}

static void ui11_host_free(UiGpu *g) {
    if (g->quads) VirtualFree(g->quads, 0, MEM_RELEASE);
}

static void ui11_host_release(UiGpu *g) {
    pp_release_wave(g);
    free(g->pp_icons);
    g->pp_icons = NULL;
    g->pp_strip_slot = 0;
}

static UINT ui11_host_atlas_height(UiGpu *g) {
    UINT rows = pp_text_rows(g->text), height = PP_ATLAS_MIN_ROWS;
    while (height < rows) height *= 2;
    return height;
}

#define ui11_host_scale_uvs pp_scale_glyph_uvs

// Consume even on failed frames so a later readback cannot inherit this request.
static SIZE ui11_host_begin(UiGpu *g) {
    SIZE size = {(LONG)g->pp_blit_w, (LONG)g->pp_blit_h};
    ui11_host_cancel(g);
    ui11_host_invalidate(g);
    return size;
}

static bool ui11_host_copy(UiGpu *g, SIZE size) {
    UINT w = size.cx, h = size.cy;
    if (!g->headless || !g->target_tex || !w || !h || w > g->px_w || h > g->px_h ||
        !stage_pixels(g, w, h)) return false;
    copy_pixels(g, g->target_tex, w, h);
    g->pp_copy_w = w;
    g->pp_copy_h = h;
    return true;
}

static void ui11_host_commit(UiGpu *g) {
    g->pp_blit_fence = g->fence_next;
}

int32_t pp_gpu_finish_paint(UiGpu *g, HDC target, const RECT *rect) {
    if (!g || !g->headless || !target || !rect || !g->readback_buf || g->device_lost ||
        !g->pp_blit_fence || g->pp_blit_fence != g->fence_next) return 0;
    int w = rect->right - rect->left, h = rect->bottom - rect->top;
    g->pp_blit_fence = 0;
    if (w <= 0 || h <= 0 || w != (int)g->pp_copy_w || h != (int)g->pp_copy_h) return 0;
    D3D11_MAPPED_SUBRESOURCE map;
    if (!map_pixels(g, &map)) return 0;
    BITMAPINFO info = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER),
        .biWidth = (LONG)(map.RowPitch / 4), .biHeight = -h, .biPlanes = 1,
        .biBitCount = 32, .biCompression = BI_RGB}};
    int lines = SetDIBitsToDevice(target, rect->left, rect->top, w, h, 0, 0, 0, h,
                                  map.pData, &info, DIB_RGB_COLORS);
    unmap_pixels(g);
    return lines > 0;
}
