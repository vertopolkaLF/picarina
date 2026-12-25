// A single per-pixel-alpha window keeps the desktop live behind the dimmed
// margins. No desktop capture and no separate topmost window.
static void release_overlay(Overlay *o) {
    if (o->dc) {
        SelectObject(o->dc, o->old);
        DeleteDC(o->dc);
    }
    if (o->bitmap) DeleteObject(o->bitmap);
    *o = (Overlay){0};
}

static void position_viewer(HWND hwnd, Picture *pic) {
    MONITORINFO m = {.cbSize = sizeof(m)};
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &m)) return;
    RECT target = m.rcMonitor;
    if (!pic->fullscreen) {
        RECT r = {0, 0, dp(pic, 960), dp(pic, 640)};
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, pic->bar.dpi);
        int width = m.rcWork.right - m.rcWork.left, height = m.rcWork.bottom - m.rcWork.top;
        int w = r.right - r.left, h = r.bottom - r.top;
        if (w > width * 9 / 10) w = width * 9 / 10;
        if (h > height * 9 / 10) h = height * 9 / 10;
        target.left = m.rcWork.left + (width - w) / 2;
        target.top = m.rcWork.top + (height - h) / 2;
        target.right = target.left + w;
        target.bottom = target.top + h;
    }
    SetWindowPos(hwnd, NULL, target.left, target.top, target.right - target.left, target.bottom - target.top,
                 SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
    viewer_redraw(hwnd, pic, NULL);
}

static void toggle_screen(HWND hwnd, Picture *pic) {
    if (!pic->pixels) return;
    if (IsZoomed(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    pic->fullscreen = !pic->fullscreen;
    pic->zoom_dirty = false;
    SetRectEmpty(&pic->dirty);
    pic->scale = pic->dx = pic->dy = 0;
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE) & ~(WS_OVERLAPPEDWINDOW | WS_POPUP);
    SetWindowLongPtrW(hwnd, GWL_STYLE, style | (pic->fullscreen ? WS_POPUP : WS_OVERLAPPEDWINDOW));
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, pic->fullscreen ? ex | WS_EX_LAYERED : ex & ~WS_EX_LAYERED);
    if (!pic->fullscreen) release_overlay(&pic->overlay);
    position_viewer(hwnd, pic);
    toolbar_layout(hwnd, pic);
}

static bool paint_overlay(HWND hwnd, Picture *pic, RECT dirty, bool zoom_dirty) {
    Overlay *o = &pic->overlay;
    RECT client;
    GetClientRect(hwnd, &client);
    if (IsIconic(hwnd) || IsRectEmpty(&client)) return false;
    if (client.right != o->w || client.bottom != o->h) {
        release_overlay(o);
        BITMAPINFO info = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER),
            .biWidth = client.right, .biHeight = -client.bottom, .biPlanes = 1, .biBitCount = 32}};
        o->dc = CreateCompatibleDC(NULL);
        o->bitmap = CreateDIBSection(o->dc, &info, DIB_RGB_COLORS, (void **)&o->bits, NULL, 0);
        if (!o->dc || !o->bitmap) goto fallback;
        o->old = SelectObject(o->dc, o->bitmap);
        o->w = client.right;
        o->h = client.bottom;
        dirty = client;
    }
    if (!IntersectRect(&dirty, &client, &dirty)) return false;
    int saved = SaveDC(o->dc);
    IntersectClipRect(o->dc, dirty.left, dirty.top, dirty.right, dirty.bottom);
    bool drawn = paint(hwnd, o->dc, pic);
    RestoreDC(o->dc, saved);
    RECT slot = {0};
    if (zoom_dirty && dirty.bottom < client.bottom) {
        RECT row = client;
        row.top = row.bottom - dp(pic, 34);
        slot = zoom_slot(row, &pic->bar);
        saved = SaveDC(o->dc);
        IntersectClipRect(o->dc, slot.left, slot.top, slot.right, slot.bottom);
        paint_status(o->dc, row, &pic->bar, view_scale(pic, image_area(hwnd, pic)));
        RestoreDC(o->dc, saved);
    }
    GdiFlush();

    // GDI does not preserve alpha. Mark the image and controls opaque,
    // leaving only the surrounding empty canvas translucent.
    RECT area = image_area(hwnd, pic);
    for (int j = slot.top; j < slot.bottom; ++j) {
        DWORD *line = o->bits + (size_t)j * o->w;
        for (int i = slot.left; i < slot.right; ++i) line[i] |= 0xFF000000u;
    }
    Span x, y;
    image_spans(pic, area, &x, &y);
    for (int j = dirty.top; j < dirty.bottom; ++j) {
        DWORD *line = o->bits + (size_t)j * o->w;
        bool margin = j >= area.top && j < area.bottom;
        bool outside = j < y.pos || j >= y.pos + y.length;
        for (int i = dirty.left; i < dirty.right; ++i) {
            if (margin && (outside || i < x.pos || i >= x.pos + x.length)) line[i] = 0xD0000000u;
            else line[i] |= 0xFF000000u;
        }
    }
    SIZE size = {o->w, o->h};
    POINT origin = {0};
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    // Repaint just the damaged pixels above, then submit the complete
    // retained surface. Do not depend on partial compositor updates.
    if (UpdateLayeredWindow(hwnd, NULL, NULL, &size, o->dc, &origin, 0, &blend, ULW_ALPHA)) return drawn;
fallback:
    // Revert to a normal window if the display cannot present an overlay.
    PostMessageW(hwnd, WM_KEYDOWN, VK_F11, 0);
    return false;
}
