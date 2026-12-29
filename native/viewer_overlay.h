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

static bool create_overlay(Overlay *o, int w, int h) {
    BITMAPINFO info = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER),
        .biWidth = w, .biHeight = -h, .biPlanes = 1, .biBitCount = 32}};
    o->dc = CreateCompatibleDC(NULL);
    o->bitmap = CreateDIBSection(o->dc, &info, DIB_RGB_COLORS, (void **)&o->bits, NULL, 0);
    if (!o->dc || !o->bitmap || !(o->old = SelectObject(o->dc, o->bitmap))) {
        release_overlay(o);
        return false;
    }
    o->w = w;
    o->h = h;
    return true;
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

static bool paint_overlay(HWND hwnd, Picture *pic, RECT dirty, bool zoom_dirty, bool pan_only) {
    Overlay *o = &pic->overlay;
    RECT client;
    GetClientRect(hwnd, &client);
    if (IsIconic(hwnd) || IsRectEmpty(&client)) return false;
    if (client.right != o->w || client.bottom != o->h) {
        release_overlay(o);
        if (!create_overlay(o, client.right, client.bottom)) goto fallback;
        dirty = client;
    }
    if (!IntersectRect(&dirty, &client, &dirty)) return false;
    RECT area = image_area(hwnd, pic);
    Span x, y;
    image_spans(pic, area, &x, &y);
    RECT image = {x.pos, y.pos, x.pos + x.length, y.pos + y.length};
    IntersectRect(&image, &area, &image);
    // Pan, zoom and animation invalidate the canvas. Include vacated pixels
    // from the last presentation, even when several input events coalesced.
    if (!EqualRect(&area, &client) && EqualRect(&dirty, &area) && !IsRectEmpty(&o->image) && !IsRectEmpty(&image))
        UnionRect(&dirty, &o->image, &image);
    // With both frames fully visible, a pure translation has exactly the
    // same GDI sampling grid. Reuse it instead of filtering the source again.
    bool entire = x.first == 0 && y.first == 0 &&
        x.count == (int)pic->w && y.count == (int)pic->h &&
        image.right - image.left == x.length && image.bottom - image.top == y.length;
    bool moved = pan_only && entire && o->entire_image &&
        o->image.right - o->image.left == x.length && o->image.bottom - o->image.top == y.length &&
        BitBlt(o->dc, image.left, image.top, x.length, y.length,
               o->dc, o->image.left, o->image.top, SRCCOPY);
    bool drawn = moved, opaque_image = moved;
    if (!moved) {
        int saved = SaveDC(o->dc);
        IntersectClipRect(o->dc, dirty.left, dirty.top, dirty.right, dirty.bottom);
        drawn = paint_frame(hwnd, o->dc, pic, &opaque_image);
        RestoreDC(o->dc, saved);
    }
    RECT slot = {0};
    if (zoom_dirty && dirty.bottom < client.bottom) {
        RECT row = client;
        row.top = row.bottom - dp(pic, 34);
        slot = zoom_slot(row, &pic->bar);
        int saved = SaveDC(o->dc);
        IntersectClipRect(o->dc, slot.left, slot.top, slot.right, slot.bottom);
        paint_status(o->dc, row, &pic->bar, view_scale(pic, image_area(hwnd, pic)));
        RestoreDC(o->dc, saved);
    }
    GdiFlush();

    // GDI does not preserve alpha. Mark the image and controls opaque,
    // leaving only the surrounding empty canvas translucent.
    for (int j = slot.top; j < slot.bottom; ++j) {
        DWORD *line = o->bits + (size_t)j * o->w;
        for (int i = slot.left; i < slot.right; ++i) line[i] |= 0xFF000000u;
    }
    int left = view_max(dirty.left, view_min(dirty.right, image.left));
    int right = view_max(left, view_min(dirty.right, image.right));
    for (int j = dirty.top; j < dirty.bottom; ++j) {
        DWORD *line = o->bits + (size_t)j * o->w;
        int begin = dirty.left, end = dirty.right;
        if (j >= area.top && j < area.bottom) {
            begin = left;
            end = j >= image.top && j < image.bottom ? right : left;
        }
        for (int i = dirty.left; i < begin; ++i) line[i] = 0xD0000000u;
        if (!opaque_image || j < area.top || j >= area.bottom)
            for (int i = begin; i < end; ++i) line[i] |= 0xFF000000u;
        int margin = j >= area.top && j < area.bottom ? view_min(dirty.right, area.right) : dirty.right;
        for (int i = end; i < margin; ++i) line[i] = 0xD0000000u;
        for (int i = view_max(dirty.left, margin); i < dirty.right; ++i) line[i] |= 0xFF000000u;
    }
    SIZE size = {o->w, o->h};
    POINT origin = {0};
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    o->image = image;
    o->entire_image = entire;
    if (!IsRectEmpty(&slot)) UnionRect(&dirty, &dirty, &slot);
    if (!EqualRect(&dirty, &client)) {
        UPDATELAYEREDWINDOWINFO update = {.cbSize = sizeof(update), .psize = &size,
            .hdcSrc = o->dc, .pptSrc = &origin, .pblend = &blend, .dwFlags = ULW_ALPHA,
            .prcDirty = &dirty};
        if (UpdateLayeredWindowIndirect(hwnd, &update)) return drawn;
    }
    if (UpdateLayeredWindow(hwnd, NULL, NULL, &size, o->dc, &origin, 0, &blend, ULW_ALPHA)) return drawn;
fallback:
    // Revert to a normal window if the display cannot present an overlay.
    PostMessageW(hwnd, WM_KEYDOWN, VK_F11, 0);
    return false;
}
