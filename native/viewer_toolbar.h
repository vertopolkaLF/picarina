// Included by viewer.c. SVG masks come from mingcute_icon, see assets/viewer/LICENSE.
#include "viewer_icons.h"

enum { COLOR_HEX, COLOR_HEXA, COLOR_RGB, COLOR_RGBA, COLOR_HSL, COLOR_OKLCH, COLOR_COUNT };
static const wchar_t *const color_names[] = {L"HEX", L"HEXA", L"RGB", L"RGBA", L"HSL", L"OKLCH"};
static const wchar_t color_key[] = L"Software\\Picarina\\Viewer";
static const UINT_PTR notice_timer = 1;
static const UINT_PTR feedback_timer = 9;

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

static void stop_feedback(HWND hwnd, Toolbar *t) {
    if (t->motion_time) KillTimer(hwnd, feedback_timer);
    t->motion_time = 0;
    t->hot = t->pressed = TOOL_NONE;
    memset(t->hover_phase, 0, sizeof(t->hover_phase));
    memset(t->press_phase, 0, sizeof(t->press_phase));
}

static float tool_phase(float value, bool on, float keep) {
    float next = on ? 1 - (1 - value) * keep : value * keep;
    return fabsf(next - (float)on) < .005f ? (float)on : next;
}

static void animate_tools(HWND hwnd, Picture *pic) {
    Toolbar *t = &pic->tools;
    if (!t->motion_time) return;
    if (pic->hidden || pic->pin.active || IsIconic(hwnd)) { stop_feedback(hwnd, t); return; }
    double now = viewer_time();
    // Sample all transitions on one timer. Crossing several adjacent
    // segments lets the previous highlights fade without restarting them.
    float keep = (float)exp(-34 * (now - t->motion_time));
    bool moving = false;
    for (Tool i = TOOL_OUT; i < TOOL_COUNT; ++i) {
        bool pressed = i == t->pressed, hot = pressed || i == t->hot;
        t->hover_phase[i] = tool_phase(t->hover_phase[i], hot, keep);
        t->press_phase[i] = tool_phase(t->press_phase[i], pressed, keep);
        moving |= t->hover_phase[i] != (float)hot || t->press_phase[i] != (float)pressed;
    }
    t->motion_time = moving ? now : 0;
    if (!moving) KillTimer(hwnd, feedback_timer);
    redraw_toolbar(hwnd, pic);
}

