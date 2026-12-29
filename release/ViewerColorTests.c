// No visible windows or clipboard writes. Use a private HKCU subkey for preference tests.
#define COBJMACROS
#include <windows.h>
static HGLOBAL copied, copied_dib, copied_png;
static BOOL mock_ctrl, mock_shift;
// Keep keyboard and clipboard state private even on the inactive desktop.
#define GetKeyState(key) (((key) == VK_CONTROL && mock_ctrl) || ((key) == VK_SHIFT && mock_shift) ? 0x8000 : 0)
#define OpenClipboard(hwnd) TRUE
#define GetClipboardData(format) NULL
#define IsClipboardFormatAvailable(format) FALSE
#define EmptyClipboard() TRUE
#define SetClipboardData(format, data) ((format) == CF_UNICODETEXT ? (copied = (data)) : \
    (format) == CF_DIBV5 ? (copied_dib = (data)) : (copied_png = (data)))
#define CloseClipboard() ((void)0)
#include "../native/viewer.c"
#include "NativeTheme.h"
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "Viewer test failed at line %d\n", __LINE__); return 1; } } while (0)
#include <stdio.h>

static bool test_surface(Overlay *o, int w, int h) {
    BITMAPINFO bi = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER),
        .biWidth = w, .biHeight = -h, .biPlanes = 1, .biBitCount = 32}};
    *o = (Overlay){.w = w, .h = h, .dc = CreateCompatibleDC(NULL)};
    o->bitmap = CreateDIBSection(o->dc, &bi, DIB_RGB_COLORS, (void **)&o->bits, NULL, 0);
    if (!o->dc || !o->bitmap || !o->bits) return false;
    o->old = SelectObject(o->dc, o->bitmap);
    return o->old != NULL;
}

// Exercise both surface backends, including row padding, sub-10px
// windows and a resize past the reusable surface budget and back.
static int test_panel_pixels(void) {
    Overlay dst;
    CHECK(test_surface(&dst, 1040, 540));
    const SIZE sizes[] = {{1, 1}, {4, 5}, {257, 43}, {256, 60}, {93, 7}, {1025, 530}, {3, 2}, {401, 61}};
    for (unsigned i = 0; i < ARRAYSIZE(sizes); ++i) {
        int w = sizes[i].cx, h = sizes[i].cy;
        RECT box = {7, 3, 7 + w, 3 + h}, clip = box;
        if (w > 5 && (i & 1)) { clip.left += 2; clip.bottom--; }
        memset(dst.bits, 0xa8, (size_t)dst.w * dst.h * 4);
        if (!EqualRect(&box, &clip))
            CHECK(IntersectClipRect(dst.dc, clip.left, clip.top, clip.right, clip.bottom) > NULLREGION);
        BloodPaint ui;
        bp_begin(&ui, box, RGB(255, 0, 0));
        bp_rect(&ui, (RECT){box.left + w/2, box.top + h/2, box.right, box.bottom}, RGB(0, 255, 0), 0);
        CHECK(bp_finish(&ui, dst.dc) && GdiFlush());
        SelectClipRgn(dst.dc, NULL);
        for (int y = 0; y < dst.h; ++y) {
            for (int x = 0; x < dst.w; ++x) {
                DWORD pixel = dst.bits[y * dst.w + x];
                if (x < clip.left || x >= clip.right || y < clip.top || y >= clip.bottom)
                    CHECK(pixel == 0xa8a8a8a8);
                else
                    CHECK((pixel & 0xffffff) == (x >= box.left + w/2 && y >= box.top + h/2 ? 0x00ff00 : 0xff0000));
            }
        }
    }
    release_overlay(&dst);
    return 0;
}

static int test_scaled_pixels(void) {
#if defined(__x86_64__) || defined(_M_X64)
    // Compare against the original GDI filter, including odd strides, partial
    // visibility, nearly 1:1 reduction and a split across worker bands.
    const int cases[][4] = {{79, 263, 2, 123}, {133, 103, 132, 102}, {341, 307, 93, 76},
                            {512, 256, 128, 64}, {2161, 1303, 1309, 752},
                            {341, 307, 93, 76}, {37, 23, 116, 73}, {83, 59, 166, 118},
                            {73, 41, 74, 42}, {1, 1, 32, 32}, {15, 13, 23, 19},
                            {301, 177, 301, 177}, {82, 59, 82, 59}};
    for (unsigned i = 0; i < ARRAYSIZE(cases); ++i) {
        int iw = cases[i][0], ih = cases[i][1], w = cases[i][2], h = cases[i][3];
        int stride = iw + 17, dw = w + 19, dh = h + 12;
        DWORD *src = malloc((size_t)stride * (ih + 3) * 4);
        CHECK(src);
        for (int j = 0; j < stride * (ih + 3); ++j)
            src[j] = (j * 1293817321u + (j >> 4)) ^ ((j + 7) * 912371711u);
        Picture pic = {.w = stride, .h = ih + 3, .pixels = (BYTE *)src};
        Overlay ref;
        CHECK(test_surface(&pic.overlay, dw, dh) && test_surface(&ref, dw, dh));
        memset(pic.overlay.bits, 0x24, dw * dh * 4);
        memset(ref.bits, 0x24, dw * dh * 4);
        Span x = {7, iw, i & 1 ? -3 : 5, w}, y = {3, ih, i & 1 ? 5 : -2, h};
        BITMAPINFO bi = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER),
            .biWidth = stride, .biHeight = -ih, .biPlanes = 1, .biBitCount = 32}};
        int left = i > 1 ? 11 : 0;
        int right = i == 5 ? left + 1 : i >= 6 ? w - 2 : dw;
        int top = i >= 6 ? 8 : 0, bottom = i >= 6 ? h - 3 : dh - 9;
        IntersectClipRect(ref.dc, left, top, right, bottom);
        IntersectClipRect(pic.overlay.dc, left, top, right, bottom);
        SetStretchBltMode(ref.dc, w > iw ? COLORONCOLOR : HALFTONE);
        SetBrushOrgEx(ref.dc, 0, 0, NULL);
        CHECK(StretchDIBits(ref.dc, x.pos, y.pos, w, h, x.first, 0, iw, ih,
                            src + y.first * stride, &bi, DIB_RGB_COLORS, SRCCOPY) > 0);
        CHECK(scale_overlay_image(pic.overlay.dc, &pic, x, y) && GdiFlush());
        RECT clip = {left, top, right, bottom}, dest = {x.pos, y.pos, x.pos + w, y.pos + h};
        CHECK(IntersectRect(&clip, &clip, &dest));
        for (int j = 0; j < dw * dh; ++j) {
            POINT point = {j % dw, j / dw};
            DWORD expected = PtInRect(&clip, point) ? ref.bits[j] | 0xff000000u : 0x24242424u;
            CHECK(pic.overlay.bits[j] == expected);
        }
        release_overlay(&pic.overlay);
        release_overlay(&ref);
        free(src);
    }
#endif
    return 0;
}

static int test_compact_pixels(void) {
    // Full, empty, same-color, sparse, dense, and a final partial block.
    enum { w = 47, h = 7, count = w * h };
    BYTE raw[4 * count], display[4 * count], expected[4 * count], restored[4 * count];
    for (UINT i = 0; i < count; ++i) {
        BYTE *p = raw + 4 * i;
        DWORD v = i * 0x3b1f5d71u;
        switch (i / PIXEL_BLOCK) {
        case 0: v |= 0xff000000u; break;
        case 1: v = 0; break;
        case 2: v = (v & 0xff000000u) | 0x123456u; break;
        case 3: v = i % 64 == 0 || i % 64 == 63 ? (v & 0xffffffu) : v | 0xff000000u; break;
        }
        memcpy(p, &v, 4);
        BYTE *out = expected + 4 * i;
        out[3] = p[3];
        const BYTE canvas[] = {GetBValue(CANVAS), GetGValue(CANVAS), GetRValue(CANVAS)};
        for (UINT c = 0; c < 3; ++c)
            out[c] = (p[c] * p[3] + canvas[c] * (255 - p[3]) + 127) / 255;
    }
    Picture pic = {.w = w, .h = h, .pixels = display};
    memcpy(display, raw, sizeof raw);
    CHECK(prepare_pixels(&pic, false) && pic.bar.transparent && pic.blocks);
    CHECK(!pic.blocks[0] && pic.blocks[1] == ORIGINAL_SOLID);
    CHECK((pic.blocks[2] & ORIGINAL_SOLID) && (pic.blocks[3] & ORIGINAL_SPARSE));
    CHECK(!memcmp(display, expected, sizeof expected));
    UINT gw, gh;
    BYTE *qr_gray = viewer_gray(&pic, &gw, &gh, true);
    CHECK(qr_gray && gw == w && gh == h);
    for (UINT i = 0; i < count; ++i) {
        CHECK(original_bgra(&pic, i) == read_bgra(raw + i * 4));
        CHECK(qr_gray[i] == viewer_luma(raw + i * 4, true));
    }
    free(qr_gray);
    for (int i = 0; i < 4; ++i) {
        BYTE *scratch = malloc(sizeof raw);
        CHECK(scratch);
        rotate_view_pixels(&pic, scratch);
        expand_source(&pic, restored);
        if (i == 0) {
            CHECK(pic.w == h && pic.h == w);
            for (UINT y = 0; y < h; ++y) for (UINT x = 0; x < w; ++x)
                CHECK(!memcmp(raw + 4 * (y*w+x), restored + 4 * (x*h+h-1-y), 4));
        }
    }
    CHECK(!memcmp(restored, raw, sizeof raw) && !memcmp(display, expected, sizeof expected));
    free(pic.source);
    Picture thumb = {.w = w, .h = h, .pixels = display};
    memcpy(display, raw, sizeof raw);
    CHECK(prepare_image(&thumb, NULL, false, NULL));
    CHECK(!thumb.source && !thumb.blocks && !memcmp(display, expected, sizeof expected));
    return 0;
}

