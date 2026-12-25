// Included by viewer.c. SVG masks come from mingcute_icon, see assets/viewer/LICENSE.
#include "viewer_icons.h"

enum { COLOR_HEX, COLOR_HEXA, COLOR_RGB, COLOR_RGBA, COLOR_HSL, COLOR_OKLCH, COLOR_COUNT };
static const wchar_t *const color_names[] = {L"HEX", L"HEXA", L"RGB", L"RGBA", L"HSL", L"OKLCH"};
static const wchar_t color_key[] = L"Software\\Picarina\\Viewer";
static const UINT_PTR notice_timer = 1;

static DWORD read_color_format(HKEY root) {
    DWORD value, bytes = sizeof(value);
    if (RegGetValueW(root, color_key, L"ColorFormat", RRF_RT_REG_DWORD, NULL, &value, &bytes)
        || value >= COLOR_COUNT) return COLOR_HEX;
    return value;
}

static bool save_color_format(HKEY root, DWORD format) {
    return !RegSetKeyValueW(root, color_key, L"ColorFormat", REG_DWORD, &format, sizeof(format));
}

static void color_text(DWORD bgra, DWORD format, wchar_t out[64]) {
    unsigned r = (bgra >> 16) & 255, g = (bgra >> 8) & 255, b = bgra & 255, a = bgra >> 24;
    switch (format) {
    case COLOR_OKLCH: format_oklch(bgra, out); break;
    case COLOR_HEXA: swprintf(out, 64, L"#%02X%02X%02X%02X", r, g, b, a); break;
    case COLOR_RGB: swprintf(out, 64, L"rgb(%u, %u, %u)", r, g, b); break;
    case COLOR_RGBA: swprintf(out, 64, L"rgba(%u, %u, %u, %.3f)", r, g, b, a / 255.0); break;
    case COLOR_HSL: {
        double high = fmax(r, fmax(g, b)), low = fmin(r, fmin(g, b));
        double delta = high - low, light = (high + low) / 510, hue = 0, sat = 0;
        if (delta > 0) {
            sat = delta / (255 - fabs(high + low - 255));
            if (high == r) hue = ((double)g - b) / delta;
            else if (high == g) hue = 2 + ((double)b - r) / delta;
            else hue = 4 + ((double)r - g) / delta;
        }
        swprintf(out, 64, L"hsl(%d, %.0f%%, %.0f%%)", ((int)round(hue * 60) + 360) % 360,
                 sat * 100, light * 100);
        break;
    }
    default: swprintf(out, 64, L"#%02X%02X%02X", r, g, b);
    }
}

static void redraw_toolbar(HWND hwnd, Picture *pic) {
    RECT r = image_area(hwnd, pic);
    r.bottom = r.top;
    r.top = 0;
    viewer_redraw(hwnd, pic, &r);
}

// Read the decoded image, never a screen pixel or the dark canvas underneath it.
static bool image_point(const Picture *pic, RECT area, POINT point, POINT *source) {
    if (!PtInRect(&area, point)) return false;
    Span x, y;
    image_spans(pic, area, &x, &y);
    int u = point.x - x.pos, v = point.y - y.pos;
    if (u < 0 || v < 0 || u >= x.length || v >= y.length) return false;
    UINT col = x.first + (UINT)(((uint64_t)u * 2 + 1) * x.count / (2 * x.length));
    UINT row = y.first + (UINT)(((uint64_t)v * 2 + 1) * y.count / (2 * y.length));
    if (col >= pic->w || row >= pic->h) return false;
    *source = (POINT){col, row};
    return true;
}

static bool sample_pixel(const Picture *pic, RECT area, POINT point, DWORD *bgra) {
    POINT p;
    if (!image_point(pic, area, point, &p)) return false;
    *bgra = source_pixel(pic, p.x, p.y);
    if (pic->inspect.mode == PICK_TEXT) *bgra = text_color(pic, p);
    return true;
}

static bool sample_at(HWND hwnd, Picture *pic, POINT point) {
    if (pic->inspect.mode == PICK_MEAN || pic->pin.active) return false;
    DWORD value;
    if (!sample_pixel(pic, image_area(hwnd, pic), point, &value)) return false;
    Toolbar *t = &pic->tools;
    if (!t->sampled || t->bgra != value) {
        t->bgra = value;
        t->sampled = true;
        t->notice = NULL;
        viewer_redraw(hwnd, pic, &t->bounds[TOOL_SAMPLE]);
    }
    return true;
}

