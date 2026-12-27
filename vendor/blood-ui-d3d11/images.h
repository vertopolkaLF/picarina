#pragma once

// A replacement is committed only after both texture and view are usable.
static bool make_texture(UiGpu *g, TexSlot *out, UINT w, UINT h, DXGI_FORMAT format,
                         const uint8_t *pixels, UINT pitch) {
    ID3D11Device *dev = g->shared->device;
    D3D11_TEXTURE2D_DESC desc = {
        .Width = w, .Height = h, .MipLevels = 1, .ArraySize = 1, .SampleDesc = {1, 0},
        .Format = format, .BindFlags = D3D11_BIND_SHADER_RESOURCE
    };
    D3D11_SUBRESOURCE_DATA data = { .pSysMem = pixels, .SysMemPitch = pitch };
    TexSlot slot = { .w = w, .h = h, .format = format };
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &desc, pixels ? &data : NULL, &slot.tex))) return false;
    if (FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)slot.tex, NULL, &slot.srv))) {
        drop_texture(&slot);
        return false;
    }
    drop_texture(out);
    *out = slot;
    return true;
}

static bool upload_pixels(UiGpu *g, TexSlot *slot, UINT w, UINT h, DXGI_FORMAT format,
                          const uint8_t *pixels, UINT pitch) {
    if (!slot->tex || slot->format != format || slot->w != w || slot->h != h)
        return make_texture(g, slot, w, h, format, pixels, pitch);
    ID3D11DeviceContext_UpdateSubresource(g->shared->ctx, (ID3D11Resource *)slot->tex, 0, NULL, pixels, pitch, 0);
    return true;
}

// A custom host can also keep private scratch textures in unnamed slots.
// Those slots are freed with their device. Public handles stay reserved
// until the caller releases or replaces them, even after a device reset.
static uint32_t claim_image(UiGpu *g, uint32_t id) {
    if (id && id <= MAX_IMAGES) g->image_owned[id - 1] = true;
    return id;
}

static uint32_t resolve_image_id(UiGpu *g, uint32_t id) {
    if (!check_device_ok(g)) return 0;
    if (!id) {
        for (uint32_t i = 0; i < MAX_IMAGES; ++i) {
            if (!g->image_owned[i] && !g->images[i].tex) { id = i + 1; break; }
        }
        if (!id) return 0;
    }
    return id;
}

#ifdef UI11_CUSTOM_HOST
#include "ui11_host_images.inc"
#else
uint32_t ui_gpu_upload_image(UiGpu *g, uint32_t id, const uint8_t *pixels, uint64_t length,
                             uint32_t w, uint32_t h) {
    if (!g || id > MAX_IMAGES || !w || !h || w > MAX_IMAGE_DIM || h > MAX_IMAGE_DIM ||
        !pixels || length < (uint64_t)w * h * 4) return 0;
    id = resolve_image_id(g, id);
    if (!id) return 0;
    return upload_pixels(g, &g->images[id - 1], w, h, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                         pixels, w * 4) ? claim_image(g, id) : 0;
}
#endif

void ui_gpu_release_image(UiGpu *g, uint32_t id) {
    if (!g || !id || id > MAX_IMAGES) return;
#ifdef UI11_CUSTOM_HOST
    ui11_host_release_image(g, id);
#endif
    g->image_owned[id - 1] = false;
    drop_texture(&g->images[id - 1]);
}

bool ui_gpu_upload_external_pixels(UiGpu *g, uint32_t id, const uint8_t *pixels, uint64_t length,
                                   uint32_t w, uint32_t h, uint32_t pitch, uint32_t order) {
    if (!g || !id || id > UI_MAX_EXTERNAL || !pixels || !w || !h ||
        w > MAX_IMAGE_DIM || h > MAX_IMAGE_DIM) return false;
    if (pitch < w * 4) pitch = w * 4;
    if ((uint64_t)pitch * h > length || !check_device_ok(g)) return false;
    DXGI_FORMAT format = order == PixelOrder_Bgra8 ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    return upload_pixels(g, &g->externals[id - 1], w, h, format, pixels, pitch);
}

bool ui_gpu_clear_external_texture(UiGpu *g, uint32_t id) {
    if (!g || !id || id > UI_MAX_EXTERNAL) return false;
    drop_texture(&g->externals[id - 1]);
    return true;
}
