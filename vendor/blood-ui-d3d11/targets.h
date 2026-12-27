#pragma once
#include <math.h>
#include <string.h>

static void release_targets(UiGpu *g) {
    COM_RELEASE(g->target_rtv);
    COM_RELEASE(g->target_tex);
    COM_RELEASE(g->readback_buf);
    COM_RELEASE(g->swap_rtv);
    if (g->frame_waitable) CloseHandle(g->frame_waitable);
    g->frame_waitable = NULL;
    g->swapchain_waitable = g->frame_latency_ready = false;
    COM_RELEASE(g->swapchain);
    g->target_w = g->target_h = g->readback_w = g->readback_h = 0;
    g->readback_cap = 0;
    g->have_offscreen = g->latest_presented = false;
#ifdef UI11_CUSTOM_HOST
    ui11_host_invalidate(g);
    ui11_host_cancel(g);
#endif
}

static void wait_frame_latency(UiGpu *g, DWORD timeout_ms) {
    if (g->frame_waitable && !g->frame_latency_ready &&
        WaitForSingleObject(g->frame_waitable, timeout_ms) == WAIT_OBJECT_0)
        g->frame_latency_ready = true;
}

// Keep the union of small panel sizes, but shed a one-off large allocation on resize.
static void fit_extent(UINT *w, UINT *h, UINT old_w, UINT old_h) {
    UINT x = *w > old_w ? *w : old_w, y = *h > old_h ? *h : old_h;
    if ((uint64_t)x * y <= 512u * 1024u) { *w = x; *h = y; }
}

static bool make_rtv(UiGpu *g, ID3D11Texture2D *tex, ID3D11RenderTargetView **view) {
    D3D11_RENDER_TARGET_VIEW_DESC desc = {
        .Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D
    };
    return SUCCEEDED(ID3D11Device_CreateRenderTargetView(g->shared->device, (ID3D11Resource *)tex, &desc, view));
}

static bool ensure_offscreen(UiGpu *g) {
    UINT w = g->px_w, h = g->px_h;
#ifdef UI11_CUSTOM_HOST
    if (ui11_host_reuse_target(g) && g->headless) fit_extent(&w, &h, g->target_w, g->target_h);
#endif
    if (g->target_rtv && g->target_w == w && g->target_h == h) return true;
    D3D11_TEXTURE2D_DESC desc = {
        .Width = w, .Height = h, .MipLevels = 1, .ArraySize = 1, .SampleDesc = {1, 0},
        .Format = DXGI_FORMAT_B8G8R8A8_TYPELESS, .BindFlags = D3D11_BIND_RENDER_TARGET
    };
    ID3D11Texture2D *tex = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g->shared->device, &desc, NULL, &tex))) return false;
    if (!make_rtv(g, tex, &rtv)) { COM_RELEASE(tex); return false; }
    COM_RELEASE(g->target_rtv);
    COM_RELEASE(g->target_tex);
    g->target_tex = tex;
    g->target_rtv = rtv;
    g->target_w = w;
    g->target_h = h;
    return true;
}

static bool create_swapchain(UiGpu *g, UINT w, UINT h) {
    bool composition = g->surf.kind == UI_WIN_SURFACE_DCOMP;
    if (!composition && (g->surf.kind != UI_WIN_SURFACE_HWND || !g->surf.hwnd)) return false;
    DXGI_SWAP_CHAIN_DESC1 desc = {
        .Width = w, .Height = h, .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc = {1, 0},
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2, .Scaling = DXGI_SCALING_STRETCH,
        // Keep the last presented buffer readable for on-demand PNG export.
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,
        .AlphaMode = composition ? DXGI_ALPHA_MODE_PREMULTIPLIED : DXGI_ALPHA_MODE_IGNORE,
        .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT
    };
    IDXGIFactory6 *factory = g->shared->factory;
    IUnknown *dev = (IUnknown *)g->shared->device;
    IDXGISwapChain1 *sc = NULL;
    for (;;) {
        HRESULT hr = composition ?
            IDXGIFactory6_CreateSwapChainForComposition(factory, dev, &desc, NULL, &sc) :
            IDXGIFactory6_CreateSwapChainForHwnd(factory, dev, (HWND)g->surf.hwnd, &desc, NULL, NULL, &sc);
        if (SUCCEEDED(hr)) break;
        if (!desc.Flags) return false;
        desc.Flags = 0;
    }
    HRESULT hr = IDXGISwapChain1_QueryInterface(sc, &IID_IDXGISwapChain3, (void **)&g->swapchain);
    COM_RELEASE(sc);
    if (FAILED(hr)) return false;
    g->swapchain_waitable = desc.Flags != 0;
    if (desc.Flags && SUCCEEDED(IDXGISwapChain3_SetMaximumFrameLatency(g->swapchain, 1))) {
        HANDLE handle = IDXGISwapChain3_GetFrameLatencyWaitableObject(g->swapchain);
        if (handle && handle != INVALID_HANDLE_VALUE) g->frame_waitable = handle;
    }
    g->frame_latency_ready = false;
    ++g->swapchain_gen;
    return true;
}

static UINT pixel_extent(UINT points, float scale) {
    float pixels = points * scale;
    return pixels >= MAX_IMAGE_DIM ? MAX_IMAGE_DIM : pixels > 1 ? (UINT)lroundf(pixels) : 1;
}

