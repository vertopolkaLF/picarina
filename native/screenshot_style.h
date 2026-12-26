#pragma once
#include <math.h>

#include "ui_theme.h"

typedef struct {
    ShotSurface image;
    int w, h, pad;
} ShotPanel;

typedef struct {
    NativePalette palette;
    uint8_t glyph[48*48];
    int unit;
    HFONT title, body, meta, key;
    NativeFonts fonts;
    ShotPanel hint, shortcuts, readout, coords, tile, keycap, micro, lens_rim;
} ShotStyle;

static bool shot_surface(ShotSurface *s, HDC screen, int w, int h);

static void shot_release_surface(ShotSurface *s) {
    if (s->dc) DeleteDC(s->dc);
    if (s->bitmap) DeleteObject(s->bitmap);
}

static void shot_release_style(ShotStyle *ui) {
    ShotPanel *panels[] = {&ui->hint, &ui->shortcuts, &ui->readout, &ui->coords,
                           &ui->tile, &ui->keycap, &ui->micro, &ui->lens_rim};
    for (unsigned i = 0; i < ARRAYSIZE(panels); ++i) shot_release_surface(&panels[i]->image);
    HFONT faces[] = {ui->title, ui->body, ui->meta, ui->key};
    for (unsigned i = 0; i < ARRAYSIZE(faces); ++i) if (faces[i]) DeleteObject(faces[i]);
    native_unload_fonts(&ui->fonts);
}

// Premultiplied BGRA. Cache the rounded gradients, edge light and drop
// shadows for each panel size. Mouse motion only requires a clipped blend.
static bool shot_panel(ShotPanel *panel, int w, int h, float radius, int pad,
                       uint32_t top, uint32_t bottom, uint32_t rim, uint32_t light) {
    panel->w = w;
    panel->h = h;
    panel->pad = pad;
    int stride = w + 2*pad;
    if (!shot_surface(&panel->image, NULL, stride, h + 2*pad)) return false;
    for (int y = -pad; y < h+pad; ++y) {
        float t = (y + .5f) / h;
        float dy = fabsf(y + .5f - h*.5f) - h*.5f + radius;
        uint32_t base = native_mix(top, bottom, t);
        for (int x = -pad; x < w+pad; ++x) {
            float dx = fabsf(x + .5f - w*.5f) - w*.5f + radius;
            float dist = (dx > 0 && dy > 0 ? sqrtf(dx*dx + dy*dy) : (dx > dy ? dx : dy)) - radius;
            float cover = native_clamp(.5f - dist);
            float shadow = pad ? native_clamp(1 - dist/pad) : 0;
            float alpha = cover + (1-cover)*shadow*shadow*(.32f + .34f*native_clamp(t));
            float lobe = light ? native_clamp(1 - fabsf(2*(x+.5f)/w - 1)) : 0;
            float glow = lobe*lobe*native_clamp(1 - fabsf(y+.5f)/(radius*1.4f));
            uint32_t edge = native_mix(rim, light, glow * .88f);
            uint32_t fill = native_mix(base, light, glow * .10f);
            uint32_t rgb = native_mix(fill, edge, dist + 1.5f);
            panel->image.pixels[(y+pad)*stride + x+pad] =
                ((uint32_t)(alpha*255 + .5f) << 24) | native_mix(0, rgb, cover);
        }
    }
    return true;
}

