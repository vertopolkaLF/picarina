#pragma once
#include <stdlib.h>

struct PpGpuWave {
    ID3D11ComputeShader *shader;
    ID3D11ShaderResourceView *palette, *srv;
    ID3D11Buffer *inputs, *dims;
    ID3D11UnorderedAccessView *uav;
    ID3D11Texture2D *target; // Borrowed from the cached UAV.
    uint8_t *scratch;
    UINT capacity, width, height, dims_gx, dims_total;
    PpWave next, previous;
};

static void pp_free_wave(struct PpGpuWave *s) {
    if (!s) return;
    COM_RELEASE(s->shader);
    COM_RELEASE(s->palette);
    COM_RELEASE(s->srv);
    COM_RELEASE(s->inputs);
    COM_RELEASE(s->dims);
    COM_RELEASE(s->uav);
    free(s->scratch);
    free(s);
}

static void pp_release_wave(UiGpu *g) {
    pp_free_wave(g->pp_wave);
    g->pp_wave = NULL;
    g->pp_pending_wave = 0;
}

static ID3D11ShaderResourceView *pp_wave_palette_srv(UiGpu *g) {
    return g->pp_wave ? g->pp_wave->palette : NULL;
}

static struct PpGpuWave *pp_create_wave(ID3D11Device *dev) {
    D3D11_FEATURE_DATA_FORMAT_SUPPORT2 caps = { .InFormat = DXGI_FORMAT_R8_UNORM };
    if (FAILED(ID3D11Device_CheckFeatureSupport(dev, D3D11_FEATURE_FORMAT_SUPPORT2, &caps, sizeof(caps))) ||
        !(caps.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE)) return NULL;
    struct PpGpuWave *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    D3D11_BUFFER_DESC cb = { .ByteWidth = 16, .BindFlags = D3D11_BIND_CONSTANT_BUFFER };
    D3D11_TEXTURE2D_DESC desc = {
        .Width = 256, .Height = 1, .MipLevels = 1, .ArraySize = 1,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, .SampleDesc = {1, 0},
        .Usage = D3D11_USAGE_IMMUTABLE, .BindFlags = D3D11_BIND_SHADER_RESOURCE
    };
    D3D11_SUBRESOURCE_DATA data = { .pSysMem = pp_wave_palette(), .SysMemPitch = 1024 };
    ID3D11Texture2D *palette = NULL;
    bool ok = SUCCEEDED(ID3D11Device_CreateComputeShader(dev, pp_wave_dxbc, sizeof(pp_wave_dxbc), NULL, &s->shader)) &&
        SUCCEEDED(ID3D11Device_CreateBuffer(dev, &cb, NULL, &s->dims)) &&
        SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &desc, &data, &palette)) &&
        SUCCEEDED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)palette, NULL, &s->palette));
    COM_RELEASE(palette);
    if (ok) return s;
    pp_free_wave(s);
    return NULL;
}

