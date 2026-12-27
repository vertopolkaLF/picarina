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

static bool ui11_host_draw_image(UiGpu *g, UiEncoder *enc, TexSlot *slot, UINT i, UINT j, UINT clips) {
    if (!slot->pp_computed) return false;
    ID3D11DeviceContext *ctx = enc->shared->ctx;
    ID3D11ShaderResourceView *wave[] = {slot->srv, pp_wave_palette_srv(g)};
    ID3D11DeviceContext_PSSetShaderResources(ctx, 6, 2, wave);
    bool direct = j == i + 1 && direct_backdrop(g, &g->imgs[i], slot);
    draw_batch(enc, direct ? UI11_BACKDROP : UI11_IMAGE, i, j - i, clips, 2);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 6, 1, &g->atlas.srv);
    return true;
}
