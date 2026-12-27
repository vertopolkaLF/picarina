#pragma once

typedef struct {
    UiWinShared *shared;
    UiProgram current;
    bool failed;
} UiEncoder;

// Structured buffers cannot combine D3D11 CPU access with the STRUCTURED
// misc flag. Grow each stream on demand and upload only its live prefix.
static bool upload_stream(UiGpu *g, UINT index, const void *data, UINT count, UINT stride) {
    if (!count) return true;
    UiStream *stream = &g->streams[index];
    if (stream->capacity < count) {
        UINT capacity = 16;
        while (capacity < count) capacity *= 2;
        D3D11_BUFFER_DESC desc = { .ByteWidth = capacity * stride, .StructureByteStride = stride,
            .BindFlags = D3D11_BIND_SHADER_RESOURCE, .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED };
        D3D11_SHADER_RESOURCE_VIEW_DESC view = { .ViewDimension = D3D11_SRV_DIMENSION_BUFFER,
            .Format = DXGI_FORMAT_UNKNOWN, .Buffer.NumElements = capacity };
        UiStream next = { .capacity = capacity };
        ID3D11Device *dev = g->shared->device;
        if (FAILED(ID3D11Device_CreateBuffer(dev, &desc, NULL, &next.buffer))) return false;
        if (FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)next.buffer, &view, &next.srv))) {
            COM_RELEASE(next.buffer);
            return false;
        }
        COM_RELEASE(stream->srv);
        COM_RELEASE(stream->buffer);
        *stream = next;
    }
    D3D11_BOX box = {0, 0, 0, count * stride, 1, 1};
    ID3D11DeviceContext_UpdateSubresource(g->shared->ctx, (ID3D11Resource *)stream->buffer, 0, &box, data, 0, 0);
    return true;
}

static bool update_atlas(UiGpu *g, uint32_t glyphs) {
    if (!glyphs) return true;
    UINT rows = pp_text_rows(g->text), height = PP_ATLAS_MIN_ROWS;
    while (height < rows) height *= 2;
    if (height != g->atlas.h) {
        if (!make_texture(g, &g->atlas, UI_ATLAS_DIM, height, DXGI_FORMAT_R8_UNORM, NULL, 0)) return false;
        ui_text_mark_all_dirty(g->text);
    }
    pp_scale_glyph_uvs(g, glyphs, height);
    uint32_t y0, y1;
    if (ui_text_take_dirty(g->text, &y0, &y1) && y1 > y0) {
        D3D11_BOX region = {0, y0, 0, UI_ATLAS_DIM, y1, 1};
        ID3D11DeviceContext_UpdateSubresource(g->shared->ctx, (ID3D11Resource *)g->atlas.tex, 0, &region,
            ui_text_atlas(g->text) + (size_t)y0 * UI_ATLAS_DIM, UI_ATLAS_DIM, 0);
    }
    return true;
}

static bool write_constants(UiWinShared *s, UINT index, const void *src) {
    ID3D11Resource *resource = (ID3D11Resource *)s->cb[index];
    D3D11_MAPPED_SUBRESOURCE mapping;
    if (FAILED(ID3D11DeviceContext_Map(s->ctx, resource, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapping))) return false;
    memcpy(mapping.pData, src, 16);
    ID3D11DeviceContext_Unmap(s->ctx, resource, 0);
    return true;
}

