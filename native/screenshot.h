#pragma once
#include "screenshot_targets.h"

// Owned by the disposable UI thread. Its regular message pump drives selection,
// so the converter and tray keep processing events while a drag is in progress.
typedef struct {
    HDC dc;
    HBITMAP bitmap;
    uint32_t *pixels;
} ShotSurface;

typedef struct {
    ShotSurface original, shaded;
    int x, y, w, h;
    POINT anchor, pointer;
    bool pressed, dragging, closing, whole;
    ShotWindows windows;
    ShotPath path, native;
    RECT pressed_rect;
    ShotProbe *probe;
    unsigned level;
    bool level_locked, probe_queued;
    HFONT font;
} Screenshot;

// Only the thumbnail crosses the UI event boundary. Never read the clipboard
// back for the notification, since another application may have changed it.
enum { SHOT_PREVIEW = 96 };
static struct {
    unsigned kind, width, height, pw, ph;
    uint8_t rgba[SHOT_PREVIEW * SHOT_PREVIEW * 4];
} shot_result;

static int64_t shot_poll(uint64_t *meta, uint8_t *buf, size_t cap) {
    size_t n = shot_result.pw * shot_result.ph * 4;
    if (n && (!buf || cap < n)) return -(int64_t)n;
    meta[0] = shot_result.kind;
    meta[1] = shot_result.width;
    meta[2] = shot_result.height;
    meta[3] = shot_result.pw;
    meta[4] = shot_result.ph;
    if (n) memcpy(buf, shot_result.rgba, n);
    memset(&shot_result, 0, sizeof(shot_result));
    return (int64_t)n;
}

static bool shot_surface(ShotSurface *s, HDC screen, int w, int h) {
    BITMAPINFO info = {0};
    info.bmiHeader = (BITMAPINFOHEADER){ .biSize = sizeof(BITMAPINFOHEADER), .biWidth = w,
        .biHeight = -h, .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB };
    s->dc = CreateCompatibleDC(screen);
    s->bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, (void **)&s->pixels, NULL, 0);
    return s->dc && s->bitmap && SelectObject(s->dc, s->bitmap);
}

static void shot_free(Screenshot *s) {
    if (s->probe) shot_probe_send(s->probe, NULL);
    if (s->original.dc) DeleteDC(s->original.dc);
    if (s->original.bitmap) DeleteObject(s->original.bitmap);
    if (s->shaded.dc) DeleteDC(s->shaded.dc);
    if (s->shaded.bitmap) DeleteObject(s->shaded.bitmap);
    if (s->font) DeleteObject(s->font);
    free(s);
}

static RECT shot_area(POINT a, POINT b, int w, int h) {
    RECT raw = { a.x < b.x ? a.x : b.x, a.y < b.y ? a.y : b.y,
                 a.x > b.x ? a.x : b.x, a.y > b.y ? a.y : b.y };
    RECT bounds = {0, 0, w, h}, area;
    IntersectRect(&area, &raw, &bounds);
    // The pointer cannot move past the last screen pixel. Allow an edge-to-edge
    // drag to include the bottom row and rightmost column.
    if (!IsRectEmpty(&area)) {
        if (area.right == w - 1) area.right = w;
        if (area.bottom == h - 1) area.bottom = h;
    }
    return area;
}

// Standard bottom-up CF_DIB. GDI's fourth byte is undefined on screen captures,
// so use opaque pixels even for apps that treat BI_RGB as BGRA.
static HGLOBAL shot_dib(const Screenshot *s, RECT area) {
    int w = area.right - area.left, h = area.bottom - area.top;
    if (w <= 0 || h <= 0 || area.left < 0 || area.top < 0 ||
        area.right > s->w || area.bottom > s->h) return NULL;
    size_t bytes = (size_t)w * h * 4;
    if (bytes > PP_MAX_CLIP_BYTES - sizeof(BITMAPINFOHEADER)) return NULL;
    HGLOBAL mem = GlobalAlloc(GHND, sizeof(BITMAPINFOHEADER) + bytes);
    if (!mem) return NULL;
    BITMAPINFOHEADER *header = GlobalLock(mem);
    if (!header) { GlobalFree(mem); return NULL; }
    *header = (BITMAPINFOHEADER){ .biSize = sizeof(*header), .biWidth = w, .biHeight = h,
        .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB, .biSizeImage = (DWORD)bytes };
    uint32_t *dst = (uint32_t *)(header + 1);
    for (int y = area.bottom - 1; y >= area.top; --y) {
        const uint32_t *src = s->original.pixels + y * s->w + area.left;
        for (int x = 0; x < w; ++x) *dst++ = src[x] | 0xff000000u;
    }
    GlobalUnlock(mem);
    return mem;
}