static void toolbar_notice(HWND hwnd, Picture *pic, const wchar_t *text) {
    pic->tools.notice = text;
    SetTimer(hwnd, notice_timer, 950, NULL);
    redraw_toolbar(hwnd, pic);
}

static void copy_text(HWND hwnd, Picture *pic, const wchar_t *value) {
    size_t bytes = (wcslen(value) + 1) * sizeof(wchar_t);
    HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, bytes);
    void *dst = data ? GlobalLock(data) : NULL;
    bool ok = false;
    if (dst) {
        memcpy(dst, value, bytes);
        GlobalUnlock(data);
        if (OpenClipboard(hwnd)) {
            ok = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data);
            CloseClipboard();
        }
    }
    if (!ok && data) GlobalFree(data);
    toolbar_notice(hwnd, pic, ok ? L"Copied" : L"Clipboard unavailable");
}

static void copy_sample(HWND hwnd, Picture *pic) {
    if (!pic->tools.sampled) return;
    wchar_t value[64];
    color_text(pic->tools.bgra, pic->tools.format, value);
    copy_text(hwnd, pic, value);
}

static void toolbar_layout(HWND hwnd, Picture *pic);

static void choose_color_format(HWND hwnd, Picture *pic) {
    Toolbar *t = &pic->tools;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    for (UINT i = 0; i < COLOR_COUNT; ++i) AppendMenuW(menu, MF_STRING, i + 1, color_names[i]);
    CheckMenuRadioItem(menu, 1, COLOR_COUNT, t->format + 1, MF_BYCOMMAND);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    const wchar_t *choices[] = {L"Pixel\tI", L"Text color\tT", L"Average area\tA", L"Contrast (WCAG)\tC"};
    for (int i = 0; i < 4; ++i)
        AppendMenuW(menu, MF_STRING | (pic->inspect.mode == (InspectMode)(PICK_PIXEL + i) ? MF_CHECKED : 0),
                    100 + i, choices[i]);
    if (IsRectEmpty(&t->bounds[TOOL_QR])) {
        AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        AppendMenuW(menu, MF_STRING, 110, L"Pin on top\tP");
        AppendMenuW(menu, MF_STRING, 111, L"Measure gaps\tL");
        AppendMenuW(menu, MF_STRING, 112, L"Read QR codes\tQ");
    }
    RECT box = t->bounds[TOOL_FORMAT];
    POINT p = {box.right, box.bottom};
    ClientToScreen(hwnd, &p);
    UINT id = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_NONOTIFY,
                               p.x, p.y, hwnd, NULL);
    DestroyMenu(menu);
    if (id == 110) { toggle_pin(hwnd, pic); return; }
    if (id == 111) inspect_mode(hwnd, pic, RULER);
    if (id == 112) inspect_mode(hwnd, pic, SCAN_QR);
    if (id >= 100 && id < 104) inspect_mode(hwnd, pic, PICK_PIXEL + id - 100);
    if (id && id <= COLOR_COUNT) {
        t->format = id - 1;
        t->notice = NULL;
        toolbar_layout(hwnd, pic);
        if (pic->inspect.mode == PICK_MEAN && pic->inspect.valid && t->sampled) {
            color_text(t->bgra, t->format, pic->inspect.result);
            viewer_redraw(hwnd, pic, NULL);
        }
        if (!save_color_format(HKEY_CURRENT_USER, t->format))
            toolbar_notice(hwnd, pic, L"Format not saved");
    }
    redraw_toolbar(hwnd, pic);
}

static void rotate_pixels(BYTE *pixels, BYTE *buffer, UINT w, UINT h) {
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x)
            memcpy(buffer + 4 * (x * h + h - 1 - y), pixels + 4 * (y * w + x), 4);
    memcpy(pixels, buffer, 4 * w * h);
}