static void draw_batch(UiEncoder *enc, UiProgram program, UINT start, UINT n, UINT clips, UINT flags) {
    if (!n || enc->failed) return;
    UiWinShared *s = enc->shared;
    if (enc->current != program) {
        const UiShaders *code = &s->shaders[program];
        ID3D11DeviceContext_VSSetShader(s->ctx, code->vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(s->ctx, code->ps, NULL, 0);
        ID3D11BlendState *blend = program == UI11_BACKDROP ? NULL : s->blend[program == UI11_VIBRANCY];
        ID3D11DeviceContext_OMSetBlendState(s->ctx, blend, NULL, UINT_MAX);
        enc->current = program;
    }
    const UINT draw[4] = {start, clips, flags, 0};
    if (!write_constants(s, 1, draw)) { enc->failed = true; return; }
    ID3D11DeviceContext_DrawInstanced(s->ctx, 6, n, 0, 0);
}

static void draw_simple(UiEncoder *enc, UiProgram program, UINT start, UINT n, UINT clips) {
    draw_batch(enc, program, start, n, clips, 0);
}

// Large border-only quads shade a transparent center that is thrown away.
// A conservative inset leaves the complete rounded corners and the AA fringe
// to the original shader. The original geometry keeps sample positions intact.
static unsigned outline_inset(const QuadInst *q) {
    if (q->kind || q->rect[2] < 160 || q->rect[3] < 96 || q->rect[2] * q->rect[3] < 64000)
        return 0;
    const blood_f16x4 zero = {0};
    if (memcmp(&q->fill, &zero, sizeof(zero)) || memcmp(&q->shadow, &zero, sizeof(zero))) return 0;
    uint16_t radius[4], edge;
    memcpy(radius, &q->radii, sizeof(radius));
    memcpy(&edge, &q->border, sizeof(edge));
    if (!edge) return 0;
    // Positive binary16 encodings are monotonic. Round the larger of the
    // radius and stroke width up, then allow two more points for AA.
    for (unsigned i = 0; i < 4; ++i) if (radius[i] > edge) edge = radius[i];
    if (edge <= ui_f32_to_f16_bits(16)) return 18;
    if (edge <= ui_f32_to_f16_bits(32)) return 34;
    return 0;
}

static void draw_outline(UiGpu *g, UiEncoder *enc, UINT i, UINT clips, float pad) {
    const QuadInst *q = &g->quads[i];
    float sx = (float)g->px_w / g->width_pt, sy = (float)g->px_h / g->height_pt;
    float left = (q->rect[0] + pad) * sx, right = (q->rect[0] + q->rect[2] - pad) * sx;
    float top = (q->rect[1] + pad) * sy, bottom = (q->rect[1] + q->rect[3] - pad) * sy;
    LONG w = (LONG)g->px_w, h = (LONG)g->px_h;
    if (!(left < w && right > 0 && top < h && bottom > 0)) {
        draw_simple(enc, UI11_QUAD, i, 1, clips);
        return;
    }
    LONG x0 = (LONG)ceilf(fmaxf(0, left)), x1 = (LONG)fminf(w, right);
    LONG y0 = (LONG)ceilf(fmaxf(0, top)), y1 = (LONG)fminf(h, bottom);
    if (x1 <= x0 || y1 <= y0) {
        draw_simple(enc, UI11_QUAD, i, 1, clips);
        return;
    }
    D3D11_RECT bands[] = {{0, 0, w, y0}, {0, y1, w, h}, {0, y0, x0, y1}, {x1, y0, w, y1}};
    ID3D11DeviceContext *ctx = enc->shared->ctx;
    bool bound = false;
    for (unsigned k = 0; k < ARRAYSIZE(bands); ++k) {
        if (bands[k].left >= bands[k].right || bands[k].top >= bands[k].bottom) continue;
        ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &bands[k]);
        if (bound) ID3D11DeviceContext_DrawInstanced(ctx, 6, 1, 0, 0);
        else draw_simple(enc, UI11_QUAD, i, 1, clips);
        if (enc->failed) break;
        bound = true;
    }
    D3D11_RECT all = {0, 0, w, h};
    ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &all);
}

static void draw_quads(UiGpu *g, UiEncoder *enc, UINT start, UINT n, UINT clips) {
    for (UINT i = start, end = start + n; i < end;) {
        unsigned pad = outline_inset(&g->quads[i]);
        if (pad) {
            draw_outline(g, enc, i++, clips, (float)pad);
            continue;
        }
        bool vibrancy = g->quads[i].kind == 1;
        UINT j = i + 1;
        while (j < end && (g->quads[j].kind == 1) == vibrancy && !outline_inset(&g->quads[j])) ++j;
        draw_simple(enc, vibrancy ? UI11_VIBRANCY : UI11_QUAD, i, j - i, clips);
        i = j;
    }
}

