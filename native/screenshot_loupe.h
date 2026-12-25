#pragma once

static void shot_init_loupe(Screenshot *s) {
    const size_t side = SHOT_CELLS * SHOT_MAX_ZOOM;
    s->lens_pixels = malloc(side * side * sizeof(*s->lens_pixels));
    LOGBRUSH brush = {BS_SOLID, RGB(255, 126, 40), 0};
    DWORD pattern[] = {2, 2};
    s->guides = ExtCreatePen(PS_COSMETIC | PS_USERSTYLE, 1, &brush, ARRAYSIZE(pattern), pattern);
}

static void shot_guides(HDC dc, const Screenshot *s) {
    if (!s->guides) return;
    HGDIOBJ old = SelectObject(dc, s->guides);
    // The system crosshair already marks the center.
    int x = s->pointer.x, y = s->pointer.y;
    if (x > 10) { MoveToEx(dc, 0, y, NULL); LineTo(dc, x - 10, y); }
    if (x + 10 < s->w) { MoveToEx(dc, x + 10, y, NULL); LineTo(dc, s->w, y); }
    if (y > 10) { MoveToEx(dc, x, 0, NULL); LineTo(dc, x, y - 10); }
    if (y + 10 < s->h) { MoveToEx(dc, x, y + 10, NULL); LineTo(dc, x, s->h); }
    SelectObject(dc, old);
}

// Place the lens and its readout as one unit. Prefer a clear quadrant over
// covering a small control, but don't oscillate between sides in a large window.
static RECT shot_loupe_bounds(POINT p, RECT monitor, RECT help, RECT target, int u) {
    int d = SHOT_CELLS * shot_zoom(monitor);
    int readout = (IsRectEmpty(&target) ? 17 : 22)*u;
    int w = d > readout ? d : readout;
    int h = d + (IsRectEmpty(&target) ? 5 : 7)*u;
    if (w > monitor.right-monitor.left || h > monitor.bottom-monitor.top) return (RECT){0};
    RECT best = {0};
    int score = -1;
    for (int i = 0; i < 4; ++i) {
        int x = i & 1 ? p.x - 2*u - w : p.x + 2*u;
        int y = i & 2 ? p.y - 2*u - h : p.y + 2*u;
        RECT box = {x, y, x + w, y + h}, overlap;
        // Keep the whole control visible even when the cursor is in its center.
        if (IntersectRect(&overlap, &box, &target)) {
            int dy = i & 2 ? target.top-u-box.bottom : target.bottom+u-box.top;
            int dx = i & 1 ? target.left-u-box.right : target.right+u-box.left;
            if (abs(dy) <= 8*u && box.top+dy >= monitor.top && box.bottom+dy <= monitor.bottom)
                OffsetRect(&box, 0, dy);
            else if (abs(dx) <= 8*u && box.left+dx >= monitor.left && box.right+dx <= monitor.right)
                OffsetRect(&box, dx, 0);
        }
        // On narrow or heavily scaled displays one axis may need to overlap
        // the cursor, as long as the other axis still leaves room.
        if (box.left < monitor.left) OffsetRect(&box, monitor.left-box.left, 0);
        if (box.right > monitor.right) OffsetRect(&box, monitor.right-box.right, 0);
        if (box.top < monitor.top) OffsetRect(&box, 0, monitor.top-box.top);
        if (box.bottom > monitor.bottom) OffsetRect(&box, 0, monitor.bottom-box.bottom);
        RECT safe = box;
        InflateRect(&safe, u, u);
        if (PtInRect(&safe, p)) continue;
        bool clear = (p.x < safe.left || p.x >= safe.right) && (p.y < safe.top || p.y >= safe.bottom);
        int rank = (IntersectRect(&overlap, &box, &help) ? 0 : 2) +
                   (IntersectRect(&overlap, &box, &target) ? 0 : 1);
        rank = rank * 2 + clear;
        if (rank > score) { best = box; score = rank; }
        if (score == 7) break;
    }
    return best;
}