static void use_tool(HWND hwnd, Picture *pic, Tool tool) {
    if (!pic->pixels) return;
    RECT area = image_area(hwnd, pic);
    POINT center = {area.right / 2, (area.top + area.bottom) / 2};
    switch (tool) {
    case TOOL_IN:
    case TOOL_OUT:
        zoom_at(pic, area, center, tool == TOOL_IN ? WHEEL_DELTA : -WHEEL_DELTA);
        break;
    case TOOL_PIN: toggle_pin(hwnd, pic); return;
    case TOOL_RULER: inspect_mode(hwnd, pic, RULER); return;
    case TOOL_QR: inspect_mode(hwnd, pic, SCAN_QR); return;
    case TOOL_ROTATE: {
        if (pic->inspect.mode) inspect_mode(hwnd, pic, BROWSE);
        BYTE *temp = malloc(4 * pic->w * pic->h);
        if (!temp) { toolbar_notice(hwnd, pic, L"Not enough memory"); return; }
        rotate_pixels(pic->pixels, temp, pic->w, pic->h);
        if (pic->source) rotate_pixels(pic->source, temp, pic->w, pic->h);
        free(temp);
        UINT old_w = pic->w;
        pic->w = pic->h;
        pic->h = old_w;
        rotate_gif(pic);
        rotate_ocr(hwnd, pic);
        pic->tools.sampled = false;
        redraw_toolbar(hwnd, pic);
        pic->scale = pic->dx = pic->dy = 0;
        break;
    }
    case TOOL_ACTUAL:
    case TOOL_FIT:
        pic->scale = tool == TOOL_ACTUAL ? 1 : 0;
        pic->dx = pic->dy = 0;
        break;
    case TOOL_PICK:
        inspect_mode(hwnd, pic, pic->inspect.mode >= PICK_PIXEL && pic->inspect.mode <= CONTRAST
                     ? BROWSE : PICK_PIXEL);
        return;
    case TOOL_SAMPLE: copy_sample(hwnd, pic); return;
    case TOOL_FORMAT: choose_color_format(hwnd, pic); return;
    case TOOL_SCREEN: toggle_screen(hwnd, pic); return;
    case TOOL_CLOSE: DestroyWindow(hwnd); return;
    default: return;
    }
    POINT point;
    if (GetCursorPos(&point) && ScreenToClient(hwnd, &point)) {
        sample_at(hwnd, pic, point);
        inspect_hover(hwnd, pic, point);
        if (PtInRect(&area, point) && !GetCapture() && GetForegroundWindow() == hwnd)
            SendMessageW(hwnd, WM_SETCURSOR, (WPARAM)hwnd, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
    }
    redraw_transform(hwnd, pic);
}

static int dp(const Picture *pic, int n) { return MulDiv(n, pic->bar.dpi, 96); }

static void toolbar_layout(HWND hwnd, Picture *pic) {
    Toolbar *t = &pic->tools;
    RECT area = image_area(hwnd, pic);
    int pad = dp(pic, 10), y = dp(pic, 6), bottom = area.top - y;
    int right = area.right - pad;
    SetRectEmpty(&t->bounds[TOOL_CLOSE]);
    if (pic->fullscreen) {
        t->bounds[TOOL_CLOSE] = (RECT){right - dp(pic, 34), y, right, bottom};
        right -= dp(pic, 38);
    }
    t->bounds[TOOL_SCREEN] = (RECT){right - dp(pic, 34), y, right, bottom};
    right -= dp(pic, 44);
    static const int widths[COLOR_COUNT] = {125, 132, 159, 205, 173, 258};
    int sample_width = dp(pic, widths[t->format]);
    int pick = right - dp(pic, 76) - sample_width - dp(pic, 38);
    if (pick < pad) {
        sample_width -= pad - pick;
        pick = pad;
    }
    t->bounds[TOOL_PICK] = (RECT){pick, y, pick + dp(pic, 34), bottom};
    t->bounds[TOOL_FORMAT] = (RECT){right - dp(pic, 76), y, right, bottom};
    t->bounds[TOOL_SAMPLE] = (RECT){right - dp(pic, 76) - sample_width, y, right - dp(pic, 76), bottom};
    int x = pad;
    for (Tool i = TOOL_OUT; i <= TOOL_QR; ++i) {
        if (i == TOOL_FIT) x += dp(pic, 12);
        int end = x + dp(pic, i == TOOL_ACTUAL ? 58 : 34);
        t->bounds[i] = end + pad <= pick ? (RECT){x, y, end, bottom} : (RECT){0};
        x = end + dp(pic, 3);
    }
    if (t->tips) {
        for (Tool i = TOOL_OUT; i < TOOL_COUNT; ++i) {
            TOOLINFOW info = {.cbSize = sizeof(info), .hwnd = hwnd, .uId = i, .rect = t->bounds[i]};
            SendMessageW(t->tips, TTM_NEWTOOLRECTW, 0, (LPARAM)&info);
        }
    }
}

static Tool tool_at(const Toolbar *t, POINT point) {
    for (Tool i = TOOL_OUT; i < TOOL_COUNT; ++i)
        if (PtInRect(&t->bounds[i], point)) return i;
    return TOOL_NONE;
}

static void init_tooltips(HWND hwnd, Picture *pic) {
    Toolbar *t = &pic->tools;
    static const wchar_t *const names[TOOL_COUNT] = {NULL, L"Zoom out", L"Actual size (1)",
        L"Zoom in", L"Fit image (0)", L"Rotate clockwise (R)", L"Pin on top (P) - wheel to resize, Ctrl+wheel for opacity",
        L"Measure gaps (L) - Shift+wheel for sensitivity", L"Read QR codes (Q)", L"Pick a pixel (I) - right-click for more tools",
        L"Copy color (Ctrl+C)", L"Color format and picker modes", L"Toggle full screen (F11)", L"Close (Esc)"};
    INITCOMMONCONTROLSEX controls = {sizeof(controls), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&controls);
    t->tips = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, NULL,
                             WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0,
                             hwnd, NULL, GetModuleHandleW(NULL), NULL);
    if (t->tips) {
        for (Tool i = TOOL_OUT; i < TOOL_COUNT; ++i) {
            TOOLINFOW info = {.cbSize = sizeof(info), .uFlags = TTF_SUBCLASS, .hwnd = hwnd,
                              .uId = i, .rect = t->bounds[i], .lpszText = (LPWSTR)names[i]};
            SendMessageW(t->tips, TTM_ADDTOOLW, 0, (LPARAM)&info);
        }
    }
}