// The backdrop palette is fully opaque. Only use direct pixel loads when
// the entire texture maps to the viewport with no clip, scaling or tint.
static bool direct_backdrop(const UiGpu *g, const ImageInst *m, const TexSlot *slot) {
    const blood_f16x4 white = ui_f16x4(1, 1, 1, 1);
    return g->px_w == slot->w && g->px_h == slot->h && !(m->flags & 32u) &&
        !m->rect[0] && !m->rect[1] && m->rect[2] == g->width_pt && m->rect[3] == g->height_pt &&
        !m->clip[0] && !m->clip[1] && !m->clip[2] && !m->clip[3] &&
        !m->uv[0] && !m->uv[1] && m->uv[2] == 1 && m->uv[3] == 1 &&
        !memcmp(&m->tint, &white, sizeof(white));
}

static void draw_images(UiGpu *g, UiEncoder *enc, UINT start, UINT n, UINT clips) {
    ID3D11DeviceContext *ctx = enc->shared->ctx;
    for (UINT i = start, end = start + n; i < end;) {
        UINT id = pp_texture_slot(g->imgs[i].image);
        UINT j = i + 1;
        while (j < end && pp_texture_slot(g->imgs[j].image) == id) ++j;
        TexSlot *slot = NULL;
        if (id & UI_IMAGE_EXTERNAL) {
            UINT ext = id & ~UI_IMAGE_EXTERNAL;
            if (ext && ext <= UI_MAX_EXTERNAL) slot = &g->externals[ext - 1];
        } else if (id && id <= MAX_IMAGES) {
            slot = &g->images[id - 1];
        }
        if (slot && slot->srv) {
            if (slot->pp_computed) {
                ID3D11ShaderResourceView *wave[] = {slot->srv, pp_wave_palette_srv(g)};
                ID3D11DeviceContext_PSSetShaderResources(ctx, 6, 2, wave);
                bool direct = j == i + 1 && direct_backdrop(g, &g->imgs[i], slot);
                draw_batch(enc, direct ? UI11_BACKDROP : UI11_IMAGE, i, j - i, clips, 2);
                ID3D11DeviceContext_PSSetShaderResources(ctx, 6, 1, &g->atlas.srv);
            } else {
                ID3D11DeviceContext_PSSetShaderResources(ctx, 7, 1, &slot->srv);
                draw_simple(enc, UI11_IMAGE, i, j - i, clips);
            }
        }
        i = j;
    }
}

#include "ui_layers.inc"

static void begin_pass(UiGpu *g, bool offscreen) {
    ID3D11DeviceContext *ctx = g->shared->ctx;
    ID3D11RenderTargetView *rtv = offscreen ? g->target_rtv : g->swap_rtv;
    float clear[4] = {0};
    if (offscreen || g->surf.kind != UI_WIN_SURFACE_DCOMP) {
        clear[0] = clear[1] = ui_win_srgb_to_lin(22);
        clear[2] = ui_win_srgb_to_lin(24);
        clear[3] = 1;
    }
    D3D11_VIEWPORT viewport = {0, 0, (float)g->px_w, (float)g->px_h, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, clear);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &viewport);
    D3D11_RECT all = {0, 0, (LONG)g->px_w, (LONG)g->px_h};
    ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &all);
    ID3D11ShaderResourceView *resources[7];
    for (unsigned i = 0; i < 6; ++i) resources[i] = g->streams[i].srv;
    resources[6] = g->atlas.srv;
    ID3D11DeviceContext_VSSetShaderResources(ctx, 0, 6, resources);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 7, resources);
}

static void end_pass(ID3D11DeviceContext *ctx) {
    ID3D11ShaderResourceView *empty[8] = {0};
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    ID3D11DeviceContext_VSSetShaderResources(ctx, 0, 6, empty);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 8, empty);
}