static bool pp_stage_wave(UiGpu *g, uint32_t slot, TexSlot *image, uint32_t w, uint32_t h, const PpWave *wave) {
    if (!slot || !g->shared || !g->shared->device || !g->shared->ctx || g->shared->is_warp ||
        g->device_lost || !pp_wave_valid(w, h, wave) ||
        (g->pp_pending_wave && g->pp_pending_wave != slot)) return false;
    ID3D11Device *dev = g->shared->device;
    struct PpGpuWave *s = g->pp_wave ? g->pp_wave : pp_create_wave(dev);
    if (!s) return false;
    bool reuse = image->pp_computed && image->w == w && image->h == h;
    TexSlot next = { .w = w, .h = h, .format = DXGI_FORMAT_R8_UNORM, .pp_computed = true };
    ID3D11Texture2D *tex = reuse ? image->tex : NULL;
    ID3D11UnorderedAccessView *uav = NULL;
    ID3D11Buffer *inputs = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    uint8_t *scratch = NULL;
    UINT bytes = (UINT)pp_wave_bytes(w, h);
    if (!tex) {
        D3D11_TEXTURE2D_DESC desc = {
            .Width = w, .Height = h, .MipLevels = 1, .ArraySize = 1,
            .Format = DXGI_FORMAT_R8_UNORM, .SampleDesc = {1, 0},
            .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS
        };
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &desc, NULL, &next.tex)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)next.tex, NULL, &next.srv))) goto fail;
        tex = next.tex;
    }
    if (tex != s->target && FAILED(ID3D11Device_CreateUnorderedAccessView(dev,
            (ID3D11Resource *)tex, NULL, &uav))) goto fail;
    if (bytes > s->capacity) {
        D3D11_BUFFER_DESC desc = {
            .ByteWidth = bytes, .BindFlags = D3D11_BIND_SHADER_RESOURCE,
            .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS
        };
        D3D11_SHADER_RESOURCE_VIEW_DESC view = {
            .Format = DXGI_FORMAT_R32_TYPELESS, .ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX,
            .BufferEx = { .NumElements = bytes / 4, .Flags = D3D11_BUFFEREX_SRV_FLAG_RAW }
        };
        scratch = malloc(bytes);
        if (!scratch || FAILED(ID3D11Device_CreateBuffer(dev, &desc, NULL, &inputs)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)inputs, &view, &srv))) goto fail;
    }
    // Commit only after all allocations succeed. Keep the caller's reference on reuse.
    if (inputs) {
        COM_RELEASE(s->srv);
        COM_RELEASE(s->inputs);
        free(s->scratch);
        s->scratch = scratch;
        s->inputs = inputs;
        s->srv = srv;
        s->capacity = bytes;
        s->width = 0;
    }
    if (uav) {
        COM_RELEASE(s->uav);
        s->uav = uav;
        s->target = tex;
        s->width = 0;
    }
    s->next = *wave;
    g->pp_wave = s;
    g->pp_pending_wave = slot;
    if (!reuse) {
        drop_texture(image);
        *image = next;
    }
    return true;
fail:
    COM_RELEASE(srv);
    COM_RELEASE(inputs);
    COM_RELEASE(uav);
    drop_texture(&next);
    free(scratch);
    if (!g->pp_wave) pp_free_wave(s);
    return false;
}

static void pp_record_wave(UiGpu *g) {
    if (!g->pp_pending_wave) return;
    const TexSlot *slot = &g->images[g->pp_pending_wave - 1];
    g->pp_pending_wave = 0;
    struct PpGpuWave *s = g->pp_wave;
    if (!s || !slot->pp_computed || slot->tex != s->target || g->device_lost) return;
    ID3D11DeviceContext *ctx = g->shared->ctx;
    UINT w = slot->w, h = slot->h;
    bool resized = s->width != w || s->height != h;
    // Only the frame header, tile table and active columns change with phase. Buffer box units are bytes.
    bool phase_only = !resized && pp_wave_same_layout(&s->next, &s->previous);
    const PpWave *prev = phase_only ? &s->previous : NULL;
    uint32_t total_groups = pp_wave_prepare(s->scratch, w, h, &s->next, prev, !phase_only);
    UINT end = phase_only ? (UINT)pp_wave_bytes(pp_wave_active_cols(w, &s->next), 0)
                          : (UINT)pp_wave_bytes(w, h);
    D3D11_BOX box = {0, 0, 0, end, 1, 1};
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)s->inputs, 0, &box, s->scratch, 0, 0);
    uint32_t gx = 0, gy = 0;
    pp_wave_dispatch_grid(total_groups, &gx, &gy);
    if (resized || s->dims_gx != gx || s->dims_total != total_groups) {
        const UINT dims[4] = {w, h, gx, total_groups};
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)s->dims, 0, NULL, dims, 0, 0);
        s->dims_gx = gx;
        s->dims_total = total_groups;
    }
    s->previous = s->next;
    s->width = w;
    s->height = h;
    if (!total_groups) return;

    ID3D11ShaderResourceView *empty[2] = {NULL, NULL};
    ID3D11UnorderedAccessView *none = NULL;
    ID3D11Buffer *no_cb = NULL;
    ID3D11DeviceContext_PSSetShaderResources(ctx, 6, 2, empty);
    ID3D11DeviceContext_CSSetShader(ctx, s->shader, NULL, 0);
    ID3D11DeviceContext_CSSetConstantBuffers(ctx, 0, 1, &s->dims);
    ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 1, &s->srv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &s->uav, NULL);
    ID3D11DeviceContext_Dispatch(ctx, gx, gy, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &none, NULL);
    ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 1, empty);
    ID3D11DeviceContext_CSSetConstantBuffers(ctx, 0, 1, &no_cb);
    ID3D11DeviceContext_CSSetShader(ctx, NULL, NULL, 0);
}
