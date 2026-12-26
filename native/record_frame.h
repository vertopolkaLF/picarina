// Owned by the session bar. A hollow region leaves the desktop untouched,
// including on systems where the compositor cannot exclude a window.
static const wchar_t frame_class[] = L"Picarina.RecordingFrame";

static LRESULT CALLBACK record_frame_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT r;
        GetClientRect(hwnd, &r);
        HBRUSH brush = GetStockObject(DC_BRUSH);
        SetDCBrushColor(dc, RGB(32, 20, 27));
        FrameRect(dc, &r, brush);
        InflateRect(&r, -1, -1);
        SetDCBrushColor(dc, GetWindowLongPtrW(hwnd, GWLP_USERDATA) == 2
            ? RGB(251, 191, 36) : RGB(255, 78, 88));
        FillRect(dc, &r, brush); // clipped to the ring by USER32
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND create_record_frame(HWND owner) {
    WNDCLASSW cls = {0};
    cls.hInstance = GetModuleHandleW(NULL);
    cls.lpfnWndProc = record_frame_proc;
    cls.lpszClassName = frame_class;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return NULL;
    HWND frame = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED |
        WS_EX_TRANSPARENT | WS_EX_TOPMOST, frame_class, L"", WS_POPUP, 0, 0, 1, 1,
        owner, NULL, cls.hInstance, NULL);
    if (!frame) return NULL;
    if (!SetLayeredWindowAttributes(frame, 0, 255, LWA_ALPHA) || !SetPropW(owner, frame_class, frame)) {
        DestroyWindow(frame);
        return NULL;
    }
    if (SetWindowDisplayAffinity(frame, WDA_EXCLUDEFROMCAPTURE))
        SetPropW(frame, L"Picarina.NoCapture", (HANDLE)(uintptr_t)1);
    return frame;
}

static RECT record_frame_bounds(RECT area, RECT monitor, int thickness, bool excluded) {
    RECT outer = area;
    InflateRect(&outer, thickness, thickness);
    // Only move an edge inside the capture if Windows hides it from capture.
    // Do not clip a selection spanning multiple monitors to a single screen.
    if (excluded) {
        if (area.left >= monitor.left && outer.left < monitor.left) outer.left = monitor.left;
        if (area.top >= monitor.top && outer.top < monitor.top) outer.top = monitor.top;
        if (area.right <= monitor.right && outer.right > monitor.right) outer.right = monitor.right;
        if (area.bottom <= monitor.bottom && outer.bottom > monitor.bottom) outer.bottom = monitor.bottom;
    }
    return outer;
}

static bool record_frame_region(HWND frame, int w, int h, int thickness) {
    HRGN ring = CreateRectRgn(0, 0, w, h);
    HRGN hole = CreateRectRgn(thickness, thickness, w - thickness, h - thickness);
    bool ok = ring && hole && CombineRgn(ring, ring, hole, RGN_DIFF) != ERROR &&
              SetWindowRgn(frame, ring, FALSE);
    if (hole) DeleteObject(hole);
    if (!ok && ring) DeleteObject(ring);
    return ok;
}

void pp_win_record_frame(uint64_t handle, uint64_t target, int32_t x, int32_t y, int32_t w, int32_t h, int32_t status) {
    HWND owner = (HWND)(uintptr_t)handle, window = (HWND)(uintptr_t)target;
    HWND frame = (HWND)GetPropW(owner, frame_class);
    RECT area = {x, y, x + w, y + h};
    if (!status || (window && (IsIconic(window) || FAILED(DwmGetWindowAttribute(
            window, DWMWA_EXTENDED_FRAME_BOUNDS, &area, sizeof(area)))))) {
        if (frame) DestroyWindow(RemovePropW(owner, frame_class));
        return;
    }
    if (!frame) frame = create_record_frame(owner);
    if (!frame) return;
    int thickness = 1 + MulDiv(2, GetDpiForWindow(owner), 96);
    MONITORINFO first = {0}, last = {0};
    first.cbSize = last.cbSize = sizeof(first);
    POINT a = {area.left, area.top}, b = {area.right - 1, area.bottom - 1};
    GetMonitorInfoW(MonitorFromPoint(a, MONITOR_DEFAULTTONEAREST), &first);
    GetMonitorInfoW(MonitorFromPoint(b, MONITOR_DEFAULTTONEAREST), &last);
    RECT screen;
    UnionRect(&screen, &first.rcMonitor, &last.rcMonitor);
    RECT outer = record_frame_bounds(area, screen, thickness, GetPropW(frame, L"Picarina.NoCapture") != NULL);
    RECT old;
    GetWindowRect(frame, &old);
    bool moved = !EqualRect(&old, &outer);
    bool changed = GetWindowLongPtrW(frame, GWLP_USERDATA) != status;
    if (!moved && !changed) return;
    int width = outer.right - outer.left, height = outer.bottom - outer.top;
    if (moved && (width <= 2 * thickness || height <= 2 * thickness ||
            !record_frame_region(frame, width, height, thickness))) {
        DestroyWindow(RemovePropW(owner, frame_class));
        return;
    }
    SetWindowLongPtrW(frame, GWLP_USERDATA, status);
    if (moved) SetWindowPos(frame, HWND_TOPMOST, outer.left, outer.top, width, height,
                            SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    RedrawWindow(frame, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
}