static int test_toolbar_layout(void) {
    HWND hwnd = CreateWindowExW(0, L"STATIC", NULL, WS_POPUP, 0, 0, 960, 640,
                                NULL, NULL, GetModuleHandleW(NULL), NULL);
    CHECK(hwnd && !IsWindowVisible(hwnd));
    Picture pic = {.w = 1, .h = 1, .pixels = (BYTE[4]){0}, .title = L"layout.png"};
    Toolbar *t = &pic.tools;
    const int widths[] = {354, 370, 480, 620, 740, 960, 1920};
    const int dpis[] = {96, 120, 144, 192};
    for (unsigned j = 0; j < ARRAYSIZE(dpis); ++j) {
        status_dpi(&pic.bar, dpis[j]);
        for (unsigned k = 0; k < ARRAYSIZE(widths); ++k) {
            int width = dp(&pic, widths[k]);
            CHECK(SetWindowPos(hwnd, NULL, 0, 0, width, 520, SWP_NOACTIVATE | SWP_NOZORDER));
            for (int state = 0; state < 4; ++state) {
                pic.fullscreen = (state & 1) != 0;
                t->sampled = (state & 2) != 0;
                for (int fmt = 0; fmt < COLOR_COUNT; ++fmt) {
                    t->format = fmt;
                    toolbar_layout(hwnd, &pic);
                    int right = dp(&pic, 12);
                    for (Tool tool = TOOL_OUT; tool < TOOL_COUNT; ++tool) {
                        RECT b = t->bounds[tool];
                        if (IsRectEmpty(&b)) continue;
                        CHECK(b.left >= right && b.bottom == dp(&pic, 46) - b.top);
                        CHECK(tool_at(t, (POINT){(b.left+b.right)/2, (b.top+b.bottom)/2}) == tool);
                        right = b.right;
                    }
                    CHECK(right == width-dp(&pic, 12));
                    CHECK(!IsRectEmpty(&t->bounds[TOOL_SAMPLE]));
                    CHECK(t->bounds[TOOL_SAMPLE].right == t->bounds[TOOL_FORMAT].left);
                    // No half steppers, missing overflow action or shifting
                    // targets when moving between the image and its margin.
                    CHECK(IsRectEmpty(&t->bounds[TOOL_MORE]) != IsRectEmpty(&t->bounds[TOOL_DETAILS]));
                    HMENU hidden = overflow_menu(&pic);
                    CHECK(hidden && GetMenuItemCount(hidden) <= 24);
                    for (Tool i = TOOL_OUT; i <= TOOL_DETAILS; ++i) {
                        bool in_menu = GetMenuState(hidden, i, MF_BYCOMMAND) != (UINT)-1;
                        CHECK(in_menu == (IsRectEmpty(&t->bounds[i]) != FALSE));
                    }
                    DestroyMenu(hidden);
                    for (size_t g = 0; g < ARRAYSIZE(tool_groups); ++g) {
                        Tool first = tool_groups[g].first, last = tool_groups[g].last;
                        for (Tool i = first; i <= last; ++i)
                            CHECK(IsRectEmpty(&t->bounds[i]) == IsRectEmpty(&t->bounds[first]));
                    }
                    RECT before[TOOL_COUNT];
                    memcpy(before, t->bounds, sizeof(before));
                    t->sampled = !t->sampled;
                    toolbar_layout(hwnd, &pic);
                    CHECK(!memcmp(before, t->bounds, sizeof(before)));
                    t->sampled = !t->sampled;
                    if (widths[k] >= 960) {
                        CHECK(!t->compact_color && !IsRectEmpty(&t->bounds[TOOL_QR]));
                        RECT title = viewer_title_box(&pic, (RECT){0, 0, width, dp(&pic, 46)});
                        CHECK(title.left >= t->bounds[TOOL_QR].right + dp(&pic, 12));
                        CHECK(title.right <= t->bounds[TOOL_PICK].left - dp(&pic, 12));
                        if (widths[k] == 1920) CHECK(title.left + title.right == width);
                    }
                }
            }
        }
    }
    release_status_fonts(&pic.bar);
    DestroyWindow(hwnd);
    return 0;
}

// The shortest supported overlapped window has room for only one property.
// Every value must still be reachable and the close button must stay separate.
static int test_details_layout(void) {
    HWND hwnd = CreateWindowExW(0, L"STATIC", NULL, WS_POPUP, 0, 0, 354, 220,
                                NULL, NULL, GetModuleHandleW(NULL), NULL);
    CHECK(hwnd && !IsWindowVisible(hwnd));
    Picture pic = {.w = 1, .h = 1, .pixels = (BYTE[4]){0}, .details_open = true};
    details.count = 9;
    for (UINT dpi = 96; dpi <= 192; dpi += 24) {
        pic.bar.dpi = dpi;
        CHECK(SetWindowPos(hwnd, NULL, 0, 0, dp(&pic, 354), dp(&pic, 220), SWP_NOACTIVATE | SWP_NOZORDER));
        RECT panel = details_box(hwnd, &pic), card = details_card(&pic, panel);
        RECT close = details_close_box(&pic, panel), overlap;
        CHECK(details_page(&pic, panel) == 1 && !IsRectEmpty(&card));
        CHECK(!IntersectRect(&overlap, &close, &card));
        CHECK(details_hit(hwnd, &pic, (POINT){close.left + 1, close.top + 1}) == DETAILS_CLOSE);
        POINT row = {(card.left + card.right) / 2, (card.top + card.bottom) / 2};
        for (int i = 0; i < details.count; ++i) {
            details_hover(hwnd, &pic, row);
            CHECK(details.hot == i && details_hit(hwnd, &pic, row) == i);
            scroll_details(hwnd, &pic, -WHEEL_DELTA);
        }
        CHECK(details.first == details.count - 1);
        CHECK(SetWindowPos(hwnd, NULL, 0, 0, dp(&pic, 960), dp(&pic, 900), SWP_NOACTIVATE | SWP_NOZORDER));
        scroll_details(hwnd, &pic, 0);
        CHECK(!details.first && details_page(&pic, details_box(hwnd, &pic)) >= details.count);
    }
    details.count = 0;
    details.hot = DETAILS_NONE;
    DestroyWindow(hwnd);
    return 0;
}

// A swatch-only update must preserve the same glyph positions and group
// corners as a full-width toolbar, including at fractional Windows scaling.
static int test_sample_update(void) {
    HWND hwnd = CreateWindowExW(0, L"STATIC", NULL, WS_POPUP, 0, 0, 1680, 760,
                                NULL, NULL, GetModuleHandleW(NULL), NULL);
    CHECK(hwnd && !IsWindowVisible(hwnd));
    Picture pic = {.w = 1, .h = 1, .pixels = (BYTE[4]){0}, .fullscreen = true, .title = L"sample.png"};
    pic.tools.sampled = true;
    const UINT dpis[] = {96, 120, 144, 192};
    for (unsigned n = 0; n < ARRAYSIZE(dpis); ++n) {
        status_dpi(&pic.bar, dpis[n]);
        int w = 1680, h = dp(&pic, 46);
        RECT row = {0, 0, w, h};
        Overlay actual, expected;
        CHECK(test_surface(&actual, w, h) && test_surface(&expected, w, h));
        for (DWORD fmt = 0; fmt < COLOR_COUNT; ++fmt) {
            pic.tools.format = fmt;
            toolbar_layout(hwnd, &pic);
            RECT sample = pic.tools.bounds[TOOL_SAMPLE];
            pic.tools.bgra = 0xff010203;
            paint_toolbar(actual.dc, row, &pic);
            pic.tools.bgra = 0x96fca401;
            CHECK(IntersectClipRect(actual.dc, sample.left, sample.top, sample.right, sample.bottom) > NULLREGION);
            RECT clipped;
            CHECK(GetClipBox(actual.dc, &clipped) == SIMPLEREGION && EqualRect(&sample, &clipped));
            paint_toolbar(actual.dc, row, &pic);
            SelectClipRgn(actual.dc, NULL);
            paint_toolbar(expected.dc, row, &pic);
            CHECK(GdiFlush() && !memcmp(actual.bits, expected.bits, (size_t)w * h * 4));
        }
        release_overlay(&actual);
        release_overlay(&expected);
    }
    release_status_fonts(&pic.bar);
    DestroyWindow(hwnd);
    return 0;
}