static bool configure_targets(UiGpu *g) {
    UINT w = pixel_extent(g->width_pt, g->scale), h = pixel_extent(g->height_pt, g->scale);
    bool resized = g->px_w != w || g->px_h != h;
    if (!resized && (g->headless ? g->target_rtv : g->swap_rtv)) return true;
    if (g->headless) {
        UINT old_w = g->px_w, old_h = g->px_h;
        g->px_w = w;
        g->px_h = h;
        if (!ensure_offscreen(g)) {
            g->px_w = old_w;
            g->px_h = old_h;
            return false;
        }
    } else {
        if (!g->swapchain) {
            if (!create_swapchain(g, w, h)) return false;
        } else if (resized) {
            COM_RELEASE(g->swap_rtv);
            ID3D11DeviceContext_Flush(g->shared->ctx); // drain deferred references before ResizeBuffers
            UINT flags = g->swapchain_waitable ? DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT : 0;
            HRESULT hr = IDXGISwapChain3_ResizeBuffers(g->swapchain, 2, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, flags);
            if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) g->device_lost = true;
            if (FAILED(hr)) return false;
        }
        // D3D11 rotates flip-model buffers behind the view of buffer zero.
        g->px_w = w;
        g->px_h = h;
        if (resized) {
            COM_RELEASE(g->target_rtv);
            COM_RELEASE(g->target_tex);
            g->target_w = g->target_h = 0;
        }
        ID3D11Texture2D *back = NULL;
        if (FAILED(IDXGISwapChain3_GetBuffer(g->swapchain, 0, &IID_ID3D11Texture2D, (void **)&back))) return false;
        bool ok = make_rtv(g, back, &g->swap_rtv);
        COM_RELEASE(back);
        if (!ok) return false;
    }
    if (resized) g->have_offscreen = g->latest_presented = false;
#ifdef UI11_CUSTOM_HOST
    ui11_host_invalidate(g);
#endif
    return true;
}

static bool stage_pixels(UiGpu *g, UINT w, UINT h) {
    if (g->readback_buf) {
        fit_extent(&w, &h, g->readback_w, g->readback_h);
        if (w == g->readback_w && h == g->readback_h) return true;
    }
    D3D11_TEXTURE2D_DESC desc = {
        .Width = w, .Height = h, .MipLevels = 1, .ArraySize = 1, .SampleDesc = {1, 0},
        .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ
    };
    ID3D11Texture2D *buf = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g->shared->device, &desc, NULL, &buf))) return false;
    COM_RELEASE(g->readback_buf);
    g->readback_buf = buf;
    g->readback_w = w;
    g->readback_h = h;
    g->readback_cap = (uint64_t)w * h * 4;
    return true;
}

static void copy_pixels(UiGpu *g, ID3D11Texture2D *source, UINT w, UINT h) {
    D3D11_BOX box = {0, 0, 0, w, h, 1};
    ID3D11DeviceContext_CopySubresourceRegion(g->shared->ctx, (ID3D11Resource *)g->readback_buf,
        0, 0, 0, 0, (ID3D11Resource *)source, 0, &box);
}

// Blocking Map synchronizes the copy. CPU reads and GDI run outside the context lock.
static bool map_pixels(UiGpu *g, D3D11_MAPPED_SUBRESOURCE *map) {
    HRESULT hr = ID3D11DeviceContext_Map(g->shared->ctx, (ID3D11Resource *)g->readback_buf,
                                         0, D3D11_MAP_READ, 0, map);
    return SUCCEEDED(hr);
}

static void unmap_pixels(UiGpu *g) {
    ID3D11DeviceContext_Unmap(g->shared->ctx, (ID3D11Resource *)g->readback_buf, 0);
}

static uint64_t read_texture(UiGpu *g, ID3D11Texture2D *tex, uint8_t *dst, uint64_t dst_cap) {
    size_t pitch = (size_t)g->px_w * 4, total = pitch * g->px_h;
    if (dst_cap < total || g->device_lost || !tex || !stage_pixels(g, g->px_w, g->px_h)) return 0;
#ifdef UI11_CUSTOM_HOST
    ui11_host_invalidate(g);
#endif
    copy_pixels(g, tex, g->px_w, g->px_h);
    D3D11_MAPPED_SUBRESOURCE map;
    if (!map_pixels(g, &map)) return 0;
    if (map.RowPitch == pitch) memcpy(dst, map.pData, total);
    else for (UINT y = 0; y < g->px_h; ++y)
        memcpy(dst + y * pitch, (const uint8_t *)map.pData + (size_t)y * map.RowPitch, pitch);
    unmap_pixels(g);
    return total;
}

// Window.read_pixels explicitly refers to the latest offscreen frame.
uint64_t ui_gpu_read_pixels(UiGpu *g, uint8_t *dst, uint64_t dst_cap) {
    if (!g || !g->px_w || !g->px_h) return 0;
    if (!dst || !dst_cap) return ((uint64_t)g->px_w << 32) | g->px_h;
    return g->have_offscreen ? read_texture(g, g->target_tex, dst, dst_cap) : 0;
}

// Window.screenshot may also request the last frame shown on a live surface.
// D3D11 rotates the two flip-sequential buffers on Present. Slot 0 is the
// new render target and slot 1 holds the just-submitted frame. Acquire it
// only for export, never keep a reference across a resize.
static uint64_t read_latest_frame(UiGpu *g, uint8_t *dst, uint64_t cap) {
    if (!g->latest_presented) return ui_gpu_read_pixels(g, dst, cap);
    ID3D11Texture2D *front = NULL;
    if (!g->swapchain || FAILED(IDXGISwapChain3_GetBuffer(g->swapchain, 1, &IID_ID3D11Texture2D,
                                                         (void **)&front))) return 0;
    uint64_t bytes = read_texture(g, front, dst, cap);
    COM_RELEASE(front);
    return bytes;
}