// The frozen frame is a top-down BGRX DIB. Sample it directly so the lens
// never magnifies the dimming, selection outline, or its own previous frame.
static void shot_loupe_pixels(const Screenshot *s, int scale) {
    int side = SHOT_CELLS * scale, mid = SHOT_CELLS / 2;
    for (int row = 0; row < SHOT_CELLS; ++row) {
        int y = s->pointer.y + row - mid;
        uint32_t *line = s->lens_pixels + row * scale * side;
        for (int col = 0; col < SHOT_CELLS; ++col) {
            int x = s->pointer.x + col - mid;
            uint32_t c = x >= 0 && x < s->w && y >= 0 && y < s->h
                ? s->original.pixels[y * s->w + x] & 0xffffffu : 0x171d29u;
            if ((row == mid) != (col == mid)) {
                // Tint the two axes amber but preserve the actual center color.
                c = ((c >> 1) & 0x7f7f7fu) + ((c >> 2) & 0x3f3f3fu) + 0x401c04u;
            }
            uint32_t grid = c - ((c >> 3) & 0x1f1f1fu);
            for (int i = 0; i < scale; ++i) {
                line[col * scale + i] = grid;
                line[side + col * scale + i] = i ? c : grid;
            }
        }
        for (int i = 2; i < scale; ++i)
            memcpy(line + i * side, line + side, (size_t)side * sizeof(*line));
    }
}

static void shot_loupe(HDC dc, const Screenshot *s, RECT monitor, RECT help, RECT target, int u) {
    if (!s->lens_pixels) return;
    RECT box = shot_loupe_bounds(s->pointer, monitor, help, target, u);
    if (IsRectEmpty(&box)) return;
    int scale = shot_zoom(monitor), d = SHOT_CELLS * scale;
    int x = box.left + (box.right - box.left - d)/2, y = box.top;
    HRGN circle = CreateEllipticRgn(x, y, x + d, y + d);
    if (!circle) return;
    shot_loupe_pixels(s, scale);
    BITMAPINFO info = {0};
    info.bmiHeader = (BITMAPINFOHEADER){.biSize = sizeof(BITMAPINFOHEADER), .biWidth = d,
        .biHeight = -d, .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB};
    int saved = SaveDC(dc);
    ExtSelectClipRgn(dc, circle, RGN_AND);
    SetDIBitsToDevice(dc, x, y, d, d, 0, 0, 0, d, s->lens_pixels, &info, DIB_RGB_COLORS);
    HBRUSH brush = GetStockObject(DC_BRUSH);
    SetDCBrushColor(dc, RGB(26, 29, 36));
    FrameRgn(dc, circle, brush, 2, 2);
    SetDCBrushColor(dc, RGB(150, 156, 168));
    FrameRgn(dc, circle, brush, 1, 1);
    DeleteObject(circle);

    int start = (d - scale) / 2;
    RECT pixel = {x + start, y + start, x + start + scale, y + start + scale};
    SetDCBrushColor(dc, RGB(255, 255, 255));
    FrameRect(dc, &pixel, brush);
    InflateRect(&pixel, 1, 1);
    SetDCBrushColor(dc, RGB(12, 18, 28));
    FrameRect(dc, &pixel, brush);
    RestoreDC(dc, saved);

    bool selected = !IsRectEmpty(&target);
    wchar_t coords[48];
    swprintf(coords, ARRAYSIZE(coords), L"X  %ld     Y  %ld", s->pointer.x + s->x, s->pointer.y + s->y);
    int width = selected ? 22*u : 17*u;
    int left = box.left + (box.right - box.left - width)/2;
    RECT label = {left, y + d + u, left + width, box.bottom};
    shot_box(dc, label, u, RGB(24, 27, 34), RGB(68, 73, 84));
    if (selected) {
        wchar_t dims[48];
        swprintf(dims, ARRAYSIZE(dims), L"%ld x %ld px", target.right-target.left, target.bottom-target.top);
        const wchar_t *kind = shot_label(s);
        int k = shot_width(dc, kind), size = shot_width(dc, dims);
        int start = left + (width - k - size - u)/2;
        RECT row = {start, label.top + u/2, start + k, label.top + 7*u/2};
        shot_text(dc, row, kind, RGB(255, 176, 103));
        row.left = row.right + u;
        row.right = row.left + size;
        shot_text(dc, row, dims, RGB(246, 247, 250));
        label.top += 3*u;
        label.bottom -= u/2;
    }
    shot_text(dc, label, coords, RGB(184, 193, 209));
}