static int test_tooltips(void) {
    Picture pic = {0};
    for (UINT dpi = 96; dpi <= 192; dpi += 24) {
        status_dpi(&pic.bar, dpi);
        for (PpLang lang = PP_LANG_EN; lang <= PP_LANG_RU; ++lang) {
            for (Tool tool = TOOL_OUT; tool < TOOL_COUNT; ++tool) {
                TipLayout l = tip_layout(&pic, tool, lang, dp(&pic, 800));
                CHECK(l.title && *l.title && l.width > 0 && l.width <= dp(&pic, 464));
                CHECK(l.height == dp(&pic, l.help ? 49 : 32));
                if (tool == TOOL_COPY) {
                    CHECK(!wcschr(l.title, L'(') && l.key && !wcscmp(l.key, L"Ctrl+Shift+C"));
                    CHECK(l.width >= tip_text_width(&pic, l.title, 12) + l.key_width + dp(&pic, 26));
                }
                RECT work = {-1600, -100, 0, 850};
                POINT pos = tip_position(&pic, &l, (RECT){-36, 770, 0, 825}, work);
                CHECK(pos.x + l.width + 2*l.shadow <= work.right && pos.y + l.height + l.shadow < 770);
                pos = tip_position(&pic, &l, (RECT){-1600, -95, -1564, -52}, work);
                CHECK(pos.x >= work.left && pos.y > -52);
                Overlay tip = {0};
                CHECK(paint_tip(&pic, &l, &tip));
                CHECK(tip.bits[0] == 0 && tip.bits[tip.w * tip.h - 1] == 0);
                DWORD body = tip.bits[tip.h / 2 * tip.w + l.shadow + dp(&pic, 4)];
                CHECK((body >> 24) == 255 && (body & 0xffffff) < 0x404040u);
                int ink = 0;
                for (int i = 0; i < tip.w * tip.h; ++i) {
                    DWORD pixel = tip.bits[i];
                    unsigned alpha = pixel >> 24;
                    CHECK(GetRValue(pixel) <= alpha && GetGValue(pixel) <= alpha && GetBValue(pixel) <= alpha);
                    if (GetGValue(pixel) > 170) ++ink;
                }
                CHECK(ink > 20 && ink < tip.w * tip.h / 3);
                // The renderer fits overflowing labels with an ellipsis.
                // Compare the actual lettering against an unconstrained card.
                TipLayout room = l;
                room.width += dp(&pic, 96);
                Overlay reference = {0};
                CHECK(paint_tip(&pic, &room, &reference));
                int text_end = tip.w - l.shadow - dp(&pic, 8) - l.key_width;
                int base = l.shadow + dp(&pic, 23);
                for (int y = 0; y < tip.h; ++y) {
                    int end = l.help && y >= base ? tip.w - l.shadow : text_end;
                    for (int x = l.shadow; x < end; ++x) {
                        bool actual = GetGValue(tip.bits[y*tip.w+x]) > 140;
                        bool expected = GetGValue(reference.bits[y*reference.w+x]) > 140;
                        if (actual != expected)
                            fprintf(stderr, "Tooltip mismatch at %u DPI, tool %d, language %d, pixel %d,%d\n", dpi, tool, lang, x, y);
                        CHECK(actual == expected);
                    }
                }
                release_overlay(&reference);
                release_overlay(&tip);
            }
        }
        const wchar_t *path = L"C:\\Pictures\\An exceptionally long folder\\"
                              L"portrait-of-the-same-filename-but-much-longer-than-its-row-\U0001F30D-1234567890.png";
        pic.tools.tip.detail = path;
        TipLayout wrapped = tip_layout(&pic, TOOL_COUNT, PP_LANG_RU, dp(&pic, 320));
        CHECK(wrapped.rows > 1 && wrapped.width + 2*wrapped.shadow <= dp(&pic, 320));
        const wchar_t *line = wrapped.lines;
        for (int n = 0; n < wrapped.rows; ++n) {
            size_t len = wcslen(line);
            CHECK(len && !IS_HIGH_SURROGATE(line[len - 1]) && !wcsncmp(line, path, len));
            path += len;
            line += len + 1;
        }
        CHECK(!*path);
    }
    release_status_fonts(&pic.bar);
    return 0;
}

static int test_image_actions(void) {
    DWORD pixel = 0xff375b8a;
    Picture pic = {.pixels = (BYTE *)&pixel, .w = 1, .h = 1, .path = L"frame.png",
                   .ruler_level = 1, .bar.dpi = 96};
    ViewerProbe probe = viewer_probe(&pic, (RECT){0,0,1,1}, (POINT){0,0});
    CHECK(probe.valid && probe.pixel == pixel && probe.text == pixel);
    pixel = 0xff998877; // Moving the cursor or advancing a GIF cannot change the sampled color.
    CHECK(probe.pixel == 0xff375b8a);
    CHECK(!viewer_probe(&pic, (RECT){0,0,1,1}, (POINT){1,0}).valid);
    gallery.total = 3;
    gallery.active = gallery.wanted = 1;
    gallery.path = L"folder";
    HMENU menu = image_actions(&pic, probe);
    CHECK(menu && GetMenuItemCount(menu) < 32);
    const UINT actions[] = {CMD_PREVIOUS, CMD_NEXT, TOOL_COPY, CMD_FILE, CMD_PATH, CMD_PASTE, CMD_PIXEL,
                            CMD_TEXT_COLOR, CMD_REVEAL, CMD_RENAME, CMD_RECYCLE, CMD_REFRESH, CMD_HIDE, TOOL_DETAILS};
    for (size_t i = 0; i < ARRAYSIZE(actions); ++i) {
        MENUITEMINFOW item = {.cbSize = sizeof(item), .fMask = MIIM_DATA | MIIM_STATE};
        CHECK(GetMenuItemInfoW(menu, actions[i], FALSE, &item));
        CHECK(item.dwItemData && !(item.fState & MFS_DISABLED));
    }
    CHECK(GetMenuState(menu, CMD_PLAYBACK, MF_BYCOMMAND) == (UINT)-1);
    DestroyMenu(menu);
    pic.gif = &(Gif){.paused = true};
    pic.inspect = (Inspector){.mode = RULER, .valid = true};
    menu = image_actions(&pic, (ViewerProbe){0});
    CHECK(GetMenuState(menu, CMD_PLAYBACK, MF_BYCOMMAND) == 0);
    CHECK(GetMenuState(menu, CMD_PIXEL, MF_BYCOMMAND) == (UINT)-1);
    CHECK(GetMenuState(menu, CMD_COPY_RESULT, MF_BYCOMMAND) == 0);
    CHECK(GetMenuState(menu, CMD_LEAVE_TOOL, MF_BYCOMMAND) == 0);
    CHECK(GetMenuState(menu, CMD_RULER_DOWN, MF_BYCOMMAND) & MF_GRAYED);
    CHECK(GetMenuState(menu, CMD_RULER_UP, MF_BYCOMMAND) == 0);
    DestroyMenu(menu);
    pic.inspect.mode = BROWSE;
    ocr.result = &(OcrJob){.count = 2};
    ocr.anchor.word = 0;
    menu = image_actions(&pic, probe);
    CHECK(GetMenuState(menu, CMD_SELECT_TEXT, MF_BYCOMMAND) == 0);
    CHECK(GetMenuState(menu, CMD_CLEAR_TEXT, MF_BYCOMMAND) == 0);
    CHECK(GetMenuState(menu, CMD_COPY_RESULT, MF_BYCOMMAND) == 0);
    DestroyMenu(menu);
    ocr.result = NULL;
    ocr.anchor.word = -1;
    gallery.total = gallery.active = gallery.wanted = 0;
    gallery.path = NULL;
    return 0;
}

static int test_strip_motion(void) {
    StripMotion m = {0};
    strip_retarget(&m, 1, 0);
    CHECK(m.offset == -1 && m.duration > .1 && m.duration < .2);
    strip_sample(&m, .016);
    CHECK(m.offset > -.92 && m.offset < -.5 && m.velocity > 0);
    double position = 1 + m.offset;
    strip_retarget(&m, 9, .016);
    CHECK(fabs(10 + m.offset - position) < .00001 && m.velocity > 0);
    strip_sample(&m, .032);
    CHECK(10 + m.offset > position + .4); // No slow restart after a burst.
    strip_sample(&m, .092);
    position = 10 + m.offset;
    strip_retarget(&m, -12, .092);
    CHECK(fabs(-2 + m.offset - position) < .00001 && m.velocity < 0);
    for (int frame = 1; frame <= 45; ++frame) {
        double previous = m.offset;
        strip_sample(&m, .092 + frame / 120.);
        CHECK(m.offset >= 0 && m.offset <= previous);
    }
    CHECK(m.duration == 0 && m.offset == 0 && m.velocity == 0);
    strip_retarget(&m, 5000, 2);
    CHECK(m.duration <= .34);
    strip_sample(&m, 2.5);
    CHECK(m.duration == 0 && m.offset == 0);
    return 0;
}

