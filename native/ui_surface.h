#pragma once
#include "blood_paint.h"

// The Blood shell owns each surface for its entire lifetime. Its offscreen
// viewer and capture controls have a CPU destination, so use the same scene and
// DirectWrite atlas with a DIB instead of starting a driver for readback.
// Build.ps1 gives software.c private names alongside the selected GPU backend.
typedef struct PpRaster PpRaster;
void pp_raster_destroy(PpRaster *g);
#include "viewer_raster.inc"

typedef struct {
    UiGpu *device;
    PpRaster *dib;
    uint32_t strip;
} PpSurface;

extern bool pp_win_viewer_active(void);
extern bool pp_win_capture_active(void);

static PpSurface *pp_surface_create(const UiWinSurface *surf, uint32_t w, uint32_t h, float scale) {
    PpSurface *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    bool panel = surf && surf->kind == UI_WIN_SURFACE_HWND && surf->hwnd &&
        (GetWindowLongPtrW(surf->hwnd, GWL_EXSTYLE) & (WS_EX_LAYERED | WS_EX_TRANSPARENT)) == WS_EX_LAYERED;
    if (panel || (surf && surf->kind == UI_WIN_SURFACE_HEADLESS &&
        (pp_win_viewer_active() || pp_win_capture_active())))
        s->dib = pp_raster_create(surf, w, h, scale);
    // A failed layered attempt is retried with a new DirectComposition HWND.
    if (!s->dib && !panel) s->device = ui_gpu_create(surf, w, h, scale);
    if (!s->device && !s->dib) {
        free(s);
        return NULL;
    }
    return s;
}

static void pp_surface_destroy(PpSurface *s) {
    if (!s) return;
    if (s->dib) pp_raster_destroy(s->dib);
    if (s->device) ui_gpu_destroy(s->device);
    free(s);
}

// Both implementations expose the same typed operations. Dispatch on the
// surface, never on the current thread or which window happens to be active.
#define PP_SURFACE_CALL(op, s, ...) ((s) && (s)->dib ? \
    pp_raster_##op((s)->dib __VA_OPT__(,) __VA_ARGS__) : \
    ui_gpu_##op((s) ? (s)->device : NULL __VA_OPT__(,) __VA_ARGS__))

// As on the GPU, keep one strip slot on the surface. Passing its ID through
// the scene avoids copying a monitor-wide payload into the Blood item buffer.
static void pp_raster_prepare(PpSurface *s, BloodPaint *frame) {
    for (size_t i = 0; i < frame->count; ++i) {
        BloodItem *item = frame->items + i;
        if (item->kind != 2 || !item->data || item->length > 2 * 1024 * 1024) continue;
        uint32_t slot = pp_raster_upload_image(s->dib, s->strip, item->data, item->length, item->a, item->b);
        if (slot) item->texture = s->strip = slot;
        break;
    }
}

static int32_t pp_raster_blit(PpRaster *g, HDC target, const RECT *r) {
    if (!g->ready || !target || !r) return 0;
    int w = r->right - r->left, h = r->bottom - r->top;
    if (w <= 0 || h <= 0 || w > g->w || h > g->h) return 0;
    return BitBlt(target, r->left, r->top, w, h, g->dc, 0, 0, SRCCOPY);
}