static void tool_feedback(HWND hwnd, Picture *pic, Tool hot, Tool pressed) {
    Toolbar *t = &pic->tools;
    t->hot = hot;
    t->pressed = pressed;
    if (pressed) t->press_phase[pressed] = t->hover_phase[pressed] = 1;
    if (!t->motion_time) {
        // Give immediate feedback on the input frame, even on a slow display.
        t->motion_time = SetTimer(hwnd, feedback_timer, USER_TIMER_MINIMUM, NULL) ? viewer_time() - .008 : -1;
    }
    animate_tools(hwnd, pic);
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

static const BYTE *tool_icon(Tool tool, bool fullscreen) {
    static const BYTE *const masks[TOOL_COUNT] = {
        [TOOL_OUT] = icon_zoom_out_fill, [TOOL_IN] = icon_zoom_in_fill,
        [TOOL_FIT] = icon_fullscreen_fill, [TOOL_ROTATE] = icon_clockwise_fill, [TOOL_PICK] = icon_color_picker_fill,
        [TOOL_PIN] = icon_pin_fill, [TOOL_RULER] = icon_ruler_fill, [TOOL_QR] = icon_qrcode_fill, [TOOL_EDIT] = icon_edit_fill,
        [TOOL_COPY] = icon_copy_fill, [TOOL_DETAILS] = icon_information_fill, [TOOL_MORE] = icon_more_fill,
        [TOOL_SCREEN] = icon_fullscreen_2_fill, [TOOL_CLOSE] = icon_close_fill
    };
    return tool == TOOL_SCREEN && fullscreen ? icon_fullscreen_exit_fill : masks[tool];
}

static UINT viewer_popup(HWND hwnd, const Picture *pic, HMENU menu, POINT origin,
                         UINT alignment, int width, UINT danger, const BYTE *glyph,
                         const wchar_t *title, const wchar_t *detail) {
    BloodMenuStyle style = {&viewer_theme, icon_check_fill, glyph, pic->bar.font, danger, title, detail};
    return blood_popup_width(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | alignment,
                             origin.x, origin.y, hwnd, width, &style);
}

static void append_menu_shortcut(HMENU menu, UINT flags, UINT_PTR id,
                                 const wchar_t *label, const wchar_t *shortcut, const BYTE *icon) {
    wchar_t text[128];
    if (shortcut && *shortcut) {
        swprintf(text, ARRAYSIZE(text), L"%ls\t%ls", label, shortcut);
        label = text;
    }
    MENUITEMINFOW item = {.cbSize=sizeof(item), .fMask=MIIM_STRING|MIIM_ID|MIIM_STATE|MIIM_DATA,
        .wID=(UINT)id, .fState=flags, .dwTypeData=(wchar_t *)label, .dwItemData=(ULONG_PTR)icon};
    InsertMenuItemW(menu, (UINT)-1, TRUE, &item);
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
    const BYTE *icons[] = {icon_color_picker_fill, icon_menu_text, icon_menu_palette, icon_menu_drop};
    for (int i = 0; i < 4; ++i)
        append_menu_shortcut(menu, MF_STRING | (pic->inspect.mode == (InspectMode)(PICK_PIXEL + i) ? MF_CHECKED : 0),
                             100 + i, choices[i], keys[i], icons[i]);
    RECT box = t->bounds[TOOL_FORMAT];
    POINT p = {box.right, box.bottom};
    ClientToScreen(hwnd, &p);
    UINT id = viewer_popup(hwnd, pic, menu, p, TPM_RIGHTALIGN, 232, 0, icon_color_picker_fill,
                           tr_viewer_menu_colors(lang), color_names[t->format]);
    DestroyMenu(menu);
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

// Keep related actions together when the window is resized. The toolbar,
// hit targets and overflow menu all use the same group boundaries.
static const struct { Tool first, last; } tool_groups[] = {
    {TOOL_OUT, TOOL_IN}, {TOOL_FIT, TOOL_ROTATE}, {TOOL_PIN, TOOL_QR}, {TOOL_EDIT, TOOL_DETAILS}
};

static bool tool_active(const Picture *pic, Tool tool) {
    InspectMode mode = pic->inspect.mode;
    return (tool == TOOL_PICK && mode >= PICK_PIXEL && mode <= CONTRAST) ||
           (tool == TOOL_RULER && mode == RULER) || (tool == TOOL_QR && mode == SCAN_QR) ||
           (tool == TOOL_DETAILS && pic->details_open);
}

static void use_tool(HWND hwnd, Picture *pic, Tool tool);

static const wchar_t *tool_shortcut(Tool tool) {
    static const wchar_t *const keys[TOOL_COUNT] = {
        [TOOL_OUT] = L"-", [TOOL_ACTUAL] = L"1", [TOOL_IN] = L"+", [TOOL_FIT] = L"0",
        [TOOL_ROTATE] = L"R", [TOOL_PIN] = L"P", [TOOL_RULER] = L"L", [TOOL_QR] = L"Q",
        [TOOL_EDIT] = L"E", [TOOL_COPY] = L"Ctrl+Shift+C", [TOOL_DETAILS] = L"M",
        [TOOL_PICK] = L"I", [TOOL_SAMPLE] = L"Ctrl+C", [TOOL_SCREEN] = L"F11", [TOOL_CLOSE] = L"Esc"
    };
    return tool > TOOL_NONE && tool < TOOL_COUNT ? keys[tool] : NULL;
}

static HMENU overflow_menu(const Picture *pic) {
    const PpLang lang = pp_ui_lang();
    const wchar_t *actions[] = {
        [TOOL_OUT] = tr_viewer_tip_zoom_out(lang), [TOOL_ACTUAL] = tr_viewer_menu_actual_size(lang),
        [TOOL_IN] = tr_viewer_tip_zoom_in(lang), [TOOL_FIT] = tr_viewer_menu_fit_image(lang),
        [TOOL_ROTATE] = tr_viewer_menu_rotate_cw(lang), [TOOL_PIN] = tr_viewer_menu_pin_on_top(lang),
        [TOOL_RULER] = tr_viewer_menu_measure_gaps(lang), [TOOL_QR] = tr_viewer_menu_read_qr(lang),
        [TOOL_EDIT] = tr_viewer_menu_edit_image(lang), [TOOL_COPY] = tr_viewer_menu_copy_image(lang),
        [TOOL_DETAILS] = tr_viewer_details_title(lang)
    };
    static_assert(ARRAYSIZE(actions) == TOOL_MORE);
    HMENU menu = CreatePopupMenu();
    if (!menu) return NULL;
    for (size_t g = 0; g < ARRAYSIZE(tool_groups); ++g) {
        if (!IsRectEmpty(&pic->tools.bounds[tool_groups[g].first])) continue;
        if (GetMenuItemCount(menu)) AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        for (Tool i = tool_groups[g].first; i <= tool_groups[g].last; ++i)
            append_menu_shortcut(menu, MF_STRING | (tool_active(pic, i) ? MF_CHECKED : 0),
                                 i, actions[i], tool_shortcut(i),
                                 i == TOOL_ACTUAL ? icon_menu_aspect_ratio : tool_icon(i, pic->fullscreen));
    }
    return menu;
}

static void more_tools(HWND hwnd, Picture *pic) {
    HMENU menu = overflow_menu(pic);
    if (!menu) return;
    RECT box = pic->tools.bounds[TOOL_MORE];
    POINT p = {box.left, box.bottom};
    ClientToScreen(hwnd, &p);
    UINT id = viewer_popup(hwnd, pic, menu, p, TPM_LEFTALIGN, 306, 0, icon_menu_tool,
                           tr_viewer_menu_tools(pp_ui_lang()), NULL);
    DestroyMenu(menu);
    if (id >= TOOL_OUT && id <= TOOL_DETAILS) use_tool(hwnd, pic, (Tool)id);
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
    case TOOL_MORE: more_tools(hwnd, pic); return;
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

// Keep targets in place when the first pixel replaces the prompt and when
// the sampled color changes. The value itself is never used for layout.
static SIZE color_widths(Picture *pic) {
    static const wchar_t *const columns[COLOR_COUNT] = {
        L"#DDDDDD", L"#DDDDDDDD", L"rgb(000, 000, 000)", L"rgba(000, 000, 000, 0.000)",
        L"hsl(000, 000%, 000%)", L"oklch(000.00% 0.0000 000.00)"
    };
    Toolbar *t = &pic->tools;
    t->sample_indent = 0;
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return (SIZE){dp(pic, 120), dp(pic, 76)};
    HGDIOBJ old = SelectObject(dc, pic->bar.font ? pic->bar.font : GetStockObject(DEFAULT_GUI_FONT));
    // Leave room for fractional advances in DirectWrite relative to GDI.
    int value = text_width(dc, columns[t->format]) + dp(pic, 18) + dp(pic, 8);
    PpLang lang = pp_ui_lang();
    int prompt = view_max(text_width(dc, tr_viewer_toolbar_hover_over_image(lang)),
                          text_width(dc, tr_viewer_toolbar_click_to_copy(lang)));
    int sample = view_max(value + dp(pic, 6), prompt);
    t->sample_indent = (sample - value) / 2;
    if (pic->bar.strong) SelectObject(dc, pic->bar.strong);
    int format = text_width(dc, color_names[t->format]) + dp(pic, 6) + dp(pic, 16);
    SelectObject(dc, old);
    DeleteDC(dc);
    return (SIZE){sample + 2*dp(pic, 12), format + 2*dp(pic, 10)};
}

static void toolbar_layout(HWND hwnd, Picture *pic) {
    Toolbar *t = &pic->tools;
    dismiss_tip(hwnd, &t->tip);
    RECT area = viewer_canvas(hwnd, pic);
    memset(t->bounds, 0, sizeof(t->bounds));
    if (pic->hidden) return;
    int pad = dp(pic, 12), y = dp(pic, 6), bottom = area.top - y;
    int right = area.right - pad;
    if (pic->fullscreen) {
        t->bounds[TOOL_CLOSE] = (RECT){right - dp(pic, 34), y, right, bottom};
        right -= dp(pic, 38);
    }
    t->bounds[TOOL_SCREEN] = (RECT){right - dp(pic, 34), y, right, bottom};
    right -= dp(pic, 44);
    SIZE widths = color_widths(pic);
    int split = right - widths.cy;
    int pick = split - widths.cx - dp(pic, 38);
    int minimum = pad + dp(pic, 34) + pad;
    t->compact_color = pick < minimum;
    if (t->compact_color) pick = minimum;
    t->bounds[TOOL_PICK] = (RECT){pick, y, pick + dp(pic, 34), bottom};
    t->bounds[TOOL_FORMAT] = (RECT){split, y, right, bottom};
    t->bounds[TOOL_SAMPLE] = (RECT){pick + dp(pic, 38), y, split, bottom};
    int x = pad, gap = dp(pic, 4), button = dp(pic, 34);
    for (size_t g = 0; g < ARRAYSIZE(tool_groups); ++g) {
        Tool first = tool_groups[g].first, last = tool_groups[g].last;
        int end = x + (last - first) * (button + gap) + button;
        if (first == TOOL_OUT) end += dp(pic, 52) - button;
        int reserve = last == TOOL_DETAILS ? 0 : pad + button;
        if (end + reserve > pick - pad) {
            t->bounds[TOOL_MORE] = (RECT){x, y, x + button, bottom};
            break;
        }
        for (Tool i = first; i <= last; ++i) {
            int width = i == TOOL_ACTUAL ? dp(pic, 52) : button;
            t->bounds[i] = (RECT){x, y, x + width, bottom};
            x += width + gap;
        }
        x = end + pad;
    }
}

static RECT viewer_title_box(const Picture *pic, RECT row) {
    const Toolbar *t = &pic->tools;
    int gap = dp(pic, 12);
    row.left = gap;
    for (Tool i = TOOL_OUT; i <= TOOL_MORE; ++i)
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
    case TOOL_MORE: return tr_viewer_tip_more(lang);
    case TOOL_PICK: return tr_viewer_tip_pick_pixel(lang);
    case TOOL_SAMPLE: return tr_viewer_tip_copy_color(lang);
    case TOOL_FORMAT: return tr_viewer_tip_color_format(lang);
    case TOOL_SCREEN: return tr_viewer_tip_full_screen(lang);
    case TOOL_CLOSE: return tr_viewer_tip_close(lang);
    default: return NULL;
    }
}


static void paint_mask(BloodPaint *ui, const BYTE *mask, int cx, int cy, int size, COLORREF color) {
    RECT box = {cx - size / 2, cy - size / 2, cx - size / 2 + size, cy - size / 2 + size};
    bp_icon(ui, box, mask, 40, color);
}

static BloodButtonState tool_state(const Toolbar *t, Tool tool) {
    return (BloodButtonState)((int)roundf(255 * t->hover_phase[tool]) |
                             ((int)roundf(255 * t->press_phase[tool]) << 8));
}

static void paint_sample(BloodPaint *ui, RECT box, const Picture *pic) {
    const Toolbar *t = &pic->tools;
    const NativePalette *p = &viewer_theme;
    wchar_t label[64];
    const wchar_t *value = t->notice ? t->notice : sample_prompt(pic);
    bool sampled = t->sampled && !t->notice;
    int pad = dp(pic, t->compact_color ? 7 : 12);
    box.left += pad;
    box.right -= pad;
    if (sampled) {
        if (!t->compact_color) box.left += t->sample_indent;
        color_text(t->bgra, t->format, label);
        value = label;
        // The selector still names the color space. Copy the full CSS value.
        if (t->compact_color && t->format >= COLOR_RGB) {
            wchar_t *open = wcschr(label, L'('), *close = wcsrchr(label, L')');
            if (open && close && open < close) { value = open + 1; *close = 0; }
        }
        int side = dp(pic, t->compact_color ? 14 : 18);
        int y = (box.top + box.bottom - side) / 2;
        RECT dot = {box.left, y, box.left + side, y + side};
        if (dot.right <= box.right) {
            bp_rect(ui, dot, native_color(p->key_rim), (side + 1) / 2);
            InflateRect(&dot, -1, -1);
            bp_rect(ui, dot, RGB(t->bgra >> 16, t->bgra >> 8, t->bgra), side / 2);
            box.left += side + dp(pic, 8);
        }
    }
    uint32_t ink = t->notice ? p->tint : sampled ? p->text : p->secondary;
    bp_text(ui, box, value, native_color(ink), viewer_font_px(pic->bar.dpi, false),
            false, sampled ? DT_LEFT : DT_CENTER);
}

static void paint_toolbar(HDC target, RECT row, const Picture *pic) {
    const Toolbar *t = &pic->tools;
    const NativePalette *p = &viewer_theme;
    BloodPaint ui;
    bp_begin(&ui, row, native_color(p->card));
    bp_rect(&ui, (RECT){row.left, row.bottom - 1, row.right, row.bottom}, native_color(p->shell), 0);
    int mid = (row.top + row.bottom) / 2;
    int strong = viewer_font_px(pic->bar.dpi, true);
    if (pic->fullscreen && pic->title && *pic->title) {
        RECT name = viewer_title_box(pic, row);
        if (name.right - name.left >= dp(pic, 90) && RectVisible(target, &name))
            bp_text(&ui, name, pic->title, native_color(p->text), strong, true, DT_CENTER);
    }

    // Keep the group surface continuous. Only the hovered segment lights up.
    for (size_t g = 0; g < ARRAYSIZE(tool_groups); ++g) {
        Tool first = tool_groups[g].first, last = tool_groups[g].last;
        RECT group = t->bounds[first];
        group.right = t->bounds[last].right;
        if (IsRectEmpty(&group) || !RectVisible(target, &group)) continue;
        bp_button(&ui, group, BP_NEUTRAL, BP_IDLE);
    }
    RECT colors = t->bounds[TOOL_SAMPLE];
    colors.right = t->bounds[TOOL_FORMAT].right;
    if (RectVisible(target, &colors)) {
        bp_button(&ui, colors, BP_NEUTRAL, BP_IDLE);
        int split = t->bounds[TOOL_FORMAT].left, half = dp(pic, 8);
        bp_rect(&ui, (RECT){split, mid - half, split + 1, mid + half}, native_color(p->key_rim), 0);
    }

    bool collapsed_active = false;
    for (Tool i = TOOL_OUT; i < TOOL_COUNT; ++i) {
        RECT box = t->bounds[i];
        bool active = tool_active(pic, i);
        if (IsRectEmpty(&box)) {
            if (active) collapsed_active = true;
            continue;
        }
        if (i == TOOL_MORE) active = collapsed_active;
        BloodButtonState state = tool_state(t, i);
        float hover = t->hover_phase[i], press = t->press_phase[i];
        bool visible = RectVisible(target, &box);
        if (!visible && !active && state == BP_IDLE) continue;
        bool standalone = i == TOOL_PICK || i == TOOL_SCREEN || i == TOOL_CLOSE || i == TOOL_MORE;
        if (standalone) {
            // A button's shadow also contributes to a neighbouring swatch-only repaint.
            BloodButtonTone tone = i == TOOL_CLOSE ? BP_DANGER : active ? BP_PRIMARY : BP_NEUTRAL;
            bp_button(&ui, box, tone, state);
        }
        if (!visible) continue;
        if (!standalone && (active || state != BP_IDLE)) {
            RECT inset = box;
            InflateRect(&inset, -dp(pic, 3), -dp(pic, 3));
            if (active) bp_button(&ui, inset, BP_PRIMARY, state);
            else {
                int shrink = (int)round((1 - hover) * dp(pic, 3));
                InflateRect(&inset, -shrink, -shrink);
                uint32_t face = native_mix(p->key_top, p->hover, hover);
                bp_rect(&ui, inset, native_color(native_mix(face, p->press, press)),
                        (inset.bottom - inset.top) / 2);
            }
        }
        // Keep just two mask colors per glyph in the shared icon atlas.
        COLORREF fg = native_color(active || hover > .4f ? p->text : p->secondary);
        const BYTE *mask = tool_icon(i, pic->fullscreen);
        if (mask) {
            int size = dp(pic, i == TOOL_CLOSE ? 16 : 18) + (int)round(hover * dp(pic, 1) - press * dp(pic, 3));
            paint_mask(&ui, mask, (box.left + box.right) / 2, mid, size, fg);
        } else if (i == TOOL_ACTUAL) {
            bp_label(&ui, box, L"100%", native_color(p->text), strong, BP_CAP | BP_SEMIBOLD | DT_CENTER);
        } else if (i == TOOL_FORMAT) {
            int icon = dp(pic, 16);
            box.left += dp(pic, 10);
            box.right -= dp(pic, 10);
            paint_mask(&ui, icon_down_small_fill, box.right - icon / 2, mid, icon, fg);
            box.right -= icon + dp(pic, 2);
            bp_label(&ui, box, color_names[t->format], native_color(p->text), strong, BP_CAP | BP_SEMIBOLD | DT_LEFT);
        } else if (i == TOOL_SAMPLE) {
            paint_sample(&ui, box, pic);
        }
    }
    (void)bp_finish(&ui, target);
}
