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
    id = resolve_image_id(g, id);
    if (!id) return 0;
    TexSlot *slot = &g->images[id - 1];
    if (wave && pp_stage_wave(g, id, slot, w, h, wave)) return claim_image(g, id);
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
    if (!ok) return 0;
    return wave ? claim_image(g, id) : id;
}

uint32_t ui_gpu_upload_image(UiGpu *g, uint32_t id, const uint8_t *pixels, uint64_t length,
                             uint32_t w, uint32_t h) {
    return claim_image(g, pp_gpu_image(g, id, pixels, length, w, h, NULL));
}

static void ui11_host_release_image(UiGpu *g, uint32_t id) {
    if (g->images[id - 1].pp_computed) forget_wave(g, id);
}

#include "ui_chrome.h"
