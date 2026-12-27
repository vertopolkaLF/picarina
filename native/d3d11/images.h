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

// Cancel a queued dispatch before reusing its slot. A computed backdrop may
// share the palette with another slot, but its UAV must not pin a freed image.
static void forget_wave(UiGpu *g, uint32_t id) {
    if (g->pp_pending_wave == id) g->pp_pending_wave = 0;
    if (!g->pp_wave) return;
    if (g->pp_wave->target == g->images[id - 1].tex) {
        COM_RELEASE(g->pp_wave->uav);
        g->pp_wave->target = NULL;
    }
    for (uint32_t i = 0; i < MAX_IMAGES; ++i)
        if (i + 1 != id && g->images[i].pp_computed) return;
    pp_release_wave(g);
}

uint32_t pp_gpu_image(UiGpu *g, uint32_t id, const uint8_t *pixels, uint64_t length,
                      uint32_t w, uint32_t h, const PpWave *wave) {
    if (!g || id > MAX_IMAGES || !w || !h || w > MAX_IMAGE_DIM || h > MAX_IMAGE_DIM) return 0;
    size_t bytes = (size_t)w * h * 4;
    if (wave ? !pp_wave_valid(w, h, wave) : (!pixels || length < bytes)) return 0;
    if (!check_device_ok(g)) return 0;
    if (!id) {
        for (uint32_t i = 0; i < MAX_IMAGES; ++i) {
            if (!g->images[i].tex) { id = i + 1; break; }
        }
        if (!id) return 0;
    }
    TexSlot *slot = &g->images[id - 1];
    if (wave && pp_stage_wave(g, id, slot, w, h, wave)) return id;
    uint8_t *scratch = NULL;
    if (wave) {
        scratch = malloc(bytes);
        if (!scratch || !pp_draw_wave(scratch, w * 4, w, h, wave)) { free(scratch); return 0; }
        pixels = scratch;
    }
    bool ok;
    if (slot->pp_computed) {
        TexSlot next = {0};
        ok = make_texture(g, &next, w, h, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, pixels, w * 4);
        if (ok) {
            forget_wave(g, id);
            drop_texture(slot);
            *slot = next;
        }
    } else {
        ok = upload_pixels(g, slot, w, h, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, pixels, w * 4);
    }
    free(scratch);
    return ok ? id : 0;
}

uint32_t ui_gpu_upload_image(UiGpu *g, uint32_t id, const uint8_t *pixels, uint64_t length,
                             uint32_t w, uint32_t h) {
    return pp_gpu_image(g, id, pixels, length, w, h, NULL);
}

void ui_gpu_release_image(UiGpu *g, uint32_t id) {
    if (!g || !id || id > MAX_IMAGES) return;
    if (g->images[id - 1].pp_computed) forget_wave(g, id);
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
