// Experimental Windows renderer for the Blood UI host ABI. Included only
// in the private package prepared by UiD3D11.ps1. No changes to Blood code
// or to the window manager are needed when selecting the other renderer.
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
#include "device.h"

typedef struct {
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
    DXGI_FORMAT format;
    uint32_t w, h;
    bool pp_computed;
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

    // Picarina adapters. Each host owns its icon sheet and backdrop.
    size_t pp_instance_bytes[4];
    uint32_t pp_strip_slot, pp_pending_wave;
    uint32_t pp_blit_w, pp_blit_h, pp_target_w, pp_target_h;
    uint32_t pp_copy_w, pp_copy_h;
    uint64_t pp_blit_fence;
    bool pp_native;
    struct PpGpuWave *pp_wave;
    struct PpIconSheet *pp_icons;
};

#include "ui_instances.h"
#include "background_upload.h"
#include "targets.h"
#include "sync.h"

static void drop_texture(TexSlot *slot) {
    COM_RELEASE(slot->srv);
    COM_RELEASE(slot->tex);
    *slot = (TexSlot){0};
}

#include "wave.h"

static void release_gpu_objects(UiGpu *g, bool removed) {
    // Context bindings are cleared at the end of every frame. D3D11 holds
    // submitted resources for as long as the driver needs them.
    release_targets(g);
    pp_release_wave(g);
    free(g->pp_icons);
    g->pp_icons = NULL;
    g->pp_strip_slot = 0;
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
#include "ui_chrome.h"
#include "draw.h"

UiGpu *ui_gpu_create(const UiWinSurface *surf, uint32_t w, uint32_t h, float scale) {
    UiGpu *g = calloc(1, sizeof(*g));
    if (!g) return NULL;
    if (surf) g->surf = *surf;
    g->headless = !surf || surf->kind == UI_WIN_SURFACE_HEADLESS;
    g->width_pt = w ? w : 1;
    g->height_pt = h ? h : 1;
    g->scale = isfinite(scale) && scale >= 0.5f ? scale : 1.0f;
    pp_create_instances(g);
    g->text = ui_text_create(g->scale);
    g->shared = shared_acquire(g->surf.prefer_warp);
    if (!g->quads || !g->text || !g->shared || !create_gpu_objects(g)) {
        ui_gpu_destroy(g);
        return NULL;
    }
    pp_bind_glyph_output(g->text, g->glyphs);
    return g;
}

void ui_gpu_destroy(UiGpu *g) {
    if (!g) return;
    release_gpu_objects(g, g->device_lost);
    shared_release(g->shared, g->surf.prefer_warp);
    if (g->text) ui_text_destroy(g->text);
    if (g->quads) VirtualFree(g->quads, 0, MEM_RELEASE);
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
