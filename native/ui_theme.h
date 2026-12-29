#pragma once
#include "blood_paint.h"

// Packed by native_palette in win32.blood. Colors are 0xRRGGBB.
typedef struct {
    uint32_t scale, radius, card, floating, deep, rim, accent, tint, text, secondary, muted;
    uint32_t key_top, key_bottom, key_rim, key_text;
    uint32_t tile_top, tile_bottom, tile_rim, tile_glow, glyph;
    uint32_t shell, border, divider, hover, press, danger;
} NativePalette;

static inline COLORREF native_color(uint32_t rgb) {
    return RGB(rgb >> 16, rgb >> 8, rgb);
}

static inline void native_panel(BloodPaint *ui, RECT box, uint32_t top, uint32_t bottom,
                                uint32_t border, int radius) {
    bp_rect(ui, box, native_color(border), radius);
    InflateRect(&box, -1, -1);
    bp_add(ui, 3, box, native_color(top), radius > 0 ? radius - 1 : 0, bottom, 0);
}

static inline float native_clamp(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static inline uint32_t native_mix(uint32_t a, uint32_t b, float t) {
    unsigned f = (unsigned)(native_clamp(t) * 256 + .5f);
    unsigned rb = (a & 0xff00ff) * (256-f) + (b & 0xff00ff) * f;
    unsigned g = (a & 0xff00) * (256-f) + (b & 0xff00) * f;
    return ((rb >> 8) & 0xff00ff) | ((g >> 8) & 0xff00);
}

static inline HFONT native_font(int u, int half_points, int weight, const wchar_t *family) {
    return CreateFontW(-MulDiv(half_points, u, 16), 0, 0, 0, weight, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, family);
}

typedef struct { wchar_t files[3][1024]; } NativeFonts;

static inline void native_font_files(NativeFonts *ui, const uint8_t *fonts, size_t fonts_len, size_t count) {
    wchar_t dir[960];
    int n = fonts && fonts_len && fonts_len < 4096 ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        (const char *)fonts, (int)fonts_len, dir, ARRAYSIZE(dir)-1) : 0;
    if (n) {
        dir[n] = 0;
        const wchar_t *weights[] = {L"Medium", L"SemiBold", L"Bold"};
        for (unsigned i = 0; i < count && i < ARRAYSIZE(weights); ++i) {
            swprintf(ui->files[i], ARRAYSIZE(ui->files[i]), L"%ls\\GoogleSans-%ls.ttf", dir, weights[i]);
        }
    }
}

// DirectWrite's private font slots aren't visible to GDI.
static inline void native_register_fonts(NativeFonts *ui) {
    for (unsigned i = 0; i < ARRAYSIZE(ui->files); ++i)
        if (ui->files[i][0] && !AddFontResourceExW(ui->files[i], FR_PRIVATE, NULL))
            ui->files[i][0] = 0;
}

static inline void native_load_fonts(NativeFonts *ui, const uint8_t *fonts, size_t fonts_len) {
    native_font_files(ui, fonts, fonts_len, ARRAYSIZE(ui->files));
    native_register_fonts(ui);
}

static inline void native_unload_fonts(NativeFonts *ui) {
    for (unsigned i = 0; i < ARRAYSIZE(ui->files); ++i)
        if (ui->files[i][0]) RemoveFontResourceExW(ui->files[i], FR_PRIVATE, NULL);
    memset(ui, 0, sizeof(*ui));
}
