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
    RECT r = viewer_canvas(hwnd, pic);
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

static void toolbar_layout(HWND hwnd, Picture *pic);

static bool sample_at(HWND hwnd, Picture *pic, POINT point) {
    if (pic->inspect.mode == PICK_MEAN || pic->pin.active) return false;
    DWORD value;
    if (pic->hidden || !sample_pixel(pic, image_area(hwnd, pic), point, &value)) return false;
    Toolbar *t = &pic->tools;
    if (!t->sampled || t->bgra != value) {
        bool first = !t->sampled;
        t->bgra = value;
        t->sampled = true;
        t->notice = NULL;
        if (first) {
            toolbar_layout(hwnd, pic);
            redraw_toolbar(hwnd, pic);
        } else viewer_redraw(hwnd, pic, &t->bounds[TOOL_SAMPLE]);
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
    const PpLang lang = pp_ui_lang();
    toolbar_notice(hwnd, pic, ok ? tr_viewer_notice_copied(lang) : tr_viewer_notice_clipboard_unavailable(lang));
}

// Some paste targets only preserve transparency in the registered PNG format.
// Encode from straight BGRA before opening the clipboard, never from the canvas.
static HGLOBAL clipboard_png(const BYTE *pixels, UINT w, UINT h) {
    IWICImagingFactory *factory = open_imaging();
    IWICBitmapEncoder *encoder = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    IStream *stream = NULL;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    HGLOBAL data = NULL;
    bool ok = factory && SUCCEEDED(CreateStreamOnHGlobal(NULL, FALSE, &stream)) &&
        SUCCEEDED(IWICImagingFactory_CreateEncoder(factory, &GUID_ContainerFormatPng, NULL, &encoder)) &&
        SUCCEEDED(IWICBitmapEncoder_Initialize(encoder, stream, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(IWICBitmapEncoder_CreateNewFrame(encoder, &frame, NULL)) &&
        SUCCEEDED(IWICBitmapFrameEncode_Initialize(frame, NULL)) &&
        SUCCEEDED(IWICBitmapFrameEncode_SetSize(frame, w, h)) &&
        SUCCEEDED(IWICBitmapFrameEncode_SetPixelFormat(frame, &format)) &&
        IsEqualGUID(&format, &GUID_WICPixelFormat32bppBGRA) &&
        SUCCEEDED(IWICBitmapFrameEncode_WritePixels(frame, h, w * 4, w * h * 4, (BYTE *)pixels)) &&
        SUCCEEDED(IWICBitmapFrameEncode_Commit(frame)) && SUCCEEDED(IWICBitmapEncoder_Commit(encoder));
    if (frame) IWICBitmapFrameEncode_Release(frame);
    if (encoder) IWICBitmapEncoder_Release(encoder);
    if (stream) {
        GetHGlobalFromStream(stream, &data);
        IStream_Release(stream);
    }
    close_imaging(factory);
    if (!ok && data) { GlobalFree(data); data = NULL; }
    return data;
}

static void copy_picture(HWND hwnd, Picture *pic) {
    if (!pic->pixels) return;
    const PpLang lang = pp_ui_lang();
    size_t bytes = (size_t)pic->w * pic->h * 4;
    HGLOBAL dib = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(BITMAPV5HEADER) + bytes);
    BITMAPV5HEADER *header = dib ? GlobalLock(dib) : NULL;
    if (!header) {
        if (dib) GlobalFree(dib);
        toolbar_notice(hwnd, pic, tr_viewer_notice_not_enough_memory(lang));
        return;
    }
    *header = (BITMAPV5HEADER){.bV5Size = sizeof(*header), .bV5Width = pic->w,
        .bV5Height = -(LONG)pic->h, .bV5Planes = 1, .bV5BitCount = 32,
        .bV5Compression = BI_BITFIELDS, .bV5SizeImage = (DWORD)bytes,
        .bV5RedMask = 0xff0000, .bV5GreenMask = 0xff00, .bV5BlueMask = 0xff,
        .bV5AlphaMask = 0xff000000, .bV5CSType = LCS_sRGB, .bV5Intent = LCS_GM_IMAGES};
    BYTE *pixels = (BYTE *)(header + 1);
    expand_source(pic, pixels);
    UINT fmt = pic->bar.transparent ? RegisterClipboardFormatW(L"PNG") : 0;
    HGLOBAL png = fmt ? clipboard_png(pixels, pic->w, pic->h) : NULL;
    GlobalUnlock(dib);
    bool ok = false;
    if (OpenClipboard(hwnd)) {
        if (EmptyClipboard()) {
            if (png && SetClipboardData(fmt, png)) { png = NULL; ok = true; }
            if (SetClipboardData(CF_DIBV5, dib)) { dib = NULL; ok = true; }
        }
        CloseClipboard();
    }
    if (dib) GlobalFree(dib);
    if (png) GlobalFree(png);
    toolbar_notice(hwnd, pic, ok ? tr_viewer_notice_copied(lang) : tr_viewer_notice_clipboard_unavailable(lang));
}

static void copy_sample(HWND hwnd, Picture *pic) {
    if (!pic->tools.sampled) return;
    wchar_t value[64];
    color_text(pic->tools.bgra, pic->tools.format, value);
    copy_text(hwnd, pic, value);
}

static void viewer_send(HWND hwnd, Picture *pic, const wchar_t *action) {
    if (pic->pixels && !studio_frame_with(action, pic, pic->w, 0, 0, pic->w, pic->h, false, expand_source))
        toolbar_notice(hwnd, pic, tr_viewer_notice_launch_tool_failed(pp_ui_lang()));
}

#include "blood_menu.h"

static void append_menu_shortcut(HMENU menu, UINT flags, UINT_PTR id,
                                 const wchar_t *label, const wchar_t *shortcut) {
    wchar_t text[128];
    if (shortcut && *shortcut) {
        swprintf(text, ARRAYSIZE(text), L"%ls\t%ls", label, shortcut);
        AppendMenuW(menu, flags, id, text);
    } else {
        AppendMenuW(menu, flags, id, label);
    }
}

static void choose_color_format(HWND hwnd, Picture *pic) {
    const PpLang lang = pp_ui_lang();
    Toolbar *t = &pic->tools;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    for (UINT i = 0; i < COLOR_COUNT; ++i) AppendMenuW(menu, MF_STRING, i + 1, color_names[i]);
    CheckMenuRadioItem(menu, 1, COLOR_COUNT, t->format + 1, MF_BYCOMMAND);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    const wchar_t *choices[] = {
        tr_viewer_menu_pixel(lang), tr_viewer_menu_text_color(lang),
        tr_viewer_menu_average_area(lang), tr_viewer_menu_contrast(lang)
    };
    const wchar_t *keys[] = {L"I", L"T", L"A", L"C"};
    for (int i = 0; i < 4; ++i)
        append_menu_shortcut(menu, MF_STRING | (pic->inspect.mode == (InspectMode)(PICK_PIXEL + i) ? MF_CHECKED : 0),
                             100 + i, choices[i], keys[i]);
    if (IsRectEmpty(&t->bounds[TOOL_QR])) {
        AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        append_menu_shortcut(menu, MF_STRING, 110, tr_viewer_menu_pin_on_top(lang), L"P");
        append_menu_shortcut(menu, MF_STRING, 111, tr_viewer_menu_measure_gaps(lang), L"L");
        append_menu_shortcut(menu, MF_STRING, 112, tr_viewer_menu_read_qr(lang), L"Q");
    }
    if (IsRectEmpty(&t->bounds[TOOL_EDIT]))
        append_menu_shortcut(menu, MF_STRING, 113, tr_viewer_menu_edit_image(lang), L"E");
    if (IsRectEmpty(&t->bounds[TOOL_COPY]))
        append_menu_shortcut(menu, MF_STRING, 114, tr_viewer_menu_copy_image(lang), L"Ctrl+Shift+C");
    if (IsRectEmpty(&t->bounds[TOOL_DETAILS]))
        append_menu_shortcut(menu, MF_STRING | (pic->details_open ? MF_CHECKED : 0), 115, tr_viewer_details_title(lang), L"M");
    RECT box = t->bounds[TOOL_FORMAT];
    POINT p = {box.right, box.bottom};
    ClientToScreen(hwnd, &p);
    UINT id = blood_popup(menu, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_NONOTIFY,
                          p.x, p.y, hwnd);
    DestroyMenu(menu);
    if (id == 114) { copy_picture(hwnd, pic); return; }
    if (id == 115) { toggle_details(hwnd, pic); return; }
    if (id == 110) { toggle_pin(hwnd, pic); return; }
    if (id == 111) inspect_mode(hwnd, pic, RULER);
    if (id == 112) inspect_mode(hwnd, pic, SCAN_QR);
    if (id == 113) viewer_send(hwnd, pic, L"editor");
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
            toolbar_notice(hwnd, pic, tr_viewer_notice_format_not_saved(lang));
    }
    redraw_toolbar(hwnd, pic);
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
    case TOOL_COPY: copy_picture(hwnd, pic); return;
    case TOOL_DETAILS: toggle_details(hwnd, pic); return;
    case TOOL_EDIT: viewer_send(hwnd, pic, L"editor"); return;
    case TOOL_ROTATE: {
        if (pic->inspect.mode) inspect_mode(hwnd, pic, BROWSE);
        BYTE *temp = malloc(4 * pic->w * pic->h);
        if (!temp) { toolbar_notice(hwnd, pic, tr_viewer_notice_not_enough_memory(pp_ui_lang())); return; }
        rotate_view_pixels(pic, temp);
        rotate_gif(pic);
        rotate_ocr(hwnd, pic);
        pic->tools.sampled = false;
        toolbar_layout(hwnd, pic);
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

static const wchar_t *sample_prompt(const Picture *pic) {
    const PpLang lang = pp_ui_lang();
    return pic->inspect.mode ? tr_viewer_toolbar_click_to_copy(lang) : tr_viewer_toolbar_hover_over_image(lang);
}

// Measure once per format, DPI or switch between prompt and sample. Reserve
// full digit slots so sampling different pixels never moves a click target.
static SIZE color_widths(const Picture *pic) {
    static const wchar_t *const columns[COLOR_COUNT] = {
        L"#DDDDDD", L"#DDDDDDDD", L"rgb(000, 000, 000)", L"rgba(000, 000, 000, 0.000)",
        L"hsl(000, 000%, 000%)", L"oklch(000.00% 0.0000 000.00)"
    };
    const Toolbar *t = &pic->tools;
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return (SIZE){dp(pic, 120), dp(pic, 76)};
    HGDIOBJ old = SelectObject(dc, pic->bar.font ? pic->bar.font : GetStockObject(DEFAULT_GUI_FONT));
    int sample = text_width(dc, t->sampled ? columns[t->format] : sample_prompt(pic));
    if (t->sampled) sample += dp(pic, 18) + dp(pic, 8);
    if (pic->bar.strong) SelectObject(dc, pic->bar.strong);
    int format = text_width(dc, color_names[t->format]) + dp(pic, 6) + dp(pic, 16);
    SelectObject(dc, old);
    DeleteDC(dc);
    return (SIZE){sample + 2*dp(pic, 10), format + 2*dp(pic, 10)};
}

static void toolbar_layout(HWND hwnd, Picture *pic) {
    Toolbar *t = &pic->tools;
    RECT area = viewer_canvas(hwnd, pic);
    if (pic->hidden) {
        memset(t->bounds, 0, sizeof(t->bounds));
        return;
    }
    int pad = dp(pic, 12), y = dp(pic, 6), bottom = area.top - y;
    int right = area.right - pad;
    SetRectEmpty(&t->bounds[TOOL_CLOSE]);
    if (pic->fullscreen) {
        t->bounds[TOOL_CLOSE] = (RECT){right - dp(pic, 34), y, right, bottom};
        right -= dp(pic, 38);
    }
    t->bounds[TOOL_SCREEN] = (RECT){right - dp(pic, 34), y, right, bottom};
    right -= dp(pic, 44);
    SIZE widths = color_widths(pic);
    int split = right - widths.cy;
    int pick = split - widths.cx - dp(pic, 38);
    t->compact_color = pick < pad;
    if (t->compact_color) pick = pad;
    t->bounds[TOOL_PICK] = (RECT){pick, y, pick + dp(pic, 34), bottom};
    t->bounds[TOOL_FORMAT] = (RECT){split, y, right, bottom};
    t->bounds[TOOL_SAMPLE] = (RECT){pick + dp(pic, 38), y, split, bottom};
    int x = pad;
    for (Tool i = TOOL_OUT; i <= TOOL_DETAILS; ++i) {
        if (i == TOOL_FIT || i == TOOL_PIN || i == TOOL_COPY) x += dp(pic, 8);
        int end = x + dp(pic, i == TOOL_ACTUAL ? 52 : 34);
        t->bounds[i] = end + pad <= pick ? (RECT){x, y, end, bottom} : (RECT){0};
        x = end + dp(pic, 4);
    }
    if (t->tips) {
        for (Tool i = TOOL_OUT; i < TOOL_COUNT; ++i) {
            TOOLINFOW info = {.cbSize = sizeof(info), .hwnd = hwnd, .uId = i, .rect = t->bounds[i]};
            SendMessageW(t->tips, TTM_NEWTOOLRECTW, 0, (LPARAM)&info);
        }
    }
}

static RECT viewer_title_box(const Picture *pic, RECT row) {
    const Toolbar *t = &pic->tools;
    int gap = dp(pic, 12);
    row.left = gap;
    for (Tool i = TOOL_OUT; i <= TOOL_DETAILS; ++i)
        if (!IsRectEmpty(&t->bounds[i])) row.left = t->bounds[i].right + gap;
    int center = row.right / 2;
    row.right = t->bounds[TOOL_PICK].left - gap;
    // Center the filename on the image when both sides have room.
    int half = view_min(center - row.left, row.right - center);
    if (half >= dp(pic, 60)) {
        row.left = center - half;
        row.right = center + half;
    }
    return row;
}

static Tool tool_at(const Toolbar *t, POINT point) {
    for (Tool i = TOOL_OUT; i < TOOL_COUNT; ++i)
        if (PtInRect(&t->bounds[i], point)) return i;
    return TOOL_NONE;
}

static const wchar_t *tool_name(Tool tool, PpLang lang) {
    switch (tool) {
    case TOOL_OUT: return tr_viewer_tip_zoom_out(lang);
    case TOOL_ACTUAL: return tr_viewer_tip_actual_size(lang);
    case TOOL_IN: return tr_viewer_tip_zoom_in(lang);
    case TOOL_FIT: return tr_viewer_tip_fit_image(lang);
    case TOOL_ROTATE: return tr_viewer_tip_rotate_cw(lang);
    case TOOL_PIN: return tr_viewer_tip_pin_on_top(lang);
    case TOOL_RULER: return tr_viewer_tip_measure_gaps(lang);
    case TOOL_QR: return tr_viewer_tip_read_qr(lang);
    case TOOL_EDIT: return tr_viewer_tip_edit_image(lang);
    case TOOL_COPY: return tr_viewer_tip_copy_image(lang);
    case TOOL_DETAILS: return tr_viewer_tip_details(lang);
    case TOOL_PICK: return tr_viewer_tip_pick_pixel(lang);
    case TOOL_SAMPLE: return tr_viewer_tip_copy_color(lang);
    case TOOL_FORMAT: return tr_viewer_tip_color_format(lang);
    case TOOL_SCREEN: return tr_viewer_tip_full_screen(lang);
    case TOOL_CLOSE: return tr_viewer_tip_close(lang);
    default: return NULL;
    }
}

static LRESULT draw_tooltip(const Picture *pic, NMCUSTOMDRAW *draw) {
    if (draw->dwDrawStage != CDDS_PREPAINT) return CDRF_DODEFAULT;
    TOOLINFOW tip = {.cbSize = sizeof(tip)};
    if (!SendMessageW(pic->tools.tips, TTM_GETCURRENTTOOLW, 0, (LPARAM)&tip) ||
        tip.uId == TOOL_NONE || tip.uId >= TOOL_COUNT) return CDRF_DODEFAULT;
    const wchar_t *text = tool_name((Tool)tip.uId, pp_ui_lang());
    if (!text) return CDRF_DODEFAULT;
    RECT box;
    GetClientRect(pic->tools.tips, &box);
    BloodPaint ui;
    bp_begin(&ui, box, native_color(viewer_theme.rim));
    InflateRect(&box, -1, -1);
    bp_rect(&ui, box, native_color(viewer_theme.card), 0);
    bp_text(&ui, box, text, native_color(viewer_theme.text),
            viewer_font_px(pic->bar.dpi, false), false, DT_CENTER);
    return bp_finish(&ui, draw->hdc) ? CDRF_SKIPDEFAULT : CDRF_DODEFAULT;
}

static void init_tooltips(HWND hwnd, Picture *pic) {
    Toolbar *t = &pic->tools;
    const PpLang lang = pp_ui_lang();
    INITCOMMONCONTROLSEX controls = {sizeof(controls), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&controls);
    t->tips = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, NULL,
                             WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0,
                             hwnd, NULL, GetModuleHandleW(NULL), NULL);
    if (t->tips) {
        RECT margins = {dp(pic,10), dp(pic,5), dp(pic,10), dp(pic,5)};
        SendMessageW(t->tips, TTM_SETMARGIN, 0, (LPARAM)&margins);
        SendMessageW(t->tips, WM_SETFONT, (WPARAM)pic->bar.font, FALSE);
        for (Tool i = TOOL_OUT; i < TOOL_COUNT; ++i) {
            TOOLINFOW info = {.cbSize = sizeof(info), .uFlags = TTF_SUBCLASS, .hwnd = hwnd,
                              .uId = i, .rect = t->bounds[i], .lpszText = (LPWSTR)tool_name(i, lang)};
            SendMessageW(t->tips, TTM_ADDTOOLW, 0, (LPARAM)&info);
        }
    }
}

static void paint_mask(BloodPaint *ui, const BYTE *mask, int cx, int cy, int size, COLORREF color) {
    RECT box = {cx - size / 2, cy - size / 2, cx - size / 2 + size, cy - size / 2 + size};
    bp_icon(ui, box, mask, 40, color);
}

static void paint_toolbar(HDC target, RECT row, const Picture *pic) {
    const Toolbar *t = &pic->tools;
    const NativePalette *p = &viewer_theme;
    const COLORREF base = native_color(p->floating), text = native_color(p->text);
    const COLORREF face = native_color(p->key_bottom), well = native_color(p->deep);
    const BYTE *masks[TOOL_COUNT] = {[TOOL_OUT] = icon_zoom_out_fill, [TOOL_IN] = icon_zoom_in_fill,
        [TOOL_FIT] = icon_fullscreen_fill, [TOOL_ROTATE] = icon_clockwise_fill, [TOOL_PICK] = icon_color_picker_fill,
        [TOOL_PIN] = icon_pin_fill, [TOOL_RULER] = icon_ruler_fill, [TOOL_QR] = icon_qrcode_fill, [TOOL_EDIT] = icon_edit_fill,
        [TOOL_COPY] = icon_copy_fill, [TOOL_DETAILS] = icon_information_fill,
        [TOOL_SCREEN] = pic->fullscreen ? icon_fullscreen_exit_fill : icon_fullscreen_2_fill,
        [TOOL_CLOSE] = icon_close_fill};
    BloodPaint ui = {0};
    bp_begin(&ui, row, base);
    bp_rect(&ui, (RECT){row.left, row.bottom - 1, row.right, row.bottom}, native_color(p->rim), 0);
    int mid = (row.top + row.bottom) / 2;
    int radius = dp(pic, 8), inner_radius = view_max(0, radius - 1);
    int font_px = viewer_font_px(pic->bar.dpi, false), strong_px = viewer_font_px(pic->bar.dpi, true);
    if (pic->fullscreen && pic->title && *pic->title) {
        RECT name = viewer_title_box(pic, row);
        if (name.right - name.left >= dp(pic, 90) && RectVisible(target, &name)) {
            bp_text(&ui, name, pic->title, native_color(p->secondary), strong_px, true, DT_CENTER);
        }
    }
    // Use the hit rectangles for the group edges, even when the last few
    // tools have collapsed into the format menu.
    static const Tool groups[][2] = {{TOOL_OUT, TOOL_IN}, {TOOL_FIT, TOOL_ROTATE},
                                      {TOOL_PIN, TOOL_EDIT}, {TOOL_COPY, TOOL_DETAILS}, {TOOL_SAMPLE, TOOL_FORMAT}};
    for (unsigned g = 0; g < ARRAYSIZE(groups); ++g) {
        RECT group = {0};
        for (Tool j = groups[g][0]; j <= groups[g][1]; ++j)
            UnionRect(&group, &group, &t->bounds[j]);
        if (IsRectEmpty(&group) || !RectVisible(target, &group)) continue;
        bp_rect(&ui, group, native_color(p->rim), radius);
        InflateRect(&group, -1, -1);
        bp_rect(&ui, group, groups[g][0] == TOOL_SAMPLE ? well : face, inner_radius);
    }
    int split = t->bounds[TOOL_FORMAT].left;
    RECT divider = {split, mid - dp(pic, 9), split + 1, mid + dp(pic, 9)};
    if (RectVisible(target, &divider)) bp_rect(&ui, divider, native_color(p->rim), 0);
    for (Tool i = TOOL_OUT; i < TOOL_COUNT; ++i) {
        RECT box = t->bounds[i];
        if (IsRectEmpty(&box) || !RectVisible(target, &box)) continue;
        COLORREF normal = i <= TOOL_DETAILS ? face : i == TOOL_SAMPLE || i == TOOL_FORMAT ? well : base;
        COLORREF fg = text, bg = normal;
        if (t->hot == i) bg = native_color(p->key_top);
        if (t->pressed == i) bg = native_color(p->key_rim);
        if ((i == TOOL_PICK && pic->inspect.mode >= PICK_PIXEL && pic->inspect.mode <= CONTRAST) ||
            (i == TOOL_RULER && pic->inspect.mode == RULER) ||
            (i == TOOL_DETAILS && pic->details_open) ||
            (i == TOOL_QR && pic->inspect.mode == SCAN_QR)) {
            fg = native_color(p->tint);
            bg = native_color(p->tile_top);
        }
        if (bg != normal) {
            int inset = normal == base ? 0 : dp(pic, 2);
            RECT pill = {box.left + inset, box.top + inset, box.right - inset, box.bottom - inset};
            bp_rect(&ui, pill, bg, inset ? inner_radius : radius);
        }
        if (masks[i]) {
            paint_mask(&ui, masks[i], (box.left + box.right) / 2, mid, dp(pic, 20), fg);
        } else if (i == TOOL_ACTUAL) {
            bp_text(&ui, box, L"100%", fg, strong_px, true, DT_CENTER);
        } else if (i == TOOL_FORMAT) {
            int icon = dp(pic, 16);
            box.left += dp(pic, 10);
            box.right -= dp(pic, 10);
            paint_mask(&ui, icon_down_small_fill, box.right - icon / 2, mid, icon, native_color(p->secondary));
            box.right -= icon + dp(pic, 2);
            bp_text(&ui, box, color_names[t->format], fg, strong_px, true, DT_LEFT);
        } else {
            wchar_t label[64];
            const wchar_t *value = sample_prompt(pic);
            if (t->notice) value = t->notice;
            else if (t->sampled) {
                color_text(t->bgra, t->format, label);
                value = label;
                // In tight spaces the adjacent selector already names the
                // color space. Copying still uses the complete CSS value.
                if (t->compact_color && t->format >= COLOR_RGB) {
                    wchar_t *open = wcschr(label, L'('), *close = wcsrchr(label, L')');
                    if (open && close && open < close) { value = open + 1; *close = 0; }
                }
            }
            int side = dp(pic, 18), gap = dp(pic, 8), pad = dp(pic, 10);
            int available = box.right - box.left;
            int content = measure_text(target, pic->bar.font, value);
            bool swatch = t->sampled && !t->notice && !t->compact_color;
            if (swatch) content += side + gap;
            if (available < content + 2 * pad) pad = dp(pic, 5);
            if (swatch) {
                box.left += view_max(pad, (available - content) / 2);
                box.right -= pad;
                int x = box.left, y = mid - side / 2, corner = view_max(1, dp(pic, 9) / 2);
                bp_rect(&ui, (RECT){x - 1, y - 1, x + side + 1, y + side + 1},
                        native_color(p->key_rim), corner);
                bp_rect(&ui, (RECT){x, y, x + side, y + side},
                        RGB(t->bgra >> 16, t->bgra >> 8, t->bgra), view_max(0, corner - 1));
                box.left += side + gap;
                bp_text(&ui, box, value, fg, font_px, false, DT_LEFT);
            } else {
                box.left += pad;
                box.right -= pad;
                COLORREF color = native_color(t->notice ? p->tint : p->muted);
                bp_text(&ui, box, value, color, font_px, false,
                        available >= content + 2 * pad ? DT_CENTER : DT_LEFT);
            }
        }
    }
    (void)bp_finish(&ui, target);
}
