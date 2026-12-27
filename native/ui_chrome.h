// Included after the Blood GPU upload declarations. A sheet belongs to one
// UiGpu, so it cannot survive device recovery or be shared across windows.
#include "blood_paint.h"

// Keep the UI thread's device and queue alive through the first paint.
void *pp_gpu_begin_viewer(void) { return shared_acquire(false); }
void pp_gpu_end_viewer_start(void *device) { shared_release(device, false); }

enum { PP_ICON_PAGE = 256, PP_ICON_GRID = PP_ICON_PAGE / PP_ICON_CELL };

typedef struct {
    int side, rgb;
    uint8_t alpha[PP_ICON_SIDE * PP_ICON_SIDE];
} PpMask;

struct PpIconSheet {
    uint32_t slot, used;
    PpMask masks[PP_ICON_GRID * PP_ICON_GRID];
};

static uint32_t pp_upload_masks(UiGpu *g, struct PpIconSheet *sheet) {
    const int pitch = PP_ICON_PAGE * 4;
    const size_t bytes = PP_ICON_PAGE * pitch;
    uint8_t *rgba = calloc(1, bytes);
    if (!rgba) return 0;
    for (unsigned i = 0; i < sheet->used; ++i) {
        const PpMask *m = &sheet->masks[i];
        int x = i % PP_ICON_GRID * PP_ICON_CELL + 1;
        int y = i / PP_ICON_GRID * PP_ICON_CELL + 1;
        uint8_t *start = rgba + pitch * y + x * 4;
        bp_mask_rgba(start, pitch, m->alpha, m->side, m->rgb);
        // Match standalone bilinear clamp sampling at every edge.
        for (int row = 0; row < m->side; ++row) {
            uint8_t *p = start + row * pitch;
            memcpy(p - 4, p, 4);
            memcpy(p + m->side * 4, p + (m->side - 1) * 4, 4);
        }
        memcpy(start - pitch - 4, start - 4, (m->side + 2) * 4);
        memcpy(start + m->side * pitch - 4, start + (m->side - 1) * pitch - 4, (m->side + 2) * 4);
    }
    uint32_t slot = pp_gpu_image(g, sheet->slot, rgba, bytes, PP_ICON_PAGE, PP_ICON_PAGE, NULL);
    free(rgba);
    return slot;
}

void pp_gpu_prepare_paint(UiGpu *g, BloodPaint *ui) {
    // Recovery invalidates both the sheet and its slot. Do it before handing
    // out any draw IDs, including the all-cache-hits case.
    if (!g || !g->headless || !ui || !check_device_ok(g)) return;
    // A one-off help sheet can be many MiB at high DPI. Its synchronous
    // readback is complete by the time the selector draws coordinates.
    // Leave frequently alternating viewer strips and toolbars alone.
    if (ui->trim_readback && g->readback_cap > 1024u * 1024u) {
        COM_RELEASE(g->readback_buf);
        g->readback_cap = 0;
    }
    g->pp_native = true;
    g->pp_blit_fence = 0;
    g->pp_blit_w = (uint32_t)(ui->bounds.right - ui->bounds.left);
    g->pp_blit_h = (uint32_t)(ui->bounds.bottom - ui->bounds.top);
    struct PpIconSheet *sheet = g->pp_icons;
    unsigned previous = sheet ? sheet->used : 0;
    bool have_strip = false;
    for (size_t j = 0; j < ui->count; ++j) {
        BloodItem *item = &ui->items[j];
        // The gallery emits a single composited strip. Upload it from the
        // native display list, without a second retained Blood byte vector.
        // Never replace the same slot twice in one draw list.
        if (!have_strip && item->kind == 2 && item->data && item->length <= 2 * 1024 * 1024) {
            uint32_t slot = pp_gpu_image(g, g->pp_strip_slot, item->data, item->length,
                                         item->a, item->b, NULL);
            if (slot) {
                have_strip = true;
                item->texture = g->pp_strip_slot = slot;
            }
        }
        int side = item->a;
        if (!item->mask || (side != 40 && side != PP_ICON_SIDE)) continue;
        if (!sheet) {
            sheet = g->pp_icons = calloc(1, sizeof(*sheet));
            if (!sheet) return;
        }
        // The source mask can be reused with another color, or updated in
        // place by capture. Compare its actual bytes, never its address.
        unsigned i = 0;
        for (; i < sheet->used; ++i) {
            const PpMask *m = &sheet->masks[i];
            if (m->side == side && m->rgb == item->color &&
                !memcmp(m->alpha, item->mask, side * side)) break;
        }
        if (i == ARRAYSIZE(sheet->masks)) continue;
        if (i == sheet->used) {
            PpMask *m = &sheet->masks[sheet->used++];
            m->side = side;
            m->rgb = item->color;
            memcpy(m->alpha, item->mask, side * side);
        }
        item->texture = (side == 40 ? 0x60000000u : 0x40000000u) | (i << 16);
    }
    if (!sheet) return;
    uint32_t slot = sheet->slot;
    if (sheet->used != previous) {
        slot = pp_upload_masks(g, sheet);
        if (slot) sheet->slot = slot;
        else sheet->used = previous;
    }
    for (size_t j = 0; j < ui->count; ++j) {
        BloodItem *item = &ui->items[j];
        if (item->mask && item->texture) item->texture = slot ? item->texture | slot : 0;
    }
}
