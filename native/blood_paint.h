#pragma once
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Display list for custom Win32 surfaces. Control hit rectangles and source
// pixels remain in the host; layout, text and drawing use a Blood UI scene.
typedef struct {
    int32_t kind, x, y, w, h, color, a, b, length;
    uint8_t *data;
    const uint8_t *mask;
    uint32_t texture;
} BloodItem;

typedef struct BloodPaint {
    RECT bounds;
    BloodItem *items;
    size_t count, capacity;
    bool failed;
    bool trim_readback;
} BloodPaint;

static inline BloodItem *bp_add(BloodPaint *ui, int kind, RECT box, COLORREF color, int a, int b, int length) {
    if (ui->failed || IsRectEmpty(&box)) return NULL;
    if (ui->count == ui->capacity) {
        size_t capacity = ui->capacity ? ui->capacity * 2 : 32;
        BloodItem *buf = realloc(ui->items, capacity * sizeof(BloodItem));
        if (!buf) { ui->failed = true; return NULL; }
        ui->items = buf;
        ui->capacity = capacity;
    }
    BloodItem *item = &ui->items[ui->count++];
    *item = (BloodItem){kind, box.left - ui->bounds.left, box.top - ui->bounds.top,
        box.right-box.left, box.bottom-box.top, (GetRValue(color)<<16)|(GetGValue(color)<<8)|GetBValue(color),
        a, b, length, NULL, NULL, 0};
    if (length && !(item->data = malloc(length))) { ui->failed = true; return NULL; }
    return item;
}

static inline void bp_rect(BloodPaint *ui, RECT box, COLORREF fill, int radius_px) {
    bp_add(ui, 0, box, fill, radius_px, 0, 0);
}
// Kinds 5 and 6 use the settings surfaces directly in draw_chrome.
typedef enum { BP_NEUTRAL, BP_PRIMARY, BP_DANGER } BloodButtonTone;
// Two independent normalized bytes, hover then press. The Blood face
// interpolates these just like the settings scene, including on quick clicks.
typedef uint16_t BloodButtonState;
enum { BP_IDLE = 0, BP_HOT = 255, BP_PRESSED = 65535 };
static inline void bp_button(BloodPaint *ui, RECT box, BloodButtonTone tone, BloodButtonState state) {
    if (box.right - box.left > 2 && box.bottom - box.top > 2)
        bp_add(ui, 5, box, 0, tone, state, 0);
}
static inline void bp_card(BloodPaint *ui, RECT box, int radius_px) {
    bp_add(ui, 6, box, 0, radius_px, 0, 0);
}
static inline void bp_begin(BloodPaint *ui, RECT bounds, COLORREF background) {
    *ui = (BloodPaint){.bounds=bounds};
    bp_rect(ui, bounds, background, 0);
}
// The bottom two bits are the Win32 horizontal alignment. Keep the face
// and cap-height trim independent so captions and keycaps can share a row.
enum { BP_SEMIBOLD = 4, BP_REGULAR = 8, BP_CAP = 16 };
static inline void bp_label(BloodPaint *ui, RECT box, const wchar_t *text, COLORREF color, int font_size_px, int flags) {
    if (!text || !*text) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    if (n <= 1) return;
    BloodItem *item = bp_add(ui, 1, box, color, font_size_px, flags, n);
    if (!item) return;
    if (!WideCharToMultiByte(CP_UTF8,0,text,-1,(char *)item->data,n,NULL,NULL)) ui->failed = true;
    item->length--;
}
static inline void bp_text(BloodPaint *ui, RECT box, const wchar_t *text, COLORREF color, int font_size_px, bool bold, int align) {
    bp_label(ui, box, text, color, font_size_px, (align & 3) | (bold ? BP_SEMIBOLD : 0));
}
static inline void bp_icon(BloodPaint *ui, RECT box, const unsigned char *mask, int side, COLORREF color) {
    if (!mask || side < 1 || side > 1024) return;
    // The viewer masks and capture style live through synchronous bp_finish.
    BloodItem *item = bp_add(ui, 2, box, color, side, side, 0);
    if (item) item->mask = mask;
}

static inline void bp_mask_rgba(uint8_t *dst, int pitch, const uint8_t *mask, int side, uint32_t rgb) {
    for (int y = 0; y < side; ++y, dst += pitch) {
        for (int x = 0; x < side; ++x) {
            dst[x*4] = (uint8_t)(rgb >> 16);
            dst[x*4+1] = (uint8_t)(rgb >> 8);
            dst[x*4+2] = (uint8_t)rgb;
            dst[x*4+3] = *mask++;
        }
    }
}
static inline void bp_image(BloodPaint *ui, RECT box, const void *bgra, int w, int h) {
    if (!bgra || w < 1 || h < 1 || (uint64_t)w*h > 4096u*4096u) return;
    BloodItem *item = bp_add(ui, 2, box, 0, w, h, w*h*4);
    if (!item) return;
    const uint8_t *src = bgra;
    for (int i = 0; i < w*h*4; i += 4) {
        item->data[i] = src[i+2];
        item->data[i+1] = src[i+1];
        item->data[i+2] = src[i];
        item->data[i+3] = 255;
    }
}
#if defined(PP_SHOT_TEST) || defined(PP_SESSION_TEST)
static inline bool bp_submit(BloodPaint *ui, HDC dc) { (void)ui; (void)dc; return false; }
#else
bool bp_submit(BloodPaint *ui, HDC dc);
#endif
static inline void bp_clear(BloodPaint *ui) {
    for (size_t i = 0; i < ui->count; ++i) free(ui->items[i].data);
    free(ui->items);
    *ui = (BloodPaint){0};
}
static inline bool bp_finish(BloodPaint *ui, HDC target) {
    bool ok = !ui->failed && ui->count && target && bp_submit(ui, target);
    bp_clear(ui);
    return ok;
}