static void draw_mask(HDC dc, const BYTE *mask, int cx, int cy, int size, COLORREF fg, COLORREF bg) {
    DWORD pixels[40 * 40];
    for (unsigned i = 0; i < ARRAYSIZE(pixels); ++i) {
        unsigned a = mask[i], b = 255 - a;
        pixels[i] = ((a * GetRValue(fg) + b * GetRValue(bg)) / 255 << 16) |
                    ((a * GetGValue(fg) + b * GetGValue(bg)) / 255 << 8) |
                    ((a * GetBValue(fg) + b * GetBValue(bg)) / 255);
    }
    BITMAPINFO info = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = 40,
                      .biHeight = -40, .biPlanes = 1, .biBitCount = 32}};
    StretchDIBits(dc, cx - size / 2, cy - size / 2, size, size, 0, 0, 40, 40,
                  pixels, &info, DIB_RGB_COLORS, SRCCOPY);
}

static void paint_toolbar(HDC target, RECT row, const Picture *pic) {
    const Toolbar *t = &pic->tools;
    const COLORREF base = RGB(28, 29, 34), text = RGB(218, 224, 235);
    const BYTE *masks[TOOL_COUNT] = {[TOOL_OUT] = icon_zoom_out_fill, [TOOL_IN] = icon_zoom_in_fill,
        [TOOL_FIT] = icon_fullscreen_fill, [TOOL_ROTATE] = icon_clockwise_fill, [TOOL_PICK] = icon_color_picker_fill,
        [TOOL_PIN] = icon_pin_fill, [TOOL_RULER] = icon_ruler_fill, [TOOL_QR] = icon_qrcode_fill,
        [TOOL_SCREEN] = pic->fullscreen ? icon_fullscreen_exit_fill : icon_fullscreen_2_fill,
        [TOOL_CLOSE] = icon_close_fill};
    HDC dc = CreateCompatibleDC(target);
    HBITMAP buffer = CreateCompatibleBitmap(target, row.right, row.bottom);
    if (!dc || !buffer) {
        if (buffer) DeleteObject(buffer);
        if (dc) DeleteDC(dc);
        return;
    }
    HGDIOBJ old = SelectObject(dc, buffer);
    HBRUSH brush = GetStockObject(DC_BRUSH);
    SelectObject(dc, brush);
    SelectObject(dc, GetStockObject(NULL_PEN));
    SetDCBrushColor(dc, base);
    FillRect(dc, &row, brush);
    SetDCBrushColor(dc, RGB(49, 51, 59));
    RECT line = {0, row.bottom - 1, row.right, row.bottom};
    FillRect(dc, &line, brush);
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, NULL);
    SetBkMode(dc, TRANSPARENT);
    if (pic->bar.font) SelectObject(dc, pic->bar.font);
    const int flags = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX;
    int mid = row.bottom / 2, radius = dp(pic, 12);
    if (pic->fullscreen) {
        RECT name = {dp(pic, 355), 0, t->bounds[TOOL_PICK].left - dp(pic, 12), row.bottom};
        if (name.right - name.left > dp(pic, 110)) {
            SetTextColor(dc, RGB(195, 202, 218));
            DrawTextW(dc, pic->title, -1, &name, flags | DT_CENTER | DT_END_ELLIPSIS);
        }
    }
    if (t->bounds[TOOL_FIT].right) {
        int x = (t->bounds[TOOL_IN].right + t->bounds[TOOL_FIT].left) / 2;
        RECT separator = {x, mid - dp(pic, 9), x + 1, mid + dp(pic, 9)};
        SetDCBrushColor(dc, RGB(63, 67, 78));
        FillRect(dc, &separator, brush);
    }
    for (Tool i = TOOL_OUT; i < TOOL_COUNT; ++i) {
        RECT box = t->bounds[i];
        if (IsRectEmpty(&box) || !RectVisible(target, &box)) continue;
        COLORREF fg = text, bg = base;
        if (i == TOOL_FORMAT) bg = RGB(40, 43, 51);
        if (t->hot == i) bg = RGB(51, 55, 65);
        if (t->pressed == i) bg = RGB(60, 68, 83);
        if ((i == TOOL_PICK && pic->inspect.mode >= PICK_PIXEL && pic->inspect.mode <= CONTRAST) ||
            (i == TOOL_RULER && pic->inspect.mode == RULER) ||
            (i == TOOL_QR && pic->inspect.mode == SCAN_QR)) { fg = RGB(155, 199, 255); bg = RGB(40, 59, 90); }
        if (bg != base) {
            SetDCBrushColor(dc, bg);
            RoundRect(dc, box.left, box.top, box.right, box.bottom, radius, radius);
        }
        SetTextColor(dc, fg);
        if (masks[i]) {
            draw_mask(dc, masks[i], (box.left + box.right) / 2, mid, dp(pic, 20), fg, bg);
        } else if (i == TOOL_ACTUAL) {
            DrawTextW(dc, L"100%", -1, &box, flags | DT_CENTER);
        } else if (i == TOOL_FORMAT) {
            draw_mask(dc, icon_down_small_fill, box.right - dp(pic, 14), mid, dp(pic, 16), fg, bg);
            box.right -= dp(pic, 17);
            DrawTextW(dc, color_names[t->format], -1, &box, flags | DT_CENTER);
        } else {
            wchar_t label[64];
            int x = box.left + dp(pic, 8), s = dp(pic, 9);
            if (t->sampled) {
                SetDCBrushColor(dc, RGB(92, 98, 110));
                RoundRect(dc, x - 1, mid - s - 1, x + s * 2 + 1, mid + s + 1, s, s);
                SetDCBrushColor(dc, RGB(t->bgra >> 16, t->bgra >> 8, t->bgra));
                RoundRect(dc, x, mid - s, x + s * 2, mid + s, s, s);
                color_text(t->bgra, t->format, label);
            } else SetTextColor(dc, RGB(161, 171, 190));
            box.left = x + (t->sampled ? 3 * s : 0);
            const wchar_t *value = t->notice ? t->notice : t->sampled ? label :
                                   pic->inspect.mode ? L"Click to copy" : L"Hover over image";
            DrawTextW(dc, value, -1, &box, flags | DT_END_ELLIPSIS);
        }
    }
    BitBlt(target, 0, 0, row.right, row.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(buffer);
    DeleteDC(dc);
}