static void shot_preview(const Screenshot *s, RECT area) {
    unsigned w = area.right - area.left, h = area.bottom - area.top;
    unsigned side = w > h ? w : h;
    if (side < SHOT_PREVIEW) side = SHOT_PREVIEW;
    unsigned pw = (w * SHOT_PREVIEW + side - 1) / side;
    unsigned ph = (h * SHOT_PREVIEW + side - 1) / side;
    shot_result.width = w;
    shot_result.height = h;
    shot_result.pw = pw;
    shot_result.ph = ph;
    uint8_t *dst = shot_result.rgba;
    for (unsigned y = 0; y < ph; ++y) {
        unsigned row = (area.top + y * h / ph) * s->w + area.left;
        for (unsigned x = 0; x < pw; ++x) {
            uint32_t p = s->original.pixels[row + x * w / pw];
            *dst++ = (uint8_t)(p >> 16);
            *dst++ = (uint8_t)(p >> 8);
            *dst++ = (uint8_t)p;
            *dst++ = 255;
        }
    }
}

static void shot_copy(HWND owner, const Screenshot *s, RECT area) {
    shot_result.kind = PP_EV_SHOT_FAILED;
    HGLOBAL dib = shot_dib(s, area);
    if (!dib) return;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (OpenClipboard(owner)) {
            bool ok = EmptyClipboard() && SetClipboardData(CF_DIB, dib);
            CloseClipboard();
            if (ok) {
                shot_preview(s, area);
                shot_result.kind = PP_EV_SCREENSHOT;
                return; // Windows owns the DIB.
            }
            break;
        }
        Sleep(20);
    }
    GlobalFree(dib);
}

static RECT shot_monitor(const Screenshot *s) {
    POINT pt = {s->pointer.x + s->x, s->pointer.y + s->y};
    MONITORINFO mi = { .cbSize = sizeof(mi) };
    if (!GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi)) return (RECT){0};
    OffsetRect(&mi.rcMonitor, -s->x, -s->y);
    return mi.rcMonitor;
}

static RECT shot_selection(const Screenshot *s) {
    if (s->dragging) return shot_area(s->anchor, s->pointer, s->w, s->h);
    if (s->pressed) return s->pressed_rect;
    if (!s->path.count) return (RECT){0};
    RECT r = s->path.levels[s->whole ? 0 : s->level].rect;
    OffsetRect(&r, -s->x, -s->y);
    return r;
}

enum { SHOT_PROBE_TIMER = 1 };

static void shot_hover(HWND hwnd, Screenshot *s, POINT p) {
    RECT before = shot_selection(s), monitor = shot_monitor(s);
    bool same_monitor = PtInRect(&monitor, p);
    int help_edge = monitor.top + 11 * MulDiv(8, GetDpiForWindow(hwnd), 96);
    bool move_help = (p.y < help_edge) != (s->pointer.y < help_edge);
    s->pointer = p;
    if (s->pressed) {
        if (abs(p.x - s->anchor.x) >= 3 || abs(p.y - s->anchor.y) >= 3) s->dragging = true;
        if (s->dragging) InvalidateRect(hwnd, NULL, FALSE);
        return;
    }
    POINT physical = {s->x + p.x, s->y + p.y};
    RECT screen = {s->x, s->y, s->x + s->w, s->y + s->h};
    ShotPath next = shot_native_path(&s->windows, physical, screen);
    // Keep a refined hit and the user's chosen level while inside that control.
    bool keep = s->path.count && next.window == s->native.window && next.count && next.count == s->native.count &&
        EqualRect(&s->native.levels[next.count - 1].rect, &next.levels[next.count - 1].rect) &&
        PtInRect(&s->path.levels[s->path.count - 1].rect, physical) &&
        s->path.window == next.window;
    s->native = next;
    if (!keep) {
        s->path = s->native;
        s->level = s->path.count ? s->path.count - 1 : 0;
        s->level_locked = false;
    }
    RECT after = shot_selection(s);
    if (!same_monitor || move_help || !EqualRect(&before, &after)) InvalidateRect(hwnd, NULL, FALSE);
    // Sample the latest position at most once per interval, even during
    // continuous mouse motion. A known leaf cannot reveal a deeper control.
    if (s->probe && s->native.count && !s->level_locked && !s->probe_queued &&
        !(keep && shot_leaf(s->path.levels[s->level].type)))
        s->probe_queued = SetTimer(hwnd, SHOT_PROBE_TIMER, 35, NULL) != 0;
}