static void shot_place(HDC dc, const ShotPanel *panel, int x, int y) {
    int pad = panel->pad, w = panel->w + 2*pad, h = panel->h + 2*pad;
    GdiAlphaBlend(dc, x-pad, y-pad, w, h, panel->image.dc, 0, 0, w, h,
                  (BLENDFUNCTION){AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
}

// Reuse the popup edge light and shadow on the circular lens. The soft
// inner edge hides the hard pixel steps of GDI's elliptic clip region.
static void shot_lens_rim(HDC dc, ShotStyle *ui, int x, int y, int d) {
    ShotPanel *rim = &ui->lens_rim;
    int w = d + 4;
    if (rim->w != w) {
        shot_release_surface(&rim->image);
        *rim = (ShotPanel){0};
        NativePalette p = ui->palette;
        if (!shot_panel(rim, w, w, w*.5f, 2*ui->unit, p.card, p.deep, p.accent, p.tint)) return;
        for (int j = 0; j < w; ++j) {
            float dy = j - w/2;
            for (int i = 0; i < w; ++i) {
                float dx = i - w/2;
                float a = sqrtf(dx*dx + dy*dy) - (d*.5f - 2);
                if (a >= 1) continue;
                uint32_t *pixel = &rim->image.pixels[(j+rim->pad)*(w+2*rim->pad)+i+rim->pad];
                *pixel = a <= 0 ? 0 : ((uint32_t)(a*255 + .5f) << 24) | native_mix(0, *pixel, a);
            }
        }
    }
    if (rim->image.pixels) shot_place(dc, rim, x-2, y-2);
}

static void shot_tile_icon(ShotStyle *ui, const uint8_t *icon) {
    for (int i = 0; i < 48*48; ++i) ui->glyph[i] = icon[i*4 + 3];
    int w = ui->tile.w, glyph = MulDiv(17, ui->unit, 8), inset = (w-glyph)/2;
    for (int y = 0; y < glyph; ++y) {
        for (int x = 0; x < glyph; ++x) {
            unsigned alpha = 0;
            for (int j = 0; j < 3; ++j) for (int i = 0; i < 3; ++i) {
                int sx = (6*x+2*i+1)*48/(6*glyph), sy = (6*y+2*j+1)*48/(6*glyph);
                alpha += icon[(sy*48 + sx)*4 + 3];
            }
            uint32_t *pixel = &ui->tile.image.pixels[(y+inset)*w + x+inset];
            *pixel = (*pixel & 0xff000000u) | native_mix(*pixel, ui->palette.glyph, alpha/(9.f*255));
        }
    }
}

static bool shot_init_style(ShotStyle *ui, int dpi, const uint8_t *icon, size_t icon_len,
                            const uint8_t *fonts, size_t fonts_len) {
    NativePalette p = ui->palette;
    native_load_fonts(&ui->fonts, fonts, fonts_len);
    int u = ui->unit = MulDiv(8*dpi, p.scale, 96000);
    const wchar_t *medium = ui->fonts.files[0][0] ? L"Google Sans Medium" : L"Segoe UI";
    ui->title = native_font(u, 27, FW_SEMIBOLD, ui->fonts.files[1][0] ? L"Google Sans SemiBold" : L"Segoe UI");
    ui->body = native_font(u, 25, FW_MEDIUM, medium);
    ui->meta = native_font(u, 21, FW_MEDIUM, medium);
    ui->key = native_font(u, 23, FW_BOLD, ui->fonts.files[2][0] ? L"Google Sans" : L"Segoe UI");
    float r = p.radius*u/8.f;
    uint32_t top = native_mix(p.card, p.accent, .034f);
    // Leave room for longer localized selection instructions and shortcut names.
    const int help_width = (pp_ui_lang() == PP_LANG_RU ? 58 : 48) * u;
    if (!shot_panel(&ui->hint, help_width, 7*u, r, 2*u, top, p.floating, p.rim, p.accent) ||
        !shot_panel(&ui->shortcuts, help_width, 45*u, r, 2*u, top, p.floating, p.rim, p.accent) ||
        !shot_panel(&ui->coords, 17*u, 4*u, r, 2*u, top, p.floating, p.rim, p.accent) ||
        !shot_panel(&ui->keycap, 7*u, 3*u, .75f*u, u/2, p.key_top, p.key_bottom, p.key_rim, 0) ||
        !shot_panel(&ui->micro, 4*u, 3*u, .75f*u, u/2, p.key_top, p.key_bottom, p.key_rim, 0))
        return false;
    if (icon && icon_len == 48*48*4) {
        if (!shot_panel(&ui->tile, 4*u, 4*u, 1.125f*u, 0, p.tile_top, p.tile_bottom, p.tile_rim, p.tile_glow)) return false;
        shot_tile_icon(ui, icon);
    }
    return true;
}