static int test_gallery_edges(void) {
    Picture pic = {.bar.dpi = 96};
    DWORD pixels[] = {0xffbb3388, 0xff2288aa};
    gallery.total = 21;
    gallery.wanted = 10;
    gallery.cache[5] = (Thumbnail){.item = 6, .pixels = (BYTE *)&pixels[0], .w = 1, .h = 1};
    gallery.cache[15] = (Thumbnail){.item = 16, .pixels = (BYTE *)&pixels[1], .w = 1, .h = 1};
    for (UINT dpi = 96; dpi <= 192; dpi += 24) {
        pic.bar.dpi = dpi;
        RECT strip = {0, 0, dp(&pic, 900), dp(&pic, 82)};
        int y = strip.bottom / 2;
        Overlay dst;
        CHECK(test_surface(&dst, strip.right, strip.bottom));
        paint_gallery(dst.dc, strip, &pic);
        CHECK(GetPixel(dst.dc, 1, y) == RGB(187,51,136));
        CHECK(GetPixel(dst.dc, strip.right - 2, y) == RGB(34,136,170));
        CHECK(tile_at(strip, &pic, (POINT){1, y}) == 5);
        CHECK(tile_at(strip, &pic, (POINT){strip.right - 2, y}) == 15);
        CHECK(tile_at(strip, &pic, (POINT){strip.right / 2, 0}) == -1);
        gallery.motion.offset = -.67;
        StripLayout layout = strip_layout(strip, &pic);
        for (int slot = layout.first; slot <= layout.last; ++slot) {
            RECT tile = strip_tile(layout, slot), visible;
            if (!IntersectRect(&visible, &strip, &tile)) continue;
            POINT pt = {(visible.left + visible.right) / 2, y};
            CHECK(tile_at(strip, &pic, pt) == slot);
            RECT hit = gallery_tile_damage(strip, &pic, slot);
            CHECK(PtInRect(&hit, pt));
        }
        gallery.motion = (StripMotion){0};
        release_overlay(&dst);
    }
    memset(gallery.cache, 0, sizeof(gallery.cache));
    bool wrap = viewer_options.wrap;
    viewer_options.wrap = true;
    gallery.total = THUMB_SLOTS + 1;
    gallery.wanted = 0;
    CHECK(gallery_distance(THUMB_SLOTS) == -1 && gallery_distance(-THUMB_SLOTS) == 1);
    gallery_thumb(0)->item = 1;
    gallery_thumb(THUMB_SLOTS)->item = THUMB_SLOTS + 1;
    CHECK(gallery_thumb(0)->item == 1 && gallery_thumb(THUMB_SLOTS)->item == THUMB_SLOTS + 1);
    viewer_options.wrap = wrap;
    memset(gallery.cache, 0, sizeof(gallery.cache));
    gallery.total = 0;
    return 0;
}

// New tiles arrive independently. Repainting one tile and its selection ring
// must produce the same strip as one full paint, including the empty gaps.
static int test_gallery_update(void) {
    Picture pic = {.bar.dpi = 120};
    RECT strip = {0, 9, 1281, 9 + dp(&pic, 82)};
    Overlay actual, expected;
    CHECK(test_surface(&actual, strip.right, strip.bottom));
    CHECK(test_surface(&expected, strip.right, strip.bottom));
    DWORD colors[] = {0xff1273c8, 0xff88e019, 0xffc54538, 0xff194266};
    gallery.total = 3;
    gallery.wanted = 1;
    gallery.hover = 2;
    for (int i = 0; i < 3; ++i) {
        paint_gallery(actual.dc, strip, &pic);
        gallery.cache[i] = (Thumbnail){.item = i + 1, .pixels = (BYTE *)colors, .w = 2, .h = 2};
        RECT tile = gallery_tile_damage(strip, &pic, i);
        CHECK(IntersectClipRect(actual.dc, tile.left, tile.top, tile.right, tile.bottom) > NULLREGION);
        paint_gallery(actual.dc, strip, &pic);
        SelectClipRgn(actual.dc, NULL);
        paint_gallery(expected.dc, strip, &pic);
        CHECK(GdiFlush());
        size_t start = (size_t)strip.top * strip.right;
        CHECK(!memcmp(actual.bits + start, expected.bits + start, (strip.bottom - strip.top) * strip.right * 4));
    }
    memset(gallery.cache, 0, sizeof(gallery.cache));
    gallery.total = gallery.wanted = 0;
    gallery.hover = -1;
    release_overlay(&actual);
    release_overlay(&expected);
    return 0;
}

// Inspect the very first composition, before the message pump, tooltip
// creation or folder worker can make a second paint hide a regression.
static int test_first_frame(void) {
    HWND hwnd = CreateWindowExW(0, L"STATIC", NULL, WS_POPUP, 0, 0, 960, 640,
                                NULL, NULL, GetModuleHandleW(NULL), NULL);
    CHECK(hwnd && !IsWindowVisible(hwnd));
    Picture pic = {.w = 294, .h = 188, .fullscreen = true, .title = L"sample.jpeg", .bar.dpi = 96};
    pic.pixels = malloc(4 * pic.w * pic.h);
    CHECK(pic.pixels);
    memset(pic.pixels, 0x95, 4 * pic.w * pic.h);
    prepare_first_frame(hwnd, &pic, pic.title);
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bitmap = CreateBitmap(960, 640, 1, 32, NULL);
    CHECK(dc && bitmap);
    HGDIOBJ old = SelectObject(dc, bitmap);
    int saved = SaveDC(dc);
    CHECK(!pic.painted && !gallery.total && paint(hwnd, dc, &pic));
    RestoreDC(dc, saved);
    int ink = 0;
    for (int y = 10; y < 36; ++y)
        for (int x = 10; x < 140; ++x)
            if (GetRValue(GetPixel(dc, x, y)) > 120) ++ink;
    CHECK(ink > 50);
    COLORREF badge = GetPixel(dc, 17, 623);
    CHECK(GetBValue(badge) >= GetBValue(native_color(viewer_theme.tile_bottom)) &&
          GetBValue(badge) <= GetBValue(native_color(viewer_theme.tile_top)));
    CHECK(GetBValue(badge) > GetRValue(badge) + 30);
    CHECK(GetPixel(dc, 480, 565) == RGB(149, 149, 149));
    CHECK(GetPixel(dc, 20, 200) == CANVAS);
    // A full paint draws the filmstrip, a drag only draws the viewport.
    // The canvas brush must be identical on both paths.
    RECT area = image_area(hwnd, &pic);
    saved = SaveDC(dc);
    IntersectClipRect(dc, 0, area.top, area.right, area.bottom);
    pic.dx = 15;
    CHECK(paint(hwnd, dc, &pic));
    RestoreDC(dc, saved);
    CHECK(GetPixel(dc, 20, 200) == CANVAS);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    release_status_fonts(&pic.bar);
    free(pic.pixels);
    free(gallery.preview.pixels);
    gallery.preview = (Thumbnail){0};
    DestroyWindow(hwnd);
    return 0;
}

// Exercise the real window procedure with a queued wheel, drag and toolbar
// click. The popup never becomes visible and we deliberately dispatch no
// WM_PAINT or WM_PRINT messages. Each change must reach UpdateLayeredWindow.
static bool dispatch_frame(HWND hwnd) {
    MSG msg;
    if (!PeekMessageW(&msg, hwnd, WM_VIEWER_FRAME, WM_VIEWER_FRAME, PM_REMOVE)) return false;
    DispatchMessageW(&msg);
    return true;
}

