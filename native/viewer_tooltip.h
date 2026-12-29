// One non-activating, click-through surface owned by the viewer. Comctl32
// can still paint its default label after a tooltip's NM_CUSTOMDRAW. Submit
// the finished card in one operation instead, even on the first hover.
static const UINT_PTR tip_timer = 10;
enum { TIP_DELAY = 380, TIP_RESHOW = 80, TIP_TIMEOUT = 8000 };

typedef struct {
    const wchar_t *title, *key, *help;
    int width, height, key_width, shadow, radius, rows;
    // A metadata field holds at most 511 UTF-16 code units.
    wchar_t lines[544];
} TipLayout;

static void tip_wrap(TipLayout *layout, const Picture *pic, const wchar_t *value, int limit) {
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return;
    HGDIOBJ old = SelectObject(dc, pic->bar.font);
    wchar_t *dst = layout->lines;
    int remaining = (int)wcslen(value);
    while (remaining && layout->rows < 32) {
        int n = 0;
        SIZE extent;
        if (!GetTextExtentExPointW(dc, value, remaining, limit, &n, NULL, &extent) || !n) break;
        if (n < remaining) {
            // Prefer a whole word or folder. Long unbroken filenames must
            // still fit, without splitting UTF-16 surrogate pairs.
            for (int i = n; i > n / 2; --i) {
                if (value[i-1] == L' ' || value[i-1] == L'\\' || value[i-1] == L'/') { n = i; break; }
            }
            if (IS_HIGH_SURROGATE(value[n-1])) --n;
        }
        if (!n || dst + n + 1 > layout->lines + ARRAYSIZE(layout->lines)) break;
        wmemcpy(dst, value, n);
        dst[n] = 0;
        layout->width = view_max(layout->width, text_width(dc, dst));
        ++layout->rows;
        dst += n + 1;
        value += n;
        remaining -= n;
    }
    SelectObject(dc, old);
    DeleteDC(dc);
}

// The status font is slightly larger than the 12 dp label and the 11 dp
// keycap. Scale its advances before padding so long translations stay compact.
static int tip_text_width(const Picture *pic, const wchar_t *text, int size) {
    int width = measure_text(NULL, pic->bar.font, text);
    return MulDiv(width, dp(pic, size), viewer_font_px(pic->bar.dpi, false));
}

static TipLayout tip_layout(const Picture *pic, Tool tool, PpLang lang, int available) {
    TipLayout layout = {.shadow = dp(pic, 8), .radius = dp(pic, 9)};
    int pad = dp(pic, 11);
    int limit = view_min(dp(pic, 440), available - 2 * (pad + layout.shadow));
    if (tool == TOOL_COUNT) {
        if (!pic->tools.tip.detail) return layout;
        tip_wrap(&layout, pic, pic->tools.tip.detail, limit - dp(pic, 6));
        if (!layout.rows) return layout;
        layout.width += 2 * pad + dp(pic, 6);
        layout.height = dp(pic, 16) * layout.rows + dp(pic, 16);
        return layout;
    }
    layout.title = tool == TOOL_SCREEN && pic->fullscreen ? tr_viewer_tip_exit_full_screen(lang) : tool_name(tool, lang);
    if (!layout.title) return layout;
    layout.key = tool_shortcut(tool);
    if (tool == TOOL_PIN) layout.help = tr_viewer_tip_pin_help(lang);
    if (tool == TOOL_RULER) layout.help = tr_viewer_tip_ruler_help(lang);
    if (tool == TOOL_PICK) layout.help = tr_viewer_tip_pick_help(lang);
    int width = tip_text_width(pic, layout.title, 12);
    if (layout.key) {
        layout.key_width = view_max(dp(pic, 19), tip_text_width(pic, layout.key, 11) + dp(pic, 12));
        width += layout.key_width + dp(pic, 8);
    } else {
        // Long labels without a keycap lack the inter-column gap that
        // absorbs the difference between GDI and DirectWrite advances.
        width += dp(pic, 7);
    }
    if (layout.help) width = view_max(width, tip_text_width(pic, layout.help, 12) + dp(pic, 7));
    layout.width = view_min(limit, width) + 2 * pad;
    layout.height = dp(pic, layout.help ? 49 : 32);
    return layout;
}

static POINT tip_position(const Picture *pic, const TipLayout *layout, RECT anchor, RECT work) {
    int margin = layout->shadow, gap = dp(pic, 9);
    int left = (anchor.left + anchor.right - layout->width) / 2;
    int top = anchor.bottom + gap;
    if (top + layout->height + margin > work.bottom)
        top = anchor.top - gap - layout->height;
    left = view_max(work.left + margin, view_min(left, work.right - margin - layout->width));
    top = view_max(work.top + margin, view_min(top, work.bottom - margin - layout->height));
    return (POINT){left - margin, top - margin};
}

// The Blood chrome renderer supplies opaque RGB. Only the rounded silhouette
// and the soft shadow need per-pixel alpha on the layered window.
static void tip_alpha(Overlay *image, const TipLayout *l) {
    for (int y = 0; y < image->h; ++y) {
        float dy = fabsf(y + .5f - image->h * .5f) - l->height * .5f + l->radius;
        for (int x = 0; x < image->w; ++x) {
            DWORD *pixel = image->bits + (size_t)y * image->w + x;
            float dx = fabsf(x + .5f - image->w * .5f) - l->width * .5f + l->radius;
            float d = (dx > 0 && dy > 0 ? sqrtf(dx*dx + dy*dy) : fmaxf(dx, dy)) - l->radius;
            if (d <= -.5f) { *pixel |= 0xff000000u; continue; }
            float fill = native_clamp(.5f - d), shadow = native_clamp(1 - d / l->shadow);
            float alpha = fill + (1 - fill) * shadow * shadow * (.22f + .25f * y / image->h);
            *pixel = ((DWORD)(alpha * 255 + .5f) << 24) | native_mix(0, *pixel & 0xffffff, fill);
        }
    }
}

