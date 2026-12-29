#pragma once
#include <math.h>

#include "ui_theme.h"

typedef struct {
    ShotSurface image;
    int w, h, pad;
    unsigned stamp;
} ShotPanel;

typedef struct {
    NativePalette palette;
    uint8_t glyph[48*48];
    int unit;
    PpLang lang;
    HFONT title, body, meta, key;
    NativeFonts fonts;
    ShotPanel hint, shortcuts, readout, coords, tile, keycap, micro, lens_rim, toolbar;
} ShotStyle;

static bool shot_surface(ShotSurface *s, HDC screen, int w, int h);

static void shot_release_surface(ShotSurface *s) {
    if (s->dc) DeleteDC(s->dc);
    if (s->bitmap) DeleteObject(s->bitmap);
}

static void shot_release_style(ShotStyle *ui) {
    ShotPanel *panels[] = {&ui->hint,   &ui->shortcuts, &ui->readout,  &ui->coords, &ui->tile,
                           &ui->keycap, &ui->micro,     &ui->lens_rim, &ui->toolbar};
    for (unsigned i = 0; i < ARRAYSIZE(panels); ++i) shot_release_surface(&panels[i]->image);
    HFONT faces[] = {ui->title, ui->body, ui->meta, ui->key};
    for (unsigned i = 0; i < ARRAYSIZE(faces); ++i) if (faces[i]) DeleteObject(faces[i]);
    native_unload_fonts(&ui->fonts);
}

// Premultiplied BGRA. Cache the rounded gradients, edge light and drop
// shadows for each panel size. Mouse motion only requires a clipped blend.
static bool shot_panel(ShotPanel *panel, int w, int h, float radius, int pad,
                       uint32_t top, uint32_t bottom, uint32_t rim, uint32_t light, float hole) {
    panel->w = w;
    panel->h = h;
    panel->pad = pad;
    int stride = w + 2*pad;
    if (!shot_surface(&panel->image, NULL, stride, h + 2*pad)) return false;
    for (int y = -pad; y < h+pad; ++y) {
        float t = (y + .5f) / h;
        float dy = fabsf(y + .5f - h*.5f) - h*.5f + radius;
        uint32_t base = native_mix(top, bottom, t);
        uint32_t *row = panel->image.pixels + (y+pad)*stride + pad;
        // The lens clip is centered on integer pixels, unlike the outer gradient.
        float cy = y - h/2;
        float span = hole*hole - cy*cy;
        int half = hole > 0 && span >= 0 ? (int)sqrtf(span) : -1;
        for (int x = -pad; x < w+pad; ++x) {
            if (half >= 0 && x == w/2-half) {
                memset(row+x, 0, (2*half+1)*sizeof(*row));
                x += 2*half;
                continue;
            }
            float dx = fabsf(x + .5f - w*.5f) - w*.5f + radius;
            float dist = (dx > 0 && dy > 0 ? sqrtf(dx*dx + dy*dy) : (dx > dy ? dx : dy)) - radius;
            float cover = native_clamp(.5f - dist);
            float shadow = pad ? native_clamp(1 - dist/pad) : 0;
            float alpha = cover + (1-cover)*shadow*shadow*(.32f + .34f*native_clamp(t));
            uint32_t opacity = (uint32_t)(alpha*255 + .5f) << 24;
            if (!cover) {
                row[x] = opacity;
                continue;
            }
            if (!hole && dist <= -1.5f && (!light || fabsf(y+.5f) >= radius*1.4f)) {
                row[x] = opacity | base;
                continue;
            }
            float lobe = light ? native_clamp(1 - fabsf(2*(x+.5f)/w - 1)) : 0;
            float glow = lobe*lobe*native_clamp(1 - fabsf(y+.5f)/(radius*1.4f));
            uint32_t edge = native_mix(rim, light, glow * .88f);
            uint32_t fill = native_mix(base, light, glow * .10f);
            uint32_t rgb = native_mix(fill, edge, dist + 1.5f);
            row[x] = opacity | native_mix(0, rgb, cover);
            if (hole > 0) {
                float cx = x - w/2;
                float a = sqrtf(cx*cx + cy*cy) - hole;
                if (a < 1) row[x] = ((uint32_t)(a*255 + .5f) << 24) | native_mix(0, row[x], a);
            }
        }
    }
    return true;
}