static int test_ocr_input(HWND hwnd, Picture *pic, int cx, int cy) {
    OcrJob *job = calloc(1, sizeof(*job));
    CHECK(job);
    job->generation = ocr.generation;
    job->w = pic->w;
    job->h = pic->h;
    job->success = true;
    CHECK(add_word(job, 0, (float[]){30, 45, 80, 65}, L"Hello", 5));
    CHECK(add_word(job, 0, (float[]){95, 45, 150, 65}, L"world", 5));
    CHECK(add_word(job, 1, (float[]){30, 85, 80, 105}, L"\u043c\u0438\u0440", 3));
    CHECK(layout_ocr(job));
    // OCR becoming ready mid-pan must not capture the rest of the gesture.
    LPARAM first = MAKELPARAM(cx - 69, cy - 20), last = MAKELPARAM(cx - 21, cy + 20);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, first);
    InterlockedExchangePointer(&ocr.delivery, job);
    SendMessageW(hwnd, WM_OCR_READY, 0, 0);
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, last);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, last);
    CHECK(pic->dy == 40 && ocr.anchor.word == -1);
    use_tool(hwnd, pic, TOOL_ACTUAL);
    CHECK(dispatch_frame(hwnd));
    RECT area = image_area(hwnd, pic);
    CHECK(word_at(pic, area, (POINT){cx - 12, cy - 20}, false) == -1);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, last);
    CHECK(ocr.pressed.word == 2 && ocr.anchor.word < 0 && !pic->dragging);
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, first);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, first);
    CHECK(ocr.pressed.word < 0 && ocr.anchor.word == 2 && ocr.end.word == 0 && !pic->dx && !pic->dy);
    wchar_t *text = selected_text();
    CHECK(text && !wcscmp(text, L"Hello world\r\n\u043c\u0438\u0440"));
    mock_ctrl = TRUE;
    LPARAM second = MAKELPARAM(cx - 50, cy - 20), fourth = MAKELPARAM(cx - 35, cy - 20);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, fourth);
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, second);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, second);
    SendMessageW(hwnd, WM_KEYDOWN, 'C', 0);
    CHECK(copied && !wcscmp(GlobalLock(copied), L"ell"));
    GlobalUnlock(copied);
    copied = GlobalFree(copied);
    CHECK(dispatch_frame(hwnd));
    DWORD *partial = pic->overlay.bits + (cy - 20) * pic->overlay.w;
    CHECK(partial[cx - 69] == 0xff959595 && partial[cx - 50] != 0xff959595 &&
          partial[cx - 35] != 0xff959595 && partial[cx - 21] == 0xff959595);
    // Clicking an already selected letter clears the highlight immediately.
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, second);
    CHECK(!selected_text() && dispatch_frame(hwnd) && partial[cx - 50] == 0xff959595);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, second);
    CHECK(ocr.pressed.word < 0 && !selected_text());
    // Clearing OCR and moving before presentation must not copy the tint.
    SendMessageW(hwnd, WM_LBUTTONDBLCLK, MK_LBUTTON, second);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, second);
    CHECK(dispatch_frame(hwnd) && partial[cx - 50] != 0xff959595);
    LPARAM gap = MAKELPARAM(cx - 12, cy - 20);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, gap);
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(cx + 8, cy - 20));
    CHECK(pic->dx == 20 && ocr.anchor.word < 0 && dispatch_frame(hwnd));
    CHECK(partial[cx - 30] == 0xff959595);
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, gap);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, gap);
    CHECK(dispatch_frame(hwnd) && !pic->dx && partial[cx - 50] == 0xff959595);
    LPARAM jitter = MAKELPARAM(cx - 49, cy - 19);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, second);
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, jitter);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, jitter);
    CHECK(!selected_text() && !pic->dx && !pic->dy);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, second);
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(IsWindow(hwnd) && ocr.pressed.word < 0 && !selected_text());
    // Once dragging, returning to the start selects just one character.
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, second);
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, fourth);
    CHECK(ocr.anchor.word == 0 && ocr.end.letter == 3);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, second);
    SendMessageW(hwnd, WM_KEYDOWN, 'C', 0);
    CHECK(copied && !wcscmp(GlobalLock(copied), L"e"));
    GlobalUnlock(copied);
    copied = GlobalFree(copied);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, fourth);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(cx - 45, cy + 20));
    SendMessageW(hwnd, WM_KEYDOWN, 'C', 0);
    CHECK(copied && !wcscmp(GlobalLock(copied), L"lo world\r\n\u043c\u0438"));
    GlobalUnlock(copied);
    copied = GlobalFree(copied);
    LPARAM middle = MAKELPARAM(cx + 20, cy - 20);
    SendMessageW(hwnd, WM_LBUTTONDBLCLK, MK_LBUTTON, middle);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, middle);
    SendMessageW(hwnd, WM_KEYDOWN, 'C', 0);
    CHECK(copied && !wcscmp(GlobalLock(copied), L"world"));
    GlobalUnlock(copied);
    copied = GlobalFree(copied);
    SendMessageW(hwnd, WM_KEYDOWN, 'A', 0);
    SendMessageW(hwnd, WM_KEYDOWN, 'C', 0);
    CHECK(copied && !wcscmp(GlobalLock(copied), text));
    GlobalUnlock(copied);
    copied = GlobalFree(copied);
    mock_ctrl = FALSE;
    free(text);
    CHECK(dispatch_frame(hwnd));
    DWORD *row = pic->overlay.bits + (cy - 20) * pic->overlay.w;
    CHECK(row[cx - 45] != 0xff959595 && row[cx - 12] == 0xff959595);
    DWORD sample;
    CHECK(sample_pixel(pic, area, (POINT){cx - 45, cy - 20}, &sample) && sample == 0x95959595);
    use_tool(hwnd, pic, TOOL_ROTATE);
    CHECK(word_at(pic, area, (POINT){cx + 20, cy - 45}, false) == 0);
    CHECK(letter_at(pic, area, (POINT){cx + 20, cy - 50}, false).letter == 1);
    pic->scale = 2.5;
    pic->dx = 20;
    CHECK(word_at(pic, area, (POINT){cx + 70, cy - 112}, false) == 0);
    CHECK(letter_at(pic, area, (POINT){cx + 70, cy - 125}, false).letter == 1);
    use_tool(hwnd, pic, TOOL_ROTATE);
    CHECK(letter_at(pic, area, (POINT){cx + 50, cy + 20}, false).letter == 1);
    use_tool(hwnd, pic, TOOL_ROTATE);
    CHECK(letter_at(pic, area, (POINT){cx - 20, cy + 50}, false).letter == 1);
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(IsWindow(hwnd) && ocr.anchor.word < 0);
    // A result from a skipped gallery item must not publish any words.
    ocr.busy = true;
    OcrJob *skipped = calloc(1, sizeof(*skipped));
    CHECK(skipped);
    skipped->generation = ocr.generation;
    skipped->success = true;
    schedule_ocr(hwnd, pic);
    CHECK(ocr_cancelled(skipped) && !ocr.result);
    InterlockedExchangePointer(&ocr.delivery, skipped);
    SendMessageW(hwnd, WM_OCR_READY, 0, 0);
    CHECK(!ocr.busy && !ocr.result && !ocr.delivery);
    return 0;
}

static int test_inspectors(HWND hwnd, Picture *pic, int cx, int cy) {
    DWORD *pixels = (DWORD *)pic->pixels;
    // A gradient with a weak edge in the middle and strong outer edges.
    for (int y = 0; y < 150; ++y)
        for (int x = 0; x < 200; ++x)
            pixels[y*200+x] = x >= 10 && x < 190 && y >= 10 && y < 140 ?
                0xff000000 | (DWORD)(y << 8) | (DWORD)(x + (x >= 120 ? 8 : 0)) : 0;
    LPARAM center = MAKELPARAM(cx, cy), edge = MAKELPARAM(cx+8, cy);
    POINT wheel = {cx,cy};
    ClientToScreen(hwnd, &wheel);
    LPARAM pos = MAKELPARAM(wheel.x, wheel.y);
    SendMessageW(hwnd, WM_KEYDOWN, 'L', 0);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, center);
    RECT gradient = {10,10,190,140}, faint = {10,10,120,140};
    CHECK(pic->ruler_level == 5 && EqualRect(&pic->inspect.span, &gradient));
    double scale = pic->scale, dx = pic->dx, dy = pic->dy;
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_SHIFT,60), pos);
    CHECK(pic->ruler_level == 5);
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_SHIFT,60), pos);
    CHECK(pic->ruler_level == 6 && EqualRect(&pic->inspect.span, &faint));
    CHECK(pic->inspect.show_sensitivity && dispatch_frame(hwnd));
    CHECK(wcsstr(pic->inspect.result, L"110 px"));
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, center);
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_SHIFT,-120), MAKELPARAM(wheel.x+60,wheel.y));
    CHECK(pic->inspect.locked && pic->inspect.cursor.x == 100);
    CHECK(pic->ruler_level == 5 && EqualRect(&pic->inspect.span, &gradient));
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_SHIFT,2400), pos);
    CHECK(pic->ruler_level == RULER_LEVELS && pic->inspect.span.right-pic->inspect.span.left == 1);
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_SHIFT,-2400), pos);
    CHECK(pic->ruler_level == 1 && EqualRect(&pic->inspect.span, &gradient));
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_SHIFT,480), pos);
    CHECK(pic->scale == scale && pic->dx == dx && pic->dy == dy);
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0,120), pos);
    CHECK(pic->ruler_level == 5 && pic->scale > scale);
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    SendMessageW(hwnd, WM_KEYDOWN, '1', 0);
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_SHIFT,120), pos);
    CHECK(pic->ruler_level == 5 && pic->scale > 1);
    SendMessageW(hwnd, WM_KEYDOWN, '1', 0);
    for (int y = 0; y < 150; ++y)
        for (int x = 0; x < 200; ++x)
            pixels[y*200+x] = x >= 92 && x < 108 && y >= 65 && y < 85 ? 0xffffffff : 0xff000000;
    CHECK(pic->tools.bounds[TOOL_QR].right && pic->tools.bounds[TOOL_PIN].right);
    SendMessageW(hwnd, WM_KEYDOWN, 'L', 0);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, center);
    RECT span = {92,65,108,85};
    CHECK(EqualRect(&pic->inspect.span, &span) && dispatch_frame(hwnd));
    SendMessageW(hwnd, WM_KEYDOWN, VK_ADD, 0);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, center);
    CHECK(EqualRect(&pic->inspect.span, &span));
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, center);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(cx+40, cy));
    CHECK(pic->inspect.locked && EqualRect(&pic->inspect.span, &span));
    SendMessageW(hwnd, WM_KEYDOWN, '1', 0);
    SendMessageW(hwnd, WM_KEYDOWN, 'C', 0);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, center);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, edge);
    CHECK(wcsstr(pic->inspect.result, L"21.00:1") && wcsstr(pic->inspect.result, L"AAA"));
    SendMessageW(hwnd, WM_KEYDOWN, 'A', 0);
    pic->tools.format = COLOR_HEX;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(cx+7, cy));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, edge);
    CHECK(copied && !wcscmp(GlobalLock(copied), L"#808080"));
    GlobalUnlock(copied);
    copied = GlobalFree(copied);
    pixels[35*200+50] = 0xfffafafa;
    CHECK(text_color(pic, (POINT){53,35}) == 0xfffafafa);
    CHECK(contrast_ratio(0x888888, 0x888888) == 1);
    // Version 1 QR for "Picarina", one bit per module, leftmost bit first.
    static const unsigned modules[] = {
        0x1fde7f, 0x104b41, 0x17525d, 0x17585d, 0x175d5d, 0x104a41, 0x1fd57f,
        0x0, 0x91255, 0x1fab07, 0x1fea4f, 0x9bf93, 0x10cced, 0x3c700,
        0x1b927f, 0x84241, 0x555d, 0xbaa5d, 0x17eb5d, 0x9b841, 0x1b6b7f,
    };
    memset(pixels, 0, 4*200*150);
    for (int y = 0; y < 105; ++y)
        for (int x = 0; x < 105; ++x)
            if (modules[y/5] & (1u << (x/5))) pixels[(y+22)*200+x+47] = 0xff000000;
    prepare_pixels(pic, false);
    CHECK(pic->source);
    SendMessageW(hwnd, WM_KEYDOWN, 'Q', 0);
    MSG msg;
    for (int n = 0; n < 300 && qr.busy; ++n) {
        if (PeekMessageW(&msg, hwnd, WM_QR_READY, WM_QR_READY, PM_REMOVE)) DispatchMessageW(&msg);
        else Sleep(10);
    }
    CHECK(qr.value && !wcscmp(qr.value, L"Picarina") && !copied);
    mock_ctrl = TRUE;
    SendMessageW(hwnd, WM_KEYDOWN, 'C', 0);
    mock_ctrl = FALSE;
    CHECK(copied && !wcscmp(GlobalLock(copied), L"Picarina"));
    GlobalUnlock(copied);
    copied = GlobalFree(copied);
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(pic->inspect.mode == BROWSE && !qr.result);
    SendMessageW(hwnd, WM_KEYDOWN, 'P', 0);
    CHECK(pic->pin.active && (GetWindowLongW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST));
    RECT original_size, bigger;
    GetClientRect(hwnd, &original_size);
    CHECK(original_size.right == 200 && original_size.bottom == 150);
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_CONTROL,-120), 0);
    BYTE alpha;
    CHECK(GetLayeredWindowAttributes(hwnd, NULL, &alpha, NULL) && alpha == 242);
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0,120), 0);
    GetClientRect(hwnd, &bigger);
    CHECK(bigger.right > original_size.right && bigger.right*3 == bigger.bottom*4);
    SendMessageW(hwnd, WM_KEYDOWN, 'P', 0);
    CHECK(!pic->pin.active && pic->fullscreen && !(GetWindowLongW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST));
    CHECK(dispatch_frame(hwnd) && pic->overlay.bits);
    return 0;
}