static bool paint_tip(const Picture *pic, const TipLayout *l, Overlay *image) {
    const NativePalette *p = &viewer_theme;
    int pad = l->shadow;
    if (!l->height || !create_overlay(image, l->width + 2 * pad, l->height + 2 * pad)) return false;
    RECT rect = {pad, pad, pad + l->width, pad + l->height};
    BloodPaint paint;
    bp_begin(&paint, (RECT){0, 0, image->w, image->h}, native_color(p->rim));
    native_panel(&paint, rect, p->card, p->floating, p->rim, l->radius);
    InflateRect(&rect, -dp(pic, 11), 0);
    if (l->rows) {
        const wchar_t *line = l->lines;
        rect.top += dp(pic, 8);
        for (int i = 0; i < l->rows; ++i) {
            rect.bottom = rect.top + dp(pic, 16);
            bp_text(&paint, rect, line, native_color(p->text), dp(pic, 12), false, DT_LEFT);
            line += wcslen(line) + 1;
            rect.top = rect.bottom;
        }
    } else {
        RECT title = rect;
        title.bottom = title.top + dp(pic, 32);
        if (l->key) {
            int y = (title.top + title.bottom) / 2, right = rect.right + dp(pic, 3);
            RECT key = {right - l->key_width, y - dp(pic, 9), right, y + dp(pic, 9)};
            bm_keycap(&paint, key, l->key, p, pic->bar.dpi);
            title.right = key.left - dp(pic, 4);
        }
        bp_label(&paint, title, l->title, native_color(p->text), dp(pic, 12), BP_CAP | DT_LEFT);
        if (l->help) {
            rect.top += dp(pic, 23);
            rect.bottom -= dp(pic, 6);
            bp_text(&paint, rect, l->help, native_color(p->secondary), dp(pic, 12), false, DT_LEFT);
        }
    }
    if (!bp_finish(&paint, image->dc) || !GdiFlush()) { release_overlay(image); return false; }
    tip_alpha(image, l);
    return true;
}

static bool show_tip(HWND hwnd, Picture *pic) {
    ViewerTip *tip = &pic->tools.tip;
    RECT anchor = tip->target == TOOL_COUNT ? tip->detail_box : pic->tools.bounds[tip->target];
    if (IsRectEmpty(&anchor)) return false;
    MapWindowPoints(hwnd, NULL, (POINT *)&anchor, 2);
    MONITORINFO monitor = {.cbSize = sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
    RECT work = monitor.rcWork;
    TipLayout layout = tip_layout(pic, tip->target, pp_ui_lang(), work.right - work.left);
    Overlay image = {0};
    if (!paint_tip(pic, &layout, &image)) return false;
    if (!tip->window)
        tip->window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_LAYERED,
            L"STATIC", NULL, WS_POPUP | SS_NOPREFIX, 0, 0, 0, 0, hwnd, NULL, GetModuleHandleW(NULL), NULL);
    POINT pos = tip_position(pic, &layout, anchor, work), origin = {0};
    SIZE size = {image.w, image.h};
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    bool ok = tip->window && UpdateLayeredWindow(tip->window, NULL, &pos, &size, image.dc, &origin, 0, &blend, ULW_ALPHA);
    release_overlay(&image);
    if (ok) {
        SetWindowTextW(tip->window, layout.title ? layout.title : tip->detail);
        ShowWindow(tip->window, SW_SHOWNOACTIVATE);
    }
    return ok;
}

static void dismiss_tip(HWND hwnd, ViewerTip *tip) {
    if (tip->due) KillTimer(hwnd, tip_timer);
    if (tip->visible) ShowWindow(tip->window, SW_HIDE);
    tip->visible = false;
    tip->due = 0;
    tip->target = TOOL_NONE;
}

static void hover_tip(HWND hwnd, Picture *pic, Tool hot, POINT point) {
    ViewerTip *tip = &pic->tools.tip;
    if (tip->detail && PtInRect(&tip->detail_box, point)) hot = TOOL_COUNT;
    if (pic->hidden || pic->pin.active || GetCapture()) hot = TOOL_NONE;
    if (hot == tip->target) return;
    UINT delay = tip->visible ? TIP_RESHOW : TIP_DELAY;
    dismiss_tip(hwnd, tip);
    if (hot && SetTimer(hwnd, tip_timer, delay, NULL)) {
        tip->target = hot;
        tip->due = GetTickCount64() + delay;
    }
}

static void tick_tip(HWND hwnd, Picture *pic) {
    ViewerTip *tip = &pic->tools.tip;
    if (!tip->due) return;
    ULONGLONG now = GetTickCount64();
    if (now < tip->due) {
        SetTimer(hwnd, tip_timer, (UINT)(tip->due - now), NULL);
        return;
    }
    KillTimer(hwnd, tip_timer);
    tip->due = 0;
    if (!tip->visible && !pic->hidden && !pic->pin.active && IsWindowVisible(hwnd) &&
        !IsIconic(hwnd) && !GetCapture() && show_tip(hwnd, pic)) {
        tip->visible = true;
        if (SetTimer(hwnd, tip_timer, TIP_TIMEOUT, NULL)) {
            tip->due = now + TIP_TIMEOUT;
            return;
        }
    }
    // Do not reopen an expired tip until the pointer changes target.
    if (tip->visible) ShowWindow(tip->window, SW_HIDE);
    tip->visible = false;
}