uint64_t ui_gpu_render(
    UiGpu *g, const QuadInst *quads, uint32_t quad_count, const TriInst *tris, uint32_t tri_count,
    const TextRun *runs, uint32_t run_count, const uint8_t *text_bytes, uint64_t text_len,
    const StrokeInst *strokes, uint32_t stroke_count, const ImageInst *images, uint32_t image_count,
    const ClipRect *clips, uint32_t clip_count, float sidebar_w_pt, uint64_t flags
) {
    if (!g) return 0;
    uint32_t ic_prefix = g->icon_run_prefix < run_count ? g->icon_run_prefix : run_count;
    g->icon_run_prefix = 0;
    // Each prepare is consumed by exactly one frame, even if its GDI blit
    // fails or the caller switches back to ordinary offscreen readback.
    const UINT blit_w = g->pp_blit_w, blit_h = g->pp_blit_h;
    g->pp_blit_w = g->pp_blit_h = 0;
    g->pp_blit_fence = 0;
    if (!check_device_ok(g) || !configure_targets(g)) return 0;
    bool offscreen = g->headless || (flags & UI_PRESENT_OFFSCREEN);
    if (offscreen && !ensure_offscreen(g)) return 0;
    if (!offscreen) wait_frame_latency(g, 100);
    if (!pp_reserve_instances(g, quad_count, tri_count, image_count, clip_count, run_count)) return 0;
    ui_text_begin_frame(g->text);

    // Pinned Blood lowering: partition base/overlay, shape glyphs and derive band masks.
#include "ui_scene.inc"

    const StrokeInst *s_src = strokes_sorted ? strokes : g->strokes;
    const FrameUniforms frame = {
        .viewport_pt = {(float)g->width_pt, (float)g->height_pt}, .scale = g->scale, .frame_ix = g->frame_ix++
    };
    uint64_t start = now_us();
    UiWinShared *s = g->shared;
    ID3D11Multithread_Enter(s->guard);
    if (!update_atlas(g, gn) ||
        !upload_stream(g, 0, g->quads, qn, sizeof(QuadInst)) ||
        !upload_stream(g, 1, g->tris, tn, sizeof(TriInst)) ||
        !upload_stream(g, 2, g->glyphs, gn, sizeof(GlyphInst)) ||
        !upload_stream(g, 3, g->clips, cn, sizeof(ClipRect)) ||
        !upload_stream(g, 4, s_src, sn, sizeof(StrokeInst)) ||
        !upload_stream(g, 5, g->imgs, in_n, sizeof(ImageInst)) ||
        !write_constants(s, 0, &frame)) {
        ID3D11Multithread_Leave(s->guard);
        return 0;
    }

    pp_record_wave(g);
    begin_pass(g, offscreen);
    UiEncoder enc = { .shared = s, .current = UI11_PROGRAMS };
    draw_layer(g, &enc, base_max_band, base_mask,
        0, base_q, 0, base_t, 0, base_i, s_src, 0, base_s,
        base_g + ov_g, base_ig, base_ig_bands, base_ig_band_n,
        0, base_g, base_g_bands, base_g_band_n, cn);
    draw_layer(g, &enc, ov_max_band, ov_mask,
        base_q, ov_q, base_t, ov_t, base_i, ov_i, s_src, base_s, ov_s,
        base_g + ov_g + base_ig, ov_ig, ov_ig_bands, ov_ig_band_n,
        base_g, ov_g, ov_g_bands, ov_g_band_n, cn);
    end_pass(s->ctx);

    bool blit = !enc.failed && pp_record_blit(g, blit_w, blit_h);
    // Queue completion before Present flushes the batch. An offscreen
    // submission on a live window has no Present or synchronous readback.
    bool submitted = !enc.failed && signal_frame(g);
    if (submitted && offscreen && !g->headless) ID3D11DeviceContext_Flush(s->ctx);
    ID3D11Multithread_Leave(s->guard);

    // Present may synchronously dispatch window messages. Never hold the
    // batch lock while the window manager or a different owner can re-enter.
    HRESULT hr = S_OK;
    if (!offscreen && submitted) {
        hr = IDXGISwapChain3_Present(g->swapchain, 1, 0);
        if (SUCCEEDED(hr)) g->frame_latency_ready = false;
        else ID3D11DeviceContext_Flush(s->ctx);
    }
    uint64_t end = now_us();

    // Only a removed device invalidates the shared generation. A failed
    // mapping, transient presentation failure or timeout drops this frame.
    if (!submitted || FAILED(hr) || (g->headless && !blit && !wait_headless(g))) {
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ||
            ID3D11Device_GetDeviceRemovedReason(s->device) != S_OK) {
            g->device_lost = true;
            g->frame_latency_ready = false;
            note_recover_failed(g);
        }
        return 0;
    }
    if (blit) g->pp_blit_fence = g->fence_next;
    if (g->recover_backoff_us && ++g->healthy_presents >= RECOVER_HEALTHY_PRESENTS) {
        g->recover_backoff_us = g->next_recover_us = 0;
        g->healthy_presents = 0;
    }
    return end > start ? end - start : 0;
}