static int test_copy_picture(HWND hwnd) {
    DWORD original[] = {0x00112233u, 0x80445566u, 0xffabcdefu, 0xff000000u, 0x30102030u, 0x00abcdefu};
    DWORD shown[ARRAYSIZE(original)];
    memcpy(shown, original, sizeof(shown));
    Picture image = {.w = 3, .h = 2, .pixels = (BYTE *)shown, .bar.dpi = 96,
                     .scale = 4, .dx = 20, .dy = 10};
    CHECK(prepare_pixels(&image, false) && image.bar.transparent);
    CHECK(memcmp(shown, original, sizeof(shown)));
    use_tool(hwnd, &image, TOOL_COPY);
    CHECK(copied_dib && copied_png && !copied);
    BITMAPV5HEADER *dib = GlobalLock(copied_dib);
    CHECK(dib && dib->bV5Width == 3 && dib->bV5Height == -2 && dib->bV5AlphaMask == 0xff000000u);
    CHECK(!memcmp(dib + 1, original, sizeof(original)));
    GlobalUnlock(copied_dib);
    copied_dib = GlobalFree(copied_dib);
    CHECK(!memcmp(GlobalLock(copied_png), "\x89PNG\r\n\x1a\n", 8));
    GlobalUnlock(copied_png);
    copied_png = GlobalFree(copied_png);
    free(image.source);
    return 0;
}

// Exercise Explorer order and the two-entry decode cache without opening
// Explorer, changing its sorting, or touching any user files.
static int test_shell_order_and_preload(void) {
    IWICImagingFactory *factory = open_imaging();
    CHECK(factory);
    const wchar_t *names[] = {L"assets\\app-32.png", L"assets\\app-64.png", L"assets\\app-128.png"};
    wchar_t paths[3][MAX_PATH];
    PIDLIST_ABSOLUTE ids[3] = {0};
    GalleryFile files[3] = {0};
    for (int i = 0; i < 3; ++i) {
        CHECK(GetFullPathNameW(names[i], MAX_PATH, paths[i], NULL));
        CHECK(SUCCEEDED(SHParseDisplayName(paths[i], NULL, &ids[i], 0, NULL)));
        WIN32_FILE_ATTRIBUTE_DATA attrs;
        CHECK(GetFileAttributesExW(paths[i], GetFileExInfoStandard, &attrs));
        files[i] = (GalleryFile){.path = paths[i], .rank = INT_MAX, .size = attrs.nFileSizeLow,
                                 .created = attrs.ftCreationTime, .modified = attrs.ftLastWriteTime};
    }
    IShellItemArray *items = NULL;
    CHECK(SUCCEEDED(SHCreateShellItemArrayFromIDLists(3, (PCIDLIST_ABSOLUTE *)ids, &items)));
    FolderScan scan = {.files = files, .count = 3};
    qsort(files, 3, sizeof(*files), compare_paths);
    CHECK(rank_shell_items(&scan, items, 3) == 3);
    qsort(files, 3, sizeof(*files), compare_files);
    for (int i = 0; i < 3; ++i) {
        CHECK(!wcscmp(files[i].path, paths[i]));
        CoTaskMemFree(ids[i]);
    }
    IShellItemArray_Release(items);
    gallery.files = files;
    gallery.count = 3;
    clear_neighbors();
    warm_neighbors(factory, 1);
    Picture image = {0};
    CHECK(take_neighbor(2, &image) && image.w == 128);
    dispose_image(&image);
    CHECK(!take_neighbor(2, &image));
    CHECK(take_neighbor(0, &image) && image.w == 32);
    dispose_image(&image);
    clear_neighbors();
    gallery.files = NULL;
    gallery.count = 0;
    close_imaging(factory);
    return 0;
}

static int test_open_inputs(HWND hwnd, Picture *pic) {
    CHECK(pp_win_gallery_init());
    gallery.hwnd = hwnd;
    const wchar_t drop_name[] = L"C:\\Picarina-test\\a.png\0";
    HGLOBAL data = GlobalAlloc(GHND, sizeof(DROPFILES) + sizeof(drop_name));
    DROPFILES *drop = data ? GlobalLock(data) : NULL;
    CHECK(drop);
    drop->pFiles = sizeof(*drop);
    drop->fWide = TRUE;
    memcpy(drop + 1, drop_name, sizeof(drop_name));
    GlobalUnlock(data);
    SendMessageW(hwnd, WM_DROPFILES, (WPARAM)data, 0);
    FolderScan *scan = InterlockedExchangePointer(&gallery.pending, NULL);
    CHECK(scan && scan->mode == OPEN_PATH && !wcscmp(scan->path, drop_name));
    free_scan(scan);
    mock_ctrl = TRUE;
    SendMessageW(hwnd, WM_KEYDOWN, 'V', 0);
    mock_ctrl = FALSE;
    BYTE path[256];
    CHECK(gallery.pending && ((FolderScan *)gallery.pending)->mode == PASTE_PIXELS);
    CHECK(pp_win_gallery_next(path, sizeof(path)) == INT_MAX);
    BYTE rgba[] = {255, 0, 0, 255, 0, 255, 0, 255};
    pic->owned = true;
    pp_win_gallery_supply(rgba, sizeof(rgba), 2, 1, (const BYTE *)"PNG", 3);
    CHECK(!pic->path && !gallery.total && !gallery.path && pic->w == 2 && pic->h == 1);
    CHECK(source_pixel(pic, 0, 0) == 0xffff0000 && source_pixel(pic, 1, 0) == 0xff00ff00);
    CHECK(!wcscmp(pic->title, tr_viewer_file_clipboard(pp_ui_lang())));
    CHECK(valid_leaf(L"Photo 2.png") && !valid_leaf(L"..\\x.png") && !valid_leaf(L"x:stream"));
    CHECK(!valid_leaf(L"image.") && !valid_leaf(L"image "));
    return 0;
}