static void shot_refine(HWND hwnd, Screenshot *s, LONG serial) {
    if (!s->probe || s->pressed || s->level_locked) return;
    AcquireSRWLockShared(&s->probe->lock);
    ShotPath result = s->probe->reply;
    bool current = s->probe->serial == serial;
    ReleaseSRWLockShared(&s->probe->lock);
    if (!current || !result.count || result.window != s->path.window ||
        !PtInRect(&result.levels[result.count - 1].rect, s->native.point)) return;
    if ((result.point.x != s->native.point.x || result.point.y != s->native.point.y) &&
        !shot_leaf(result.levels[result.count - 1].type)) return;
    if (result.count == s->path.count && !memcmp(s->path.levels, result.levels, result.count * sizeof(ShotTarget))) return;
    s->path = result;
    s->level = result.count - 1;
    InvalidateRect(hwnd, NULL, FALSE);
}

static const wchar_t *shot_label(const Screenshot *s) {
    if (s->dragging) return L"Area";
    if (s->whole || !s->level) return L"Window";
    int type = s->path.levels[s->level].type;
    if (type == UIA_ButtonControlTypeId || type == UIA_SplitButtonControlTypeId) return L"Button";
    if (type == UIA_EditControlTypeId) return L"Text field";
    if (type == UIA_TextControlTypeId) return L"Text";
    if (type == UIA_ImageControlTypeId) return L"Image";
    if (type == UIA_HyperlinkControlTypeId) return L"Link";
    if (type == UIA_TabItemControlTypeId) return L"Tab";
    if (type == UIA_ToolBarControlTypeId) return L"Toolbar";
    if (type == UIA_MenuItemControlTypeId) return L"Menu item";
    if (type == UIA_ListItemControlTypeId || type == UIA_TreeItemControlTypeId) return L"Item";
    if (type == UIA_PaneControlTypeId || type == UIA_GroupControlTypeId) return L"Panel";
    return L"Element";
}

static void shot_box(HDC dc, RECT r, int radius, COLORREF fill, COLORREF line) {
    SetDCBrushColor(dc, fill);
    SetDCPenColor(dc, line);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius * 2, radius * 2);
}

static int shot_width(HDC dc, const wchar_t *text) {
    SIZE size = {0};
    GetTextExtentPoint32W(dc, text, (int)wcslen(text), &size);
    return size.cx;
}