static void shot_place(HDC dc, const ShotPanel *panel, int x, int y) {
    int pad = panel->pad, w = panel->w + 2*pad, h = panel->h + 2*pad;
    GdiAlphaBlend(dc, x-pad, y-pad, w, h, panel->image.dc, 0, 0, w, h,
                  (BLENDFUNCTION){AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
}

// One native display-list item per button surface. The selector keeps the
// existing hit boxes and the Blood theme owns the lighting and geometry.
typedef enum {
    SHOT_TILE, SHOT_COMMAND, SHOT_DELETE, SHOT_SWATCH, SHOT_SWITCH, SHOT_KEY, SHOT_WELL
} ShotFace;
enum { SHOT_FACE = 7, SHOT_ON = 1, SHOT_HOT = 2, SHOT_DOWN = 4, SHOT_DISABLED = 8 };

static void shot_face(BloodPaint *paint, RECT box, ShotFace face, uint32_t tint, int state) {
    bp_add(paint, SHOT_FACE, box, native_color(tint), face, state, 0);
}

// No Blood host (or a lost device). Keep the controls legible, including
// the position of the switch thumb and the ring around the current pigment.
static void shot_face_fallback(HDC dc, RECT r, const BloodItem *item, const NativePalette *p) {
    int type = item->a, h = r.bottom - r.top;
    bool active = item->b & SHOT_ON, hot = item->b & SHOT_HOT, pressed = item->b & SHOT_DOWN;
    uint32_t hue = item->color, rim = p->key_rim, top = p->key_top, bottom = p->key_bottom;
    int diameter = type == SHOT_TILE || type == SHOT_KEY ? h / 2 : h;
    int inset = 1;
    if (type == SHOT_SWATCH) {
        rim = active ? p->text : hot ? hue : p->deep;
        inset = (h + 3) / 7;
        top = native_mix(hue, p->text, .14f);
        bottom = native_mix(hue, 0, .14f);
    } else if (type == SHOT_SWITCH) {
        if (active) { rim = 0x39d5a1; top = 0x17954c; bottom = 0x095d38; }
    } else if (type == SHOT_WELL || (item->b & SHOT_DISABLED)) {
        rim = p->card;
        top = p->deep;
        bottom = p->floating;
    } else {
        if (active) {
            rim = p->accent;
            top = 0x457ef1;
            bottom = 0x2452bc;
        } else {
            rim = native_mix(rim, hue, hot ? .55f : .12f);
            top = native_mix(top, hue, hot ? .21f : .08f);
            bottom = native_mix(bottom, hue, .04f);
        }
        if (pressed) r.top += h / 16;
    }
    SetDCBrushColor(dc, native_color(rim));
    RoundRect(dc, r.left, r.top, r.right, r.bottom, diameter, diameter);
    RECT f = r;
    InflateRect(&f, -inset, -inset);
    if (IsRectEmpty(&f)) return;
    diameter -= 2 * inset;
    HRGN clip = CreateRoundRectRgn(f.left, f.top, f.right + 1, f.bottom + 1, diameter, diameter);
    if (clip) {
        int saved = SaveDC(dc);
        if (saved) {
            ExtSelectClipRgn(dc, clip, RGN_AND);
            TRIVERTEX gradient[] = {
                {f.left, f.top, (top >> 16) << 8, (top & 0xff00), (top & 0xff) << 8, 0},
                {f.right, f.bottom, (bottom >> 16) << 8, (bottom & 0xff00), (bottom & 0xff) << 8, 0}
            };
            GRADIENT_RECT pair = {0, 1};
            GdiGradientFill(dc, gradient, 2, &pair, 1, GRADIENT_FILL_RECT_V);
            RestoreDC(dc, saved);
        }
        DeleteObject(clip);
    }
    if (type == SHOT_SWITCH) {
        int pad = MulDiv(3, h, 20), x = active ? r.right - h : r.left;
        SetDCBrushColor(dc, native_color(p->text));
        Ellipse(dc, x + pad, r.top + pad, x + h - pad, r.bottom - pad);
    }
}

// On a failed renderer submission replay the cached controls directly into
// their DIB. Keep the same hit boxes and SVG masks, including on a CPU-only
// test desktop. No capture should leave invisible buttons intercepting clicks.
static void shot_panel_fallback(const BloodPaint *paint, ShotPanel *panel, const ShotStyle *ui) {
    HDC dc = panel->image.dc;
    int a = panel->pad, stride = panel->w + 2 * a;
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(NULL_PEN));
    SetBkMode(dc, TRANSPARENT);
    for (size_t i = 0; i < paint->count; ++i) {
        const BloodItem *item = &paint->items[i];
        int x = a + item->x, y = a + item->y;
        RECT r = {x, y, x + item->w, y + item->h};
        COLORREF color = native_color(item->color);
        if (item->kind == SHOT_FACE) {
            shot_face_fallback(dc, r, item, &ui->palette);
        } else if (item->kind == 1) {
            wchar_t label[512];
            int n = MultiByteToWideChar(CP_UTF8, 0, (char *)item->data, item->length, label, ARRAYSIZE(label));
            SelectObject(dc, item->b & 4 ? ui->key : ui->body);
            SetTextColor(dc, color);
            if (n) DrawTextW(dc, label, n, &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | (item->b & 3));
        } else if (item->mask) {
            GdiFlush();
            for (int j = 0; j < item->h; ++j) {
                if (y + j < a || y + j >= a + panel->h) continue;
                uint32_t *row = panel->image.pixels + (y + j) * stride;
                const uint8_t *src = item->mask + (j * item->a / item->h) * item->a;
                for (int k = 0; k < item->w; ++k) {
                    if (x + k < a || x + k >= a + panel->w) continue;
                    float alpha = src[k * item->a / item->w] / 255.f;
                    row[x + k] = 0xff000000u | native_mix(row[x + k], item->color, alpha);
                }
            }
        } else {
            SetDCBrushColor(dc, color);
            if (item->a)
                RoundRect(dc, x, y, r.right, r.bottom, 2 * item->a, 2 * item->a);
            else
                FillRect(dc, &r, GetStockObject(DC_BRUSH));
        }
    }
    GdiFlush();
    for (int y = a; y < a + panel->h; ++y) {
        uint32_t *row = panel->image.pixels + y * stride;
        for (int x = a; x < a + panel->w; ++x)
            if (!(row[x] >> 24)) row[x] |= 0xff000000u;
    }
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
        if (!shot_panel(rim, w, w, w*.5f, 2*ui->unit, p.card, p.deep, p.accent, p.tint, d*.5f - 2)) {
            shot_release_surface(&rim->image);
            *rim = (ShotPanel){0};
            return;
        }
    }
    if (rim->image.pixels) shot_place(dc, rim, x-2, y-2);
}