static int test_overlay_input(void) {
    wchar_t name[64];
    swprintf(name, ARRAYSIZE(name), L"PicarinaOverlayTest-%lu", GetCurrentProcessId());
    HDESK previous = GetThreadDesktop(GetCurrentThreadId());
    HDESK isolated = CreateDesktopW(name, NULL, NULL, 0, GENERIC_ALL, NULL);
    CHECK(isolated && SetThreadDesktop(isolated));
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSW cls = {.lpfnWndProc = viewer_proc, .hInstance = instance,
                     .lpszClassName = L"PicarinaOverlayTest"};
    CHECK(RegisterClassW(&cls));
    Picture pic = {.w = 200, .h = 150, .fullscreen = true, .title = L"test.png", .bar.dpi = 96};
    pic.pixels = malloc(4 * pic.w * pic.h);
    CHECK(pic.pixels);
    memset(pic.pixels, 0x95, 4 * pic.w * pic.h);
    HWND hwnd = CreateWindowExW(WS_EX_LAYERED, cls.lpszClassName, NULL, WS_POPUP,
        0, 0, 960, 640, NULL, NULL, instance, &pic);
    CHECK(hwnd && !IsWindowVisible(hwnd));
    prepare_first_frame(hwnd, &pic, pic.title);
    viewer_redraw(hwnd, &pic, NULL);
    CHECK(dispatch_frame(hwnd) && pic.painted);
    SendMessageW(hwnd, WM_MOUSELEAVE, 0, 0);
    CHECK(!dispatch_frame(hwnd));
    RECT area = image_area(hwnd, &pic);
    int cx = area.right / 2, cy = (area.top + area.bottom) / 2;
    DWORD *row = pic.overlay.bits + cy * pic.overlay.w;
    CHECK(row[cx - 110] == 0xD0000000u && row[cx] == 0xFF959595u);
    // These sentinels would disappear even on a pixel-identical repaint.
    DWORD *tile = pic.overlay.bits + 565 * pic.overlay.w + 480;
    DWORD *metadata = pic.overlay.bits + 623 * pic.overlay.w + 17;
    *tile = *metadata = 0xFF010203u;
    POINT point = {cx, cy};
    ClientToScreen(hwnd, &point);
    CHECK(PostMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(point.x, point.y)));
    MSG msg;
    CHECK(PeekMessageW(&msg, hwnd, WM_MOUSEWHEEL, WM_MOUSEWHEEL, PM_REMOVE));
    DispatchMessageW(&msg);
    CHECK(dispatch_frame(hwnd) && row[cx - 110] == 0xFF959595u);
    CHECK(*tile == 0xFF010203u && *metadata == 0xFF010203u);
    row[5] = 0xFF010203u;
    row[cx] = 0xFF112233u;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(cx, cy));
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(cx + 80, cy));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(cx + 80, cy));
    CHECK(dispatch_frame(hwnd) && row[cx - 110] == 0xD0000000u && row[cx + 185] == 0xFF959595u);
    CHECK(row[5] == 0xFF010203u && row[cx + 80] == 0xFF112233u);
    row[5] = 0xD0000000u;
    row[cx + 80] = 0xFF959595u;
    CHECK(*tile == 0xFF010203u && *metadata == 0xFF010203u);
    RECT button = pic.tools.bounds[TOOL_ACTUAL];
    LPARAM pos = MAKELPARAM(button.left + 3, button.top + 3);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, pos);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, pos);
    CHECK(dispatch_frame(hwnd) && pic.scale == 1 && row[cx + 185] == 0xD0000000u);
    CHECK(*tile == 0xFF010203u && *metadata == 0xFF010203u);
    CHECK(test_copy_picture(hwnd) == 0);
    mock_ctrl = mock_shift = TRUE;
    SendMessageW(hwnd, WM_KEYDOWN, 'C', 0);
    mock_ctrl = mock_shift = FALSE;
    CHECK(copied_dib && !copied);
    copied_dib = GlobalFree(copied_dib);
    SendMessageW(hwnd, WM_KEYDOWN, 'M', 0);
    CHECK(pic.details_open && dispatch_frame(hwnd));
    RECT panel = details_box(hwnd, &pic);
    CHECK(panel.left == 660 && panel.right == 960 && details.count >= 2);
    CHECK((row[860] >> 24) == 255);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(710, panel.top + 74));
    CHECK(copied && !wcscmp(GlobalLock(copied), L"test.png"));
    GlobalUnlock(copied);
    copied = GlobalFree(copied);
    RECT copy = pic.tools.bounds[TOOL_COPY];
    CHECK(!IsRectEmpty(&copy));
    LPARAM hover = MAKELPARAM(copy.left + 4, copy.top + 4);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, hover);
    CHECK(pic.tools.tip.target == TOOL_COPY && pic.tools.tip.due && !pic.tools.tip.visible);
    ULONGLONG due = pic.tools.tip.due;
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, hover);
    CHECK(pic.tools.tip.due == due);
    // Exercise the real window on this private desktop. The test owner
    // stays hidden, so invoke the presentation step after the hover delay.
    HWND active = GetActiveWindow();
    CHECK(show_tip(hwnd, &pic));
    pic.tools.tip.visible = true;
    HWND tip = pic.tools.tip.window;
    DWORD style = WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_LAYERED;
    CHECK(tip && GetWindow(tip, GW_OWNER) == hwnd && GetActiveWindow() == active);
    CHECK((GetWindowLongW(tip, GWL_EXSTYLE) & style) == style);
    CHECK(IsWindowVisible(tip));
    SendMessageW(hwnd, WM_CANCELMODE, 0, 0);
    CHECK(!pic.tools.tip.target && !pic.tools.tip.due);
    SendMessageW(hwnd, WM_TIMER, tip_timer, 0);
    CHECK(!IsWindowVisible(tip));
    wcscpy_s(details.rows[0].value, ARRAYSIZE(details.rows[0].value),
             L"The long file name should still be readable when clipped by a narrow details panel.png");
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(710, panel.top + 74));
    CHECK(details.hot == 0 && pic.tools.tip.detail == details.rows[0].value);
    CHECK(pic.tools.tip.target == TOOL_COUNT && pic.tools.tip.due);
    SendMessageW(hwnd, WM_MOUSELEAVE, 0, 0);
    CHECK(details.hot == DETAILS_NONE && !pic.tools.tip.detail && !pic.tools.tip.target && !pic.tools.tip.due);
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(!pic.details_open && dispatch_frame(hwnd) && IsWindow(hwnd));
    CHECK(test_ocr_input(hwnd, &pic, cx, cy) == 0);
    use_tool(hwnd, &pic, TOOL_ROTATE);
    CHECK(test_inspectors(hwnd, &pic, cx, cy) == 0);
    CHECK(test_open_inputs(hwnd, &pic) == 0);
    CHECK(!IsWindowVisible(hwnd));
    free(pic.source);
    DestroyWindow(hwnd);
    CHECK(!IsWindow(tip));
    pp_win_gallery_close();
    UnregisterClassW(cls.lpszClassName, instance);
    CHECK(SetThreadDesktop(previous));
    CloseDesktop(isolated);
    free(gallery.preview.pixels);
    free(pic.pixels);
    return 0;
}