static void shot_text(HDC dc, RECT r, const wchar_t *text, COLORREF color) {
    SetTextColor(dc, color);
    DrawTextW(dc, text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

// A single row of keycaps on the current monitor. Move it out of the way
// near the top edge, and shed the secondary shortcuts on narrow screens.
static RECT shot_help(HDC dc, const Screenshot *s, RECT m, int u) {
    static const struct { const wchar_t *key, *action; } hints[] = {
        {L"Click", L"Copy"}, {L"Drag", L"Area"}, {L"Shift", L"Window"},
        {L"Wheel", L"Level"}, {L"Esc", L"Cancel"}, {L"Space", L"Monitor"}, {L"Enter", L"All screens"}
    };
    int width = u, count = 0, keys[ARRAYSIZE(hints)], labels[ARRAYSIZE(hints)];
    for (int i = 0; i < (int)ARRAYSIZE(hints); ++i) {
        keys[i] = shot_width(dc, hints[i].key) + 2*u;
        labels[i] = shot_width(dc, hints[i].action);
        int add = keys[i] + labels[i] + 3*u;
        if (width + add > m.right - m.left - 4*u) break;
        width += add;
        ++count;
    }
    if (!count) return (RECT){0};
    int x = (m.left + m.right - width) / 2;
    int y = s->pointer.y < m.top + 11*u ? m.bottom - 9*u : m.top + 3*u;
    RECT strip = {x, y, x + width, y + 6*u};
    shot_box(dc, strip, 2*u, RGB(19, 24, 37), RGB(69, 82, 108));
    x += u + u/2;
    for (int i = 0; i < count; ++i) {
        bool active = (i == 2 && s->whole) || (i == 3 && s->level_locked);
        RECT key = {x, y+u, x + keys[i], y+5*u};
        shot_box(dc, key, u, active ? RGB(46, 105, 208) : RGB(37, 47, 68),
                 active ? RGB(126, 183, 255) : RGB(63, 77, 101));
        shot_text(dc, key, hints[i].key, RGB(239, 245, 255));
        x += keys[i] + u;
        shot_text(dc, (RECT){x, y, x + labels[i], y + 6*u}, hints[i].action, RGB(180, 200, 228));
        x += labels[i] + 2*u;
    }
    return strip;
}

static void shot_frame(HDC dc, const Screenshot *s, RECT r, RECT m, RECT strip, int u) {
    const COLORREF blue = RGB(84, 162, 255);
    RECT edge = r;
    InflateRect(&edge, 2, 2);
    SetDCBrushColor(dc, RGB(15, 44, 85));
    FrameRect(dc, &edge, GetStockObject(DC_BRUSH));
    InflateRect(&edge, -1, -1);
    SetDCBrushColor(dc, blue);
    FrameRect(dc, &edge, GetStockObject(DC_BRUSH));
    FrameRect(dc, &r, GetStockObject(DC_BRUSH));
    for (int i = 0; i < 4; ++i) {
        int x = i & 1 ? r.right-1 : r.left, y = i & 2 ? r.bottom-1 : r.top;
        int d = u/2;
        shot_box(dc, (RECT){x-d, y-d, x+d+1, y+d+1}, d, RGB(248, 251, 255), RGB(45, 124, 230));
    }
    wchar_t dimensions[48];
    swprintf(dimensions, ARRAYSIZE(dimensions), L"%ld x %ld px", r.right-r.left, r.bottom-r.top);
    const wchar_t *label = shot_label(s);
    int left = shot_width(dc, label) + 3*u;
    int width = left + shot_width(dc, dimensions) + 3*u, height = 4*u;
    int x = r.left, y = r.top - height - u;
    if (s->dragging) { x = s->pointer.x + 2*u; y = s->pointer.y + 2*u; }
    else if (y < m.top + u) y = r.bottom + u;
    if (x + width > m.right - u) x = m.right - width - u;
    if (x < m.left + u) x = m.left + u;
    if (y + height > m.bottom - u) y = m.bottom - height - 2*u;
    RECT badge = {x, y, x + width, y + height};
    RECT safe = badge;
    InflateRect(&safe, u, u);
    if (PtInRect(&safe, s->pointer)) OffsetRect(&badge, 0, s->pointer.y < m.top + 8*u ? 7*u : -7*u);
    RECT overlap;
    if (IntersectRect(&overlap, &badge, &strip)) {
        int below = r.bottom + u;
        int top = strip.top > (m.top + m.bottom)/2 ? strip.top - height - u :
            (below + height < m.bottom ? below : m.bottom - height - 2*u);
        OffsetRect(&badge, 0, top - badge.top);
    }
    shot_box(dc, badge, u, RGB(16, 27, 47), RGB(77, 139, 221));
    RECT tag = badge;
    tag.right = x + left;
    shot_text(dc, tag, label, RGB(126, 192, 255));
    SetDCBrushColor(dc, RGB(56, 84, 120));
    RECT divider = {tag.right, badge.top + u, tag.right+1, badge.bottom - u};
    FillRect(dc, &divider, GetStockObject(DC_BRUSH));
    badge.left = tag.right;
    shot_text(dc, badge, dimensions, RGB(248, 250, 255));
}

static void shot_paint(HWND hwnd, const Screenshot *s) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT r = shot_selection(s);
    bool selected = !IsRectEmpty(&r);
    if (selected) {
        BitBlt(dc, r.left, r.top, r.right-r.left, r.bottom-r.top, s->original.dc, r.left, r.top, SRCCOPY);
        ExcludeClipRect(dc, r.left, r.top, r.right, r.bottom);
    }
    BitBlt(dc, 0, 0, s->w, s->h, s->shaded.dc, 0, 0, SRCCOPY);
    SelectClipRgn(dc, NULL);
    int unit = MulDiv(8, GetDpiForWindow(hwnd), 96);
    RECT monitor = shot_monitor(s);
    HGDIOBJ old = SelectObject(dc, s->font);
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(DC_PEN));
    SetBkMode(dc, TRANSPARENT);
    RECT strip = s->dragging ? (RECT){0} : shot_help(dc, s, monitor, unit);
    if (!IsRectEmpty(&strip)) ExcludeClipRect(dc, strip.left, strip.top, strip.right, strip.bottom);
    if (selected) shot_frame(dc, s, r, monitor, strip, unit);
    SelectObject(dc, old);
    EndPaint(hwnd, &ps);
}