// Blood paints the interior. Cache the GDI border and shadow only for cards
// that actually reach the screen, including when Blood submission fails.
static bool shot_prepare_card(ShotPanel *panel, const ShotStyle *ui) {
    if (panel->image.pixels) return true;
    NativePalette p = ui->palette;
    ShotPanel card = {0};
    if (!shot_panel(&card, panel->w, panel->h, p.radius*ui->unit/8.f, panel->pad,
                    native_mix(p.card, p.accent, .034f), p.floating, p.rim, p.accent, 0)) {
        shot_release_surface(&card.image);
        return false;
    }
    *panel = card;
    return true;
}

static void shot_set_glyph(ShotStyle *ui, const uint8_t *icon, size_t icon_len) {
    if (!icon || icon_len != 48*48*4) return;
    ui->tile = (ShotPanel){.w=4*ui->unit, .h=4*ui->unit};
    for (int i = 0; i < 48*48; ++i) ui->glyph[i] = icon[i*4 + 3];
}

static bool shot_init_style(ShotStyle *ui, int dpi, const uint8_t *icon, size_t icon_len,
                            const uint8_t *fonts, size_t fonts_len) {
    NativePalette p = ui->palette;
    if (dpi <= 0) return false;
    native_load_fonts(&ui->fonts, fonts, fonts_len);
    int u = ui->unit = MulDiv(8*dpi, p.scale, 96000);
    const wchar_t *medium = ui->fonts.files[0][0] ? L"Google Sans Medium" : L"Segoe UI";
    ui->title = native_font(u, 27, FW_SEMIBOLD, ui->fonts.files[1][0] ? L"Google Sans SemiBold" : L"Segoe UI");
    ui->body = native_font(u, 25, FW_MEDIUM, medium);
    ui->meta = native_font(u, 21, FW_MEDIUM, medium);
    ui->key = native_font(u, 23, FW_BOLD, ui->fonts.files[2][0] ? L"Google Sans" : L"Segoe UI");
    if (!ui->title || !ui->body || !ui->meta || !ui->key) return false;
    ui->lang = pp_ui_lang();
    const int help_width = (ui->lang == PP_LANG_RU ? 58 : 48) * u;
    ui->hint = (ShotPanel){.w=help_width, .h=7*u, .pad=2*u};
    ui->shortcuts = (ShotPanel){.w=help_width, .h=45*u, .pad=2*u};
    ui->coords = (ShotPanel){.w=17*u, .h=4*u, .pad=2*u};
    // Keycaps and the icon are drawn directly from geometry and the alpha mask.
    ui->keycap = (ShotPanel){.w=7*u, .h=3*u, .pad=u/2};
    ui->micro = (ShotPanel){.w=4*u, .h=3*u, .pad=u/2};
    shot_set_glyph(ui, icon, icon_len);
    return true;
}