static int test_viewer_localization(void) {
    int32_t prev = pp_ui_lang() == PP_LANG_RU ? 1 : 0;
    CHECK(pp_win_set_ui_lang(0));
    CHECK(pp_ui_lang() == PP_LANG_EN);

    // Distinct multi-argument formatting checks in EN and RU.
    wchar_t buf[128];
    CHECK(tr_viewer_status_dimensions_px(PP_LANG_EN, L"1080", L"1920", buf, ARRAYSIZE(buf)) > 0);
    CHECK(!wcscmp(buf, L"1920 \u00d7 1080 px"));
    CHECK(tr_viewer_status_dimensions_px(PP_LANG_RU, L"1080", L"1920", buf, ARRAYSIZE(buf)) > 0);
    CHECK(!wcscmp(buf, L"1920 \u00d7 1080 \u043f\u0438\u043a\u0441."));
    CHECK(tr_viewer_inspect_pill_size(PP_LANG_RU, L"480", L"640", buf, ARRAYSIZE(buf)) > 0);
    CHECK(!wcscmp(buf, L"640 x 480 \u043f\u0438\u043a\u0441."));
    CHECK(tr_viewer_inspect_sensitivity(PP_LANG_EN, L"5", L"10", buf, ARRAYSIZE(buf)) > 0);
    CHECK(!wcscmp(buf, L"Sensitivity 5/10"));
    CHECK(tr_viewer_inspect_sensitivity(PP_LANG_RU, L"5", L"10", buf, ARRAYSIZE(buf)) > 0);
    CHECK(!wcscmp(buf, L"\u0427\u0443\u0432\u0441\u0442\u0432\u0438\u0442\u0435\u043b\u044c\u043d\u043e\u0441\u0442\u044c 5/10"));
    CHECK(tr_viewer_inspect_qr_copy_of(PP_LANG_RU, L"2", L"5", buf, ARRAYSIZE(buf)) > 0);
    CHECK(!wcscmp(buf, L"\u041a\u043e\u043f\u0438\u0440\u043e\u0432\u0430\u0442\u044c QR 2 \u0438\u0437 5"));
    CHECK(tr_viewer_pin_opacity(PP_LANG_EN, L"80", buf, ARRAYSIZE(buf)) > 0);
    CHECK(!wcscmp(buf, L"Opacity 80%"));
    CHECK(tr_viewer_pin_opacity(PP_LANG_RU, L"80", buf, ARRAYSIZE(buf)) > 0);
    CHECK(!wcscmp(buf, L"\u041d\u0435\u043f\u0440\u043e\u0437\u0440\u0430\u0447\u043d\u043e\u0441\u0442\u044c 80%"));
    CHECK(tr_viewer_status_size_mb(PP_LANG_RU, L"2.5", buf, ARRAYSIZE(buf)) > 0);
    CHECK(!wcscmp(buf, L"2.5 \u041c\u0411"));

    // All toolbar tooltips exist and differ between EN and RU.
    for (Tool t = TOOL_OUT; t < TOOL_COUNT; ++t) {
        const wchar_t *en = tool_name(t, PP_LANG_EN);
        const wchar_t *ru = tool_name(t, PP_LANG_RU);
        CHECK(en && *en && ru && *ru && wcscmp(en, ru) != 0);
    }

    // Menu shortcut helper preserves shortcut suffix across languages.
    HMENU menu = CreatePopupMenu();
    CHECK(menu);
    append_menu_shortcut(menu, MF_STRING, 1, tr_viewer_pin_unpin(PP_LANG_RU), L"P", icon_pin_fill);
    append_menu_shortcut(menu, MF_STRING, 2, tr_viewer_pin_save_as(PP_LANG_RU), L"Ctrl+S", icon_menu_save);
    wchar_t item[128] = {0};
    CHECK(GetMenuStringW(menu, 1, item, ARRAYSIZE(item), MF_BYCOMMAND) > 0);
    CHECK(!wcscmp(item, L"\u041e\u0442\u043a\u0440\u0435\u043f\u0438\u0442\u044c\tP"));
    CHECK(GetMenuStringW(menu, 2, item, ARRAYSIZE(item), MF_BYCOMMAND) > 0);
    CHECK(!wcscmp(item, L"\u0421\u043e\u0445\u0440\u0430\u043d\u0438\u0442\u044c \u043a\u0430\u043a...\tCtrl+S"));
    DestroyMenu(menu);

    // Exercise read_stats, update_dimensions, sample_prompt and full toolbar layout in RU.
    CHECK(pp_win_set_ui_lang(1));
    CHECK(pp_ui_lang() == PP_LANG_RU);
    Picture pic = {.w = 640, .h = 480, .bar.dpi = 96, .ruler_level = 5};
    read_stats(&pic, L"nonexistent-viewer-test.png", L"photo.png");
    CHECK(!wcscmp(pic.bar.dimensions, L"640 \u00d7 480 \u043f\u0438\u043a\u0441."));
    CHECK(!wcscmp(pic.bar.format, L"PNG"));
    CHECK(!wcscmp(sample_prompt(&pic), tr_viewer_toolbar_hover_over_image(PP_LANG_RU)));
    pic.inspect.mode = RULER;
    pic.inspect.span = (RECT){10, 20, 120, 150};
    pic.inspect.valid = true;
    CHECK(!wcscmp(sample_prompt(&pic), tr_viewer_toolbar_click_to_copy(PP_LANG_RU)));
    update_dimensions(&pic.inspect);
    CHECK(!wcscmp(pic.inspect.result, L"\u0428\u0438\u0440\u0438\u043d\u0430 110 \u043f\u0438\u043a\u0441.      \u0412\u044b\u0441\u043e\u0442\u0430 130 \u043f\u0438\u043a\u0441."));

    // Verify Russian toolbar layout across all widths and DPIs.
    CHECK(test_toolbar_layout() == 0);

    // Verify offscreen inspector rendering across all modes and DPIs in RU.
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bmp = CreateBitmap(960, 160, 1, 32, NULL);
    CHECK(dc && bmp);
    HGDIOBJ old = SelectObject(dc, bmp);
    const UINT dpis[] = {96, 144, 192};
    const InspectMode modes[] = {PICK_PIXEL, PICK_TEXT, PICK_MEAN, CONTRAST, RULER, SCAN_QR};
    for (unsigned d = 0; d < ARRAYSIZE(dpis); ++d) {
        status_dpi(&pic.bar, dpis[d]);
        for (unsigned m = 0; m < ARRAYSIZE(modes); ++m) {
            pic.inspect.mode = modes[m];
            paint_inspector(dc, (RECT){0, 0, dp(&pic, 370), dp(&pic, 82)}, &pic);
            paint_inspector(dc, (RECT){0, 0, dp(&pic, 960), dp(&pic, 82)}, &pic);
        }
    }
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    release_status_fonts(&pic.bar);

    CHECK(pp_win_set_ui_lang(prev));
    return 0;
}

int32_t pp_win_viewer_tests(int32_t gpu_only) {
    if (gpu_only) return test_panel_pixels();
    CHECK(test_compact_pixels() == 0);
    CHECK(test_scaled_pixels() == 0);
    pp_win_viewer_theme(theme, ARRAYSIZE(theme), (const uint8_t *)"assets\\fonts", 12);
#ifdef PP_CHROME_ATLAS
    viewer_active = true;
    prepare_viewer_controls();
    viewer_active = false;
#endif
    CHECK(test_panel_pixels() == 0);
    CHECK(test_toolbar_layout() == 0);
    CHECK(test_details_layout() == 0);
    CHECK(test_sample_update() == 0);
    CHECK(test_tooltips() == 0);
    CHECK(test_image_actions() == 0);
    CHECK(test_strip_motion() == 0);
    CHECK(test_gallery_edges() == 0);
    CHECK(test_gallery_update() == 0);
    CHECK(test_viewer_localization() == 0);
    OcrWord joined = {.text = L"e\u0301\U0001F600x", .text_len = 5};
    OcrCut cuts[6] = {0};
    OcrLayoutScratch scratch = {0};
    layout_word(&(OcrJob){0}, &joined, NULL, cuts, &scratch);
    CHECK(joined.letters == 3 && joined.cuts[1].offset == 2 && joined.cuts[2].offset == 4);
    free(scratch.heap);
    CHECK(test_first_frame() == 0);
    wchar_t value[64];
    const wchar_t *expected[] = {
        L"#FF0080", L"#FF008080", L"rgb(255, 0, 128)",
        L"rgba(255, 0, 128, 0.502)", L"hsl(330, 100%, 50%)", L"oklch(64.53% 0.2603 2.47)"
    };
    for (unsigned i = 0; i < COLOR_COUNT; ++i) {
        color_text(0x80FF0080, i, value);
        if (wcscmp(value, expected[i])) fwprintf(stderr, L"Got %ls\n", value);
        CHECK(!wcscmp(value, expected[i]));
    }
    color_text(0xff808080, COLOR_HSL, value);
    CHECK(!wcscmp(value, L"hsl(0, 0%, 50%)"));

    BYTE rgba[] = {255, 0, 128, 128, 0, 255, 0, 255};
    Picture pic = {.w = 2, .h = 1, .pixels = rgba, .scale = 10};
    prepare_pixels(&pic, true);
    CHECK(pic.source && pic.pixels[2] != 255);
    RECT area = {0, 40, 100, 140};
    DWORD pixel;
    CHECK(!sample_pixel(&pic, area, (POINT){39, 90}, &pixel));
    CHECK(sample_pixel(&pic, area, (POINT){49, 90}, &pixel) && pixel == 0x80FF0080);
    CHECK(sample_pixel(&pic, area, (POINT){50, 90}, &pixel) && pixel == 0xFF00FF00);
    CHECK(!sample_pixel(&pic, area, (POINT){60, 90}, &pixel));
    free(pic.source);

    wchar_t key[100];
    swprintf(key, ARRAYSIZE(key), L"Software\\PicarinaViewerTest-%lu", GetCurrentProcessId());
    HKEY root;
    DWORD created;
    CHECK(!RegCreateKeyExW(HKEY_CURRENT_USER, key, 0, NULL, REG_OPTION_NON_VOLATILE,
                            KEY_ALL_ACCESS, NULL, &root, &created));
    CHECK(created == REG_CREATED_NEW_KEY);
    CHECK(read_color_format(root) == COLOR_HEX);
    CHECK(save_color_format(root, COLOR_HSL) && read_color_format(root) == COLOR_HSL);
    CHECK(save_color_format(root, 200) && read_color_format(root) == COLOR_HEX);
    RegCloseKey(root);
    CHECK(!RegDeleteTreeW(HKEY_CURRENT_USER, key));
    CHECK(test_shell_order_and_preload() == 0);
    CHECK(test_overlay_input() == 0);
    puts("Viewer colors, pin, ruler, QR, OCR, shell order, preload, drop and paste passed");
    return 0;
}

