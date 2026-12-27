// D3D11 implementation of the Blood UI Windows renderer ABI.
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include "ui_win.h"
#include "../ui_clips.h"
#include <windows.h>
#include <d3d11_4.h>
#include <d3d11sdklayers.h>
#include <dxgi1_6.h>
#include <stdio.h>
#include <stdlib.h>
#include "d3d11_shaders.h"
#include "ui_limits.inc"

#define COM_RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)
#ifdef UI11_CUSTOM_HOST
#include "ui11_host.h"
#endif
#include "device.h"

typedef struct {
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
    DXGI_FORMAT format;
    uint32_t w, h;
#ifdef UI11_CUSTOM_HOST
    UI11_HOST_TEXTURE_FIELDS
#endif
} TexSlot;

typedef struct {
    ID3D11Buffer *buffer;
    ID3D11ShaderResourceView *srv;
    UINT capacity;
} UiStream;

struct UiGpu {
    UiWinShared *shared;
    UiWinSurface surf;
    uint64_t dev_gen, device_removed_count, recover_backoff_us, next_recover_us;
    uint32_t healthy_presents;
    bool headless, device_lost, swapchain_waitable, frame_latency_ready;
    float scale;
    uint32_t width_pt, height_pt, px_w, px_h, frame_ix, icon_run_prefix;
    IDXGISwapChain3 *swapchain;
    uint64_t swapchain_gen;
    HANDLE frame_waitable;
    ID3D11Texture2D *target_tex, *readback_buf;
    ID3D11RenderTargetView *target_rtv, *swap_rtv;
    uint64_t readback_cap;
    uint32_t readback_w, readback_h;

    ID3D11Fence *fence;
    HANDLE fence_event;
    ID3D11Query *events[3];
    uint64_t fence_next, completed;

    UiText *text;
    QuadInst *quads;
    TriInst *tris;
    GlyphInst *glyphs;
    ClipRect *clips;
    StrokeInst *strokes;
    ImageInst *imgs;
    UiStream streams[6];
    TexSlot atlas, images[MAX_IMAGES], externals[UI_MAX_EXTERNAL];

    uint32_t target_w, target_h;
    // Logical IDs survive device loss, unlike the textures they name.
    bool image_owned[MAX_IMAGES];
    bool have_offscreen, latest_presented;
#ifdef UI11_CUSTOM_HOST
    UI11_HOST_FIELDS
#else
    UINT quad_cap, tri_cap, image_cap, clip_cap;
#endif
};

#include "targets.h"
#include "sync.h"

static void drop_texture(TexSlot *slot) {
    COM_RELEASE(slot->srv);
    COM_RELEASE(slot->tex);
    *slot = (TexSlot){0};
}

#ifdef UI11_CUSTOM_HOST
#include "ui11_host_resources.inc"
#endif

static void release_gpu_objects(UiGpu *g, bool removed) {
    // Context bindings are cleared at the end of every frame. D3D11 holds
    // submitted resources for as long as the driver needs them.
    release_targets(g);
#ifdef UI11_CUSTOM_HOST
    ui11_host_release(g);
#endif
    drop_texture(&g->atlas);
    for (unsigned i = 0; i < MAX_IMAGES; ++i) drop_texture(&g->images[i]);
    for (unsigned i = 0; i < UI_MAX_EXTERNAL; ++i) drop_texture(&g->externals[i]);
    for (unsigned i = 0; i < ARRAYSIZE(g->streams); ++i) {
        COM_RELEASE(g->streams[i].srv);
        COM_RELEASE(g->streams[i].buffer);
        g->streams[i].capacity = 0;
    }
    for (unsigned i = 0; i < ARRAYSIZE(g->events); ++i) COM_RELEASE(g->events[i]);
    COM_RELEASE(g->fence);
    if (g->fence_event) CloseHandle(g->fence_event);
    g->fence_event = NULL;
    g->completed = g->fence_next;
    if (!removed && g->shared) {
        ID3D11DeviceContext_Flush(g->shared->ctx);
    }
}

static bool create_gpu_objects(UiGpu *g) {
    g->dev_gen = g->shared->generation;
    return create_sync(g) && configure_targets(g);
}

#include "ui_recovery.inc"
#include "images.h"
#include "draw.h"

UiGpu *ui_gpu_create(const UiWinSurface *surf, uint32_t w, uint32_t h, float scale) {
    UiGpu *g = calloc(1, sizeof(*g));
    if (!g) return NULL;
    if (surf) g->surf = *surf;
    g->headless = !surf || surf->kind == UI_WIN_SURFACE_HEADLESS;
    g->width_pt = w ? w : 1;
    g->height_pt = h ? h : 1;
    g->scale = isfinite(scale) && scale >= 0.5f ? scale : 1.0f;
#ifdef UI11_CUSTOM_HOST
    ui11_host_allocate(g);
    if (!g->quads || !g->tris || !g->glyphs || !g->clips || !g->imgs) {
        ui_gpu_destroy(g);
        return NULL;
    }
#endif
    g->text = ui_text_create(g->scale);
    g->shared = shared_acquire(g->surf.prefer_warp);
    if (!g->text || !g->shared || !create_gpu_objects(g)) {
        ui_gpu_destroy(g);
        return NULL;
    }
#ifdef UI11_CUSTOM_HOST
    ui11_host_bind_text(g);
#endif
    return g;
}

void ui_gpu_destroy(UiGpu *g) {
    if (!g) return;
    release_gpu_objects(g, g->device_lost);
    shared_release(g->shared, g->surf.prefer_warp);
    if (g->text) ui_text_destroy(g->text);
#ifdef UI11_CUSTOM_HOST
    ui11_host_free(g);
#else
    free(g->quads);
    free(g->tris);
    free(g->glyphs);
    free(g->clips);
    free(g->imgs);
#endif
    free(g->strokes);
    free(g);
}

bool ui_gpu_resize(UiGpu *g, uint32_t w, uint32_t h, float scale) {
    if (!g) return false;
    g->width_pt = w ? w : 1;
    g->height_pt = h ? h : 1;
    if (isfinite(scale) && scale >= 0.5f && scale != g->scale) {
        g->scale = scale;
        ui_text_set_scale(g->text, scale);
    }
    return check_device_ok(g) && configure_targets(g);
}

bool ui_gpu_register_face(UiGpu *g, uint32_t face, const uint8_t *spec, uint64_t len, uint32_t weight) {
    return g && ui_text_register_face(g->text, face, spec, len, weight);
}

#include "ui_inspect.inc"
