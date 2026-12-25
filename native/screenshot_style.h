#pragma once
#include <math.h>

// The native overlay cannot retain Blood slices. Copy the colors and bake
// the SVG alpha mask into a small tile before returning to the app loop.
// RGB values here use the same 0xRRGGBB representation as ui_theme.blood.
typedef struct {
    uint32_t scale, radius, card, floating, deep, rim, accent, tint, text, secondary, muted;
    uint32_t key_top, key_bottom, key_rim, key_text;
    uint32_t tile_top, tile_bottom, tile_rim, tile_glow, glyph;
} ShotPalette;

typedef struct {
    ShotSurface image;
    int w, h, pad;
} ShotPanel;

typedef struct {
    ShotPalette palette;
    int unit;
    HFONT title, body, meta, key;
    wchar_t files[3][1024];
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
    for (unsigned i = 0; i < ARRAYSIZE(ui->files); ++i)
        if (ui->files[i][0]) RemoveFontResourceExW(ui->files[i], FR_PRIVATE, NULL);
}

static COLORREF shot_color(uint32_t rgb) {
    return RGB(rgb >> 16, rgb >> 8, rgb);
}

static float shot_clamp(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static uint32_t shot_mix(uint32_t a, uint32_t b, float t) {
    unsigned f = (unsigned)(shot_clamp(t) * 256 + .5f);
    unsigned rb = (a & 0xff00ff) * (256-f) + (b & 0xff00ff) * f;
    unsigned g = (a & 0xff00) * (256-f) + (b & 0xff00) * f;
    return ((rb >> 8) & 0xff00ff) | ((g >> 8) & 0xff00);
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
        uint32_t base = shot_mix(top, bottom, t);
        for (int x = -pad; x < w+pad; ++x) {
            float dx = fabsf(x + .5f - w*.5f) - w*.5f + radius;
            float dist = (dx > 0 && dy > 0 ? sqrtf(dx*dx + dy*dy) : (dx > dy ? dx : dy)) - radius;
            float cover = shot_clamp(.5f - dist);
            float shadow = pad ? shot_clamp(1 - dist/pad) : 0;
            float alpha = cover + (1-cover)*shadow*shadow*(.32f + .34f*shot_clamp(t));
            float lobe = light ? shot_clamp(1 - fabsf(2*(x+.5f)/w - 1)) : 0;
            float glow = lobe*lobe*shot_clamp(1 - fabsf(y+.5f)/(radius*1.4f));
            uint32_t edge = shot_mix(rim, light, glow * .88f);
            uint32_t fill = shot_mix(base, light, glow * .10f);
            uint32_t rgb = shot_mix(fill, edge, dist + 1.5f);
            panel->image.pixels[(y+pad)*stride + x+pad] =
                ((uint32_t)(alpha*255 + .5f) << 24) | shot_mix(0, rgb, cover);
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
        ShotPalette p = ui->palette;
        if (!shot_panel(rim, w, w, w*.5f, 2*ui->unit, p.card, p.deep, p.accent, p.tint)) return;
        for (int j = 0; j < w; ++j) {
            float dy = j - w/2;
            for (int i = 0; i < w; ++i) {
                float dx = i - w/2;
                float a = sqrtf(dx*dx + dy*dy) - (d*.5f - 2);
                if (a >= 1) continue;
                uint32_t *pixel = &rim->image.pixels[(j+rim->pad)*(w+2*rim->pad)+i+rim->pad];
                *pixel = a <= 0 ? 0 : ((uint32_t)(a*255 + .5f) << 24) | shot_mix(0, *pixel, a);
            }
        }
    }
    if (rim->image.pixels) shot_place(dc, rim, x-2, y-2);
}

static void shot_tile_icon(ShotStyle *ui, const uint8_t *icon) {
    int w = ui->tile.w, glyph = MulDiv(17, ui->unit, 8), inset = (w-glyph)/2;
    for (int y = 0; y < glyph; ++y) {
        for (int x = 0; x < glyph; ++x) {
            unsigned alpha = 0;
            for (int j = 0; j < 3; ++j) for (int i = 0; i < 3; ++i) {
                int sx = (6*x+2*i+1)*48/(6*glyph), sy = (6*y+2*j+1)*48/(6*glyph);
                alpha += icon[(sy*48 + sx)*4 + 3];
            }
            uint32_t *pixel = &ui->tile.image.pixels[(y+inset)*w + x+inset];
            *pixel = (*pixel & 0xff000000u) | shot_mix(*pixel, ui->palette.glyph, alpha/(9.f*255));
        }
    }
}

static HFONT shot_font(int u, int half_points, int weight, const wchar_t *family) {
    return CreateFontW(-MulDiv(half_points, u, 16), 0, 0, 0, weight, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, family);
}

static bool shot_init_style(ShotStyle *ui, int dpi, const uint8_t *icon, size_t icon_len,
                            const uint8_t *fonts, size_t fonts_len) {
    ShotPalette p = ui->palette;
    // Use the packaged faces privately: the app's DirectWrite slots aren't
    // visible to GDI, and installing fonts system-wide isn't necessary.
    wchar_t dir[960];
    int n = fonts && fonts_len && fonts_len < 4096 ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        (const char *)fonts, (int)fonts_len, dir, ARRAYSIZE(dir)-1) : 0;
    if (n) {
        dir[n] = 0;
        const wchar_t *weights[] = {L"Medium", L"SemiBold", L"Bold"};
        for (unsigned i = 0; i < ARRAYSIZE(weights); ++i) {
            swprintf(ui->files[i], ARRAYSIZE(ui->files[i]), L"%ls\\GoogleSans-%ls.ttf", dir, weights[i]);
            if (!AddFontResourceExW(ui->files[i], FR_PRIVATE, NULL)) ui->files[i][0] = 0;
        }
    }
    int u = ui->unit = MulDiv(8*dpi, p.scale, 96000);
    const wchar_t *medium = ui->files[0][0] ? L"Google Sans Medium" : L"Segoe UI";
    ui->title = shot_font(u, 27, FW_SEMIBOLD, ui->files[1][0] ? L"Google Sans SemiBold" : L"Segoe UI");
    ui->body = shot_font(u, 25, FW_MEDIUM, medium);
    ui->meta = shot_font(u, 21, FW_MEDIUM, medium);
    ui->key = shot_font(u, 23, FW_BOLD, ui->files[2][0] ? L"Google Sans" : L"Segoe UI");
    float r = p.radius*u/8.f;
    uint32_t top = shot_mix(p.card, p.accent, .034f);
    if (!shot_panel(&ui->hint, 48*u, 7*u, r, 2*u, top, p.floating, p.rim, p.accent) ||
        !shot_panel(&ui->shortcuts, 48*u, 25*u, r, 2*u, top, p.floating, p.rim, p.accent) ||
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
