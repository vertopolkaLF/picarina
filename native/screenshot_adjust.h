#pragma once

enum { SHOT_LEFT = 1, SHOT_RIGHT = 2, SHOT_TOP = 4, SHOT_BOTTOM = 8, SHOT_MOVE = 16 };

static LONG shot_clamp(LONG v, LONG lo, LONG hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

static unsigned shot_grip(RECT r, POINT p, int padding) {
    RECT padded = r;
    InflateRect(&padded, padding, padding);
    if (!PtInRect(&padded, p)) return 0;
    unsigned grip = 0;
    if (abs(p.x-r.left) <= padding) grip |= SHOT_LEFT;
    else if (abs(p.x-r.right) <= padding) grip |= SHOT_RIGHT;
    if (abs(p.y-r.top) <= padding) grip |= SHOT_TOP;
    else if (abs(p.y-r.bottom) <= padding) grip |= SHOT_BOTTOM;
    return grip ? grip : SHOT_MOVE;
}

static RECT shot_move(RECT r, unsigned grip, int dx, int dy, int w, int h) {
    if (grip == SHOT_MOVE) {
        OffsetRect(&r, shot_clamp(dx, -r.left, w-r.right), shot_clamp(dy, -r.top, h-r.bottom));
    } else {
        if (grip & SHOT_LEFT) r.left = shot_clamp(r.left+dx, 0, r.right-1);
        if (grip & SHOT_RIGHT) r.right = shot_clamp(r.right+dx, r.left+1, w);
        if (grip & SHOT_TOP) r.top = shot_clamp(r.top+dy, 0, r.bottom-1);
        if (grip & SHOT_BOTTOM) r.bottom = shot_clamp(r.bottom+dy, r.top+1, h);
    }
    return r;
}

static void shot_handle(HDC dc, int x, int y, const Screenshot *s) {
    int d = (s->ui.unit+1)/2;
    RECT box = {x - d, y - d, x + d + 1, y + d + 1};
    SetDCBrushColor(dc, native_color(s->ui.palette.deep));
    FillRect(dc, &box, GetStockObject(DC_BRUSH));
    InflateRect(&box, -1, -1);
    SetDCBrushColor(dc, native_color(s->ui.palette.tint));
    FillRect(dc, &box, GetStockObject(DC_BRUSH));
}

static void shot_handles(HDC dc, RECT r, const Screenshot *s) {
    for (int j = 0; j <= 2; ++j) for (int i = 0; i <= 2; ++i) {
        if (i == 1 && j == 1) continue;
        int x = r.left+(r.right-r.left)*i/2, y = r.top+(r.bottom-r.top)*j/2;
        shot_handle(dc, x, y, s);
    }
}

static LONG shot_zoom_offset(LONG delta) {
    // GDI stretches each source pixel into a half-open ten-pixel cell.
    return delta >= 0 ? delta / 10 : (delta - 9) / 10;
}

static void shot_sync_pointer(HWND hwnd, const Screenshot *s) {
#ifndef PP_SHOT_TEST
    if (GetForegroundWindow() == hwnd) {
        SetCursor(LoadCursorW(NULL, IDC_CROSS));
        SetCursorPos(s->x + s->pointer.x, s->y + s->pointer.y);
    }
#else
    (void)hwnd; (void)s;
#endif
}

static POINT shot_point(const Screenshot *s, POINT raw) {
    if (s->zoomed) {
        raw.x = s->zoom_anchor.x + shot_zoom_offset(raw.x - s->zoom_anchor.x);
        raw.y = s->zoom_anchor.y + shot_zoom_offset(raw.y - s->zoom_anchor.y);
    } else if (s->precise) {
        raw.x = s->precision_anchor.x + (raw.x - s->precision_anchor.x) / 4;
        raw.y = s->precision_anchor.y + (raw.y - s->precision_anchor.y) / 4;
    }
    return (POINT){shot_clamp(raw.x, 0, s->w-1), shot_clamp(raw.y, 0, s->h-1)};
}

static void shot_motion(HWND hwnd, Screenshot *s, POINT p, WPARAM keys) {
    if (s->fixed) {
        s->pointer = p;
        if (s->grip) {
            s->region = shot_move(s->original_region, s->grip, p.x-s->anchor.x, p.y-s->anchor.y, s->w, s->h);
        }
        unsigned grip = s->grip ? s->grip : shot_grip(s->region, p, s->ui.unit);
        LPCWSTR cursor = grip == SHOT_MOVE ? IDC_SIZEALL : !grip ? IDC_CROSS :
            grip == SHOT_LEFT || grip == SHOT_RIGHT ? IDC_SIZEWE :
            grip == SHOT_TOP || grip == SHOT_BOTTOM ? IDC_SIZENS :
            grip == (SHOT_TOP|SHOT_LEFT) || grip == (SHOT_BOTTOM|SHOT_RIGHT) ? IDC_SIZENWSE : IDC_SIZENESW;
        SetCursor(LoadCursorW(NULL, cursor));
        InvalidateRect(hwnd, NULL, FALSE);
        return;
    }
    if (!s->precise && s->pressed && s->dragging && (keys & MK_CONTROL)) {
        int dx = shot_clamp(p.x-s->pointer.x, -s->anchor.x, s->w-1-s->anchor.x);
        int dy = shot_clamp(p.y-s->pointer.y, -s->anchor.y, s->h-1-s->anchor.y);
        s->anchor.x += dx; s->anchor.y += dy;
        p.x = s->pointer.x+dx; p.y = s->pointer.y+dy;
        InvalidateRect(hwnd, NULL, FALSE);
    }
    bool square = s->pressed && (keys & MK_SHIFT);
    if (s->square || square || s->zoomed) InvalidateRect(hwnd, NULL, FALSE);
    s->square = square;
    shot_hover(hwnd, s, p);
}

static void shot_zoom_frame(HDC dc, const Screenshot *s, RECT r) {
    int x = s->zoom_anchor.x, y = s->zoom_anchor.y;
    int left = x-(x+9)/10, top = y-(y+9)/10;
    int w = x + (s->w-1-x)/10 + 1 - left;
    int h = y + (s->h-1-y)/10 + 1 - top;
    int dx = x - 10*(x-left), dy = y - 10*(y-top);
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchBlt(dc, dx, dy, w*10, h*10, s->original.dc, left, top, w, h, SRCCOPY);
    if (!IsRectEmpty(&r)) {
        RECT scaled = {x+(r.left-x)*10, y+(r.top-y)*10, x+(r.right-x)*10, y+(r.bottom-y)*10};
        shot_frame(dc, scaled, &s->ui.palette);
    }
    int cx = x+(s->pointer.x-x)*10, cy = y+(s->pointer.y-y)*10;
    RECT cell = {cx,cy,cx+10,cy+10};
    SetDCBrushColor(dc, RGB(255,255,255));
    FrameRect(dc, &cell, GetStockObject(DC_BRUSH));
    InflateRect(&cell, 1, 1);
    SetDCBrushColor(dc, 0);
    FrameRect(dc, &cell, GetStockObject(DC_BRUSH));
}

static bool shot_nudge(HWND hwnd, Screenshot *s, WPARAM key) {
    int dx = (key == VK_RIGHT || key == 'D') - (key == VK_LEFT || key == 'A');
    int dy = (key == VK_DOWN || key == 'S') - (key == VK_UP || key == 'W');
    if (!dx && !dy) return false;
    int step = GetKeyState(VK_SHIFT) & 0x8000 ? 10 : 1;
    if (s->fixed) {
        unsigned grip = (GetKeyState(VK_CONTROL) & 0x8000) ? SHOT_RIGHT | SHOT_BOTTOM : SHOT_MOVE;
        s->region = shot_move(s->region, grip, dx*step, dy*step, s->w, s->h);
        InvalidateRect(hwnd, NULL, FALSE);
    } else {
        POINT p = {shot_clamp(s->pointer.x+dx*step, 0, s->w-1), shot_clamp(s->pointer.y+dy*step, 0, s->h-1)};
        shot_hover(hwnd, s, p);
        if (s->zoomed) s->zoom_anchor = p;
        if (s->precise) s->precision_anchor = p;
        shot_sync_pointer(hwnd, s);
        InvalidateRect(hwnd, NULL, FALSE);
    }
    return true;
}
