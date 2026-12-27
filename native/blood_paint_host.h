#pragma once
#include "blood_paint.h"

// Called only on the UI thread that owns the Blood renderer. No pointer to
// native memory is passed into Blood; requests cannot escape this call.
typedef uint64_t (*PaintCallback)(uint64_t, uint64_t, uint64_t);
static _Thread_local PaintCallback bp_callback;
static _Thread_local uint64_t bp_id;
static _Thread_local BloodPaint *bp_frame;
static _Thread_local HDC bp_target;

void pp_win_paint_install(PaintCallback callback, uint64_t id) {
    bp_callback = callback;
    bp_id = id;
}

#if !defined(PP_SESSION_TEST) && !defined(PP_SHOT_TEST)
bool bp_submit(BloodPaint *ui, HDC dc) {
    int w = ui->bounds.right - ui->bounds.left, h = ui->bounds.bottom - ui->bounds.top;
    if (!bp_callback || !bp_id || bp_frame || w < 1 || h < 1 || w > 16384 || h > 16384) return false;
    bp_frame = ui;
    bp_target = dc;
    bool ok = bp_callback(bp_id, w, h) != 0;
    bp_target = NULL;
    bp_frame = NULL;
    return ok;
}
#endif

void pp_win_paint_prepare(uint64_t host) {
#ifdef PP_CHROME_ATLAS
    extern void pp_ui_prepare_paint(uint64_t, BloodPaint *);
    if (bp_frame) pp_ui_prepare_paint(host, bp_frame);
#else
    (void)host;
#endif
}

int32_t pp_win_paint_direct(uint64_t host) {
#ifdef PP_CHROME_ATLAS
    extern int32_t pp_ui_finish_paint(uint64_t, HDC, const RECT *);
    if (bp_frame && bp_target) return pp_ui_finish_paint(host, bp_target, &bp_frame->bounds);
#else
    (void)host;
#endif
    return 0;
}

int32_t pp_win_paint_next(uint64_t index, int32_t *meta, size_t count, uint8_t *buf, size_t cap) {
    if (!bp_frame || index >= bp_frame->count || count < 9) return 0;
    const BloodItem *item = &bp_frame->items[index];
    memcpy(meta, item, sizeof(int32_t)*9);
    if (item->texture) {
        // Kind 4 borrows a texture owned by the surface.
        meta[0] = 4;
        meta[5] = (int32_t)item->texture;
        meta[8] = 0;
        return 1;
    }
    if (item->mask) {
        // Plain Blood builds, unusual sizes or a full sheet.
        meta[8] = item->a * item->a * 4;
        if ((size_t)meta[8] > cap) return -meta[8];
        bp_mask_rgba(buf, item->a * 4, item->mask, item->a, item->color);
        return 1;
    }
    if ((size_t)item->length > cap) return -item->length;
    if (item->length) memcpy(buf, item->data, item->length);
    return 1;
}

int32_t pp_win_paint_finish(const uint8_t *bgra, size_t n) {
    if (!bp_frame || !bp_target || !bgra) return 0;
    RECT r = bp_frame->bounds;
    int w = r.right - r.left, h = r.bottom - r.top;
    if (n != (size_t)w*h*4) return 0;
    BITMAPINFO info = {0};
    info.bmiHeader = (BITMAPINFOHEADER){ .biSize = sizeof(BITMAPINFOHEADER),
        .biWidth = w, .biHeight = -h, .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB };
    return SetDIBitsToDevice(bp_target, r.left, r.top, w, h, 0, 0, 0, h, bgra, &info, DIB_RGB_COLORS) != 0;
}