static void shot_finish(HWND hwnd, Screenshot *s, const RECT *area) {
    if (s->closing) return;
    s->closing = true;
    if (area) shot_copy(hwnd, s, *area);
    else shot_result.kind = PP_EV_SHOT_CANCELLED;
    DestroyWindow(hwnd);
}

static LRESULT CALLBACK shot_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Screenshot *s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_NCDESTROY && s) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (!s->closing) shot_result.kind = PP_EV_SHOT_CANCELLED;
        shot_free(s);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (!s || s->closing) return DefWindowProcW(hwnd, msg, wp, lp);
    POINT p = {(short)LOWORD(lp), (short)HIWORD(lp)};
    switch (msg) {
    case WM_TIMER:
        if (wp == SHOT_PROBE_TIMER) {
            KillTimer(hwnd, SHOT_PROBE_TIMER);
            s->probe_queued = false;
            if (!s->pressed && !s->level_locked && s->probe && s->path.count)
                shot_probe_send(s->probe, &s->native);
        }
        return 0;
    case SHOT_HIT_READY: shot_refine(hwnd, s, (LONG)wp); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: shot_paint(hwnd, s); return 0;
    case WM_LBUTTONDOWN:
        if (p.x != s->pointer.x || p.y != s->pointer.y) shot_hover(hwnd, s, p);
        s->anchor = p;
        s->pressed_rect = shot_selection(s);
        s->pressed = true;
        s->dragging = false;
        KillTimer(hwnd, SHOT_PROBE_TIMER);
        s->probe_queued = false;
        SetCapture(hwnd);
        return 0;
    case WM_MOUSEMOVE:
        if (p.x != s->pointer.x || p.y != s->pointer.y) shot_hover(hwnd, s, p);
        return 0;
    case WM_MOUSEWHEEL:
        if (!s->pressed && !s->whole && s->path.count) {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (delta > 0 && s->level) --s->level;
            if (delta < 0 && s->level + 1 < s->path.count) ++s->level;
            s->level_locked = s->level + 1 < s->path.count;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (s->pressed) {
            shot_hover(hwnd, s, p);
            RECT r = shot_selection(s);
            s->pressed = s->dragging = false;
            ReleaseCapture();
            if (!IsRectEmpty(&r)) shot_finish(hwnd, s, &r);
            else { shot_hover(hwnd, s, p); InvalidateRect(hwnd, NULL, FALSE); }
        }
        return 0;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (wp == VK_SHIFT && s->whole) {
            s->whole = false;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (wp == VK_SHIFT && !s->whole && !s->pressed) {
            s->whole = true;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (wp == VK_ESCAPE) { shot_finish(hwnd, s, NULL); return 0; }
        if ((wp == VK_SPACE || wp == VK_RETURN) && !(lp & (1L << 30))) {
            RECT r = wp == VK_SPACE ? shot_monitor(s) : (RECT){0, 0, s->w, s->h};
            shot_finish(hwnd, s, &r);
            return 0;
        }
        break;
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE) break;
        shot_finish(hwnd, s, NULL);
        return 0;
    case WM_CAPTURECHANGED:
        if (!s->pressed) break;
        // fall through
    case WM_CANCELMODE:
    case WM_RBUTTONDOWN:
    case WM_DISPLAYCHANGE:
    case WM_CLOSE:
        shot_finish(hwnd, s, NULL);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Hide our transient result cards only for the screen read. A card still
// waiting for its first paint is already cloaked and must stay that way.
static BOOL CALLBACK shot_cloak_card(HWND hwnd, LPARAM hide) {
    if (!GetPropW(hwnd, L"Picarina.Card")) return TRUE;
    BOOL cloak = hide != 0;
    if (hide) {
        DWORD cloaked;
        if (!IsWindowVisible(hwnd) ||
            FAILED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) ||
            cloaked || !SetPropW(hwnd, L"Picarina.ShotHidden", (HANDLE)(uintptr_t)1)) return TRUE;
    } else if (!RemovePropW(hwnd, L"Picarina.ShotHidden")) return TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
    return TRUE;
}

int32_t pp_win_screenshot(int32_t desktop) {
    static const wchar_t name[] = L"PicarinaScreenshot";
    WNDCLASSW wc = { .lpfnWndProc = shot_proc, .hInstance = GetModuleHandleW(NULL),
                     .hCursor = LoadCursorW(NULL, IDC_CROSS), .lpszClassName = name };
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 0;
    Screenshot *s = calloc(1, sizeof(*s));
    if (!s) return 0;
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    s->x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    s->y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    s->w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    s->h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    bool ok = s->w > 0 && s->h > 0 && s->w <= 32767 && s->h <= 32767 &&
              (size_t)s->w * s->h * 4 <= PP_MAX_CLIP_BYTES - sizeof(BITMAPINFOHEADER);
    EnumThreadWindows(GetCurrentThreadId(), shot_cloak_card, TRUE);
    DwmFlush(); // Let the tray menu disappear before freezing the desktop.
    HDC screen = GetDC(NULL);
    ok = ok && screen && shot_surface(&s->original, screen, s->w, s->h) &&
         BitBlt(s->original.dc, 0, 0, s->w, s->h, screen, s->x, s->y, SRCCOPY | CAPTUREBLT) &&
         GdiFlush() && (desktop || shot_surface(&s->shaded, screen, s->w, s->h));
    if (screen) ReleaseDC(NULL, screen);
    EnumThreadWindows(GetCurrentThreadId(), shot_cloak_card, FALSE);
    if (ok && !desktop) EnumWindows(shot_window, (LPARAM)&s->windows);
    HWND hwnd = ok ? CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, name, L"Picarina Screenshot",
        WS_POPUP, s->x, s->y, s->w, s->h, NULL, NULL, wc.hInstance, NULL) : NULL;
    if (hwnd && !desktop) {
        GetCursorPos(&s->pointer);
        ScreenToClient(hwnd, &s->pointer);
    }
    if (previous) SetThreadDpiAwarenessContext(previous);
    if (!hwnd) { shot_free(s); return 0; }
    if (desktop) {
        shot_copy(hwnd, s, (RECT){0, 0, s->w, s->h});
        DestroyWindow(hwnd);
        shot_free(s);
        return 1;
    }
    for (int i = 0; i < s->w * s->h; ++i)
        s->shaded.pixels[i] = ((s->original.pixels[i] >> 1) & 0x007f7f7fu) + 0x00050912u;
    s->font = CreateFontW(-MulDiv(14, GetDpiForWindow(hwnd), 96), 0, 0, 0, FW_SEMIBOLD, FALSE,
        FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)s);
    s->probe = shot_probe_start(hwnd);
    shot_hover(hwnd, s, s->pointer);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    UpdateWindow(hwnd);
    return 1;
}
