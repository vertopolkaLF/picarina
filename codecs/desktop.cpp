// Native desktop capture for the Rust tool worker. Keep monitor and window
// coordinates physical, including negative origins and windows crossing displays.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <cstdint>
#include <cwchar>
// clang-format off
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <shobjidl.h>
#include <propsys.h>
#include <propvarutil.h>
#include <dwmapi.h>
// clang-format on

namespace {
struct Target {
    int32_t x, y;
    uint32_t w, h;
    intptr_t window;
};
struct List {
    Target *items;
    wchar_t *labels;
    uint32_t len, capacity;
    HWND active;
    const wchar_t *display, *primary;
};
RECT desktop() {
    int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    return {x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN), y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}
bool append(List *list, RECT rect, const wchar_t *name, bool primary, HWND hwnd = nullptr) {
    RECT visible, full = desktop();
    if (!IntersectRect(&visible, &full, &rect))
        return true;
    const auto i = list->len++;
    list->items[i] = {visible.left, visible.top, uint32_t(visible.right - visible.left),
                      uint32_t(visible.bottom - visible.top), reinterpret_cast<intptr_t>(hwnd)};
    wcsncpy_s(list->labels + 256 * i, 256, name, _TRUNCATE);
    if (i && primary) {
        const auto first = list->items[0];
        list->items[0] = list->items[i];
        list->items[i] = first;
        for (unsigned n = 0; n < 256; n++) {
            auto temp = list->labels[n];
            list->labels[n] = list->labels[256 * i + n];
            list->labels[256 * i + n] = temp;
        }
    }
    return list->len < list->capacity;
}
BOOL CALLBACK window_cb(HWND hwnd, LPARAM data) {
    auto *list = reinterpret_cast<List *>(data);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || hwnd == GetShellWindow() ||
        GetPropW(hwnd, L"Picarina.Card") || GetPropW(hwnd, L"Picarina.TrayMenu"))
        return TRUE;
    // Match the area selector: click-through overlays aren't capture targets.
    const auto ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TRANSPARENT) && (ex & WS_EX_LAYERED))
        return TRUE;
    wchar_t cls[128] = {}, name[256] = {};
    GetClassNameW(hwnd, cls, 128);
    if (!wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"Shell_SecondaryTrayWnd") ||
        !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"PicarinaScreenshot"))
        return TRUE;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return TRUE;
    RECT r = {};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) &&
        !GetWindowRect(hwnd, &r))
        return TRUE;
    if (!GetWindowTextW(hwnd, name, 256) && hwnd != list->active)
        return TRUE;
    return append(list, r, *name ? name : cls, hwnd == list->active, hwnd);
}
BOOL CALLBACK monitor_cb(HMONITOR m, HDC, LPRECT, LPARAM data) {
    auto *list = reinterpret_cast<List *>(data);
    MONITORINFO mi = {sizeof(mi)};
    if (!GetMonitorInfoW(m, &mi))
        return TRUE;
    auto r = mi.rcMonitor;
    wchar_t name[256];
    swprintf_s(name, L"%ls %u    %ld x %ld%ls%ls", list->display, list->len + 1, r.right - r.left, r.bottom - r.top,
               mi.dwFlags & MONITORINFOF_PRIMARY ? L"    " : L"", mi.dwFlags & MONITORINFOF_PRIMARY ? list->primary : L"");
    POINT point = {};
    GetCursorPos(&point);
    return append(list, r, name, PtInRect(&r, point) != 0);
}
} // namespace
extern "C" uint32_t tool_targets(int kind, intptr_t active, Target *items, wchar_t *labels, uint32_t cap,
                                 const wchar_t *display, const wchar_t *primary) {
    if (!cap)
        return 0;
    List list = {items,    labels, 0, cap, active ? reinterpret_cast<HWND>(active) : GetForegroundWindow(),
                 display, primary};
    if (kind == 0)
        append(&list, desktop(), L"Desktop", false);
    else if (kind == 1)
        EnumDisplayMonitors(nullptr, nullptr, monitor_cb, reinterpret_cast<LPARAM>(&list));
    else
        EnumWindows(window_cb, reinterpret_cast<LPARAM>(&list));
    return list.len;
}
extern "C" int tool_grab(const Target *r, int cursor, uint8_t *dst) {
    auto full = desktop();
    if (!r->w || !r->h || r->x < full.left || r->y < full.top || int64_t(r->x) + r->w > full.right ||
        int64_t(r->y) + r->h > full.bottom)
        return 0;
    DwmFlush();
    HDC screen = GetDC(nullptr);
    if (!screen)
        return 0;
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFO info = {};
    auto &header = info.bmiHeader;
    header.biSize = sizeof(header);
    header.biWidth = r->w;
    header.biHeight = -LONG(r->h);
    header.biPlanes = 1;
    header.biBitCount = 32;
    void *bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = dc && bmp ? SelectObject(dc, bmp) : nullptr;
    bool ok = old && BitBlt(dc, 0, 0, r->w, r->h, screen, r->x, r->y, SRCCOPY | CAPTUREBLT);
    if (ok && cursor) {
        CURSORINFO c = {sizeof(c)};
        ICONINFO icon = {};
        if (GetCursorInfo(&c) && (c.flags & CURSOR_SHOWING) && GetIconInfo(c.hCursor, &icon)) {
            DrawIconEx(dc, c.ptScreenPos.x - r->x - int(icon.xHotspot),
                       c.ptScreenPos.y - r->y - int(icon.yHotspot), c.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
            if (icon.hbmMask)
                DeleteObject(icon.hbmMask);
            if (icon.hbmColor)
                DeleteObject(icon.hbmColor);
        }
    }
    if (ok) {
        GdiFlush();
        const uint8_t *p = static_cast<const uint8_t *>(bits);
        for (size_t i = 0; i < size_t(r->w) * r->h * 4; i += 4) {
            dst[i] = p[i + 2];
            dst[i + 1] = p[i + 1];
            dst[i + 2] = p[i];
            dst[i + 3] = 255;
        }
    }
    if (old)
        SelectObject(dc, old);
    if (bmp)
        DeleteObject(bmp);
    if (dc)
        DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return ok;
}
extern "C" intptr_t tool_scroll_target(int x, int y) {
    return reinterpret_cast<intptr_t>(WindowFromPoint({x, y}));
}
extern "C" int tool_scroll(intptr_t hwnd, int x, int y, int steps) {
    return IsWindow(reinterpret_cast<HWND>(hwnd)) &&
           PostMessageW(reinterpret_cast<HWND>(hwnd), WM_MOUSEWHEEL, MAKEWPARAM(0, steps * WHEEL_DELTA),
                        MAKELPARAM(x, y));
}
struct WindowInfo {
    wchar_t title[512];
    wchar_t class_name[256];
    int32_t x, y, width, height;
    uintptr_t handle;
    uint32_t pid, thread;
    uint32_t style, ex_style;
};
extern "C" int tool_describe(HWND window, WindowInfo *out) {
    if (!out || !IsWindow(window))
        return 0;
    *out = {};
    DWORD pid = 0;
    auto thread = GetWindowThreadProcessId(window, &pid);
    GetWindowTextW(window, out->title, 512);
    GetClassNameW(window, out->class_name, 256);
    RECT r = {};
    GetWindowRect(window, &r);
    out->x = r.left;
    out->y = r.top;
    out->width = r.right - r.left;
    out->height = r.bottom - r.top;
    out->handle = reinterpret_cast<uintptr_t>(window);
    out->pid = pid;
    out->thread = thread;
    out->style = static_cast<uint32_t>(GetWindowLongW(window, GWL_STYLE));
    out->ex_style = static_cast<uint32_t>(GetWindowLongW(window, GWL_EXSTYLE));
    return 1;
}
struct WindowState {
    RECT rect;
    DWORD pid, thread;
    LONG_PTR style;
};
extern "C" int tool_border(HWND window, int mode, WindowState *saved) {
    DWORD pid = 0;
    DWORD thread = GetWindowThreadProcessId(window, &pid);
    if (!thread)
        return 0;
    RECT r;
    if (mode == 0) {
        if (pid != saved->pid || thread != saved->thread)
            return 0;
        r = saved->rect;
    } else {
        if (!GetWindowRect(window, &saved->rect))
            return 0;
        saved->style = GetWindowLongPtrW(window, GWL_STYLE);
        saved->pid = pid;
        saved->thread = thread;
        r = saved->rect;
        if (mode == 2) {
            MONITORINFO mi = {sizeof(mi)};
            if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &mi))
                return 0;
            r = mi.rcMonitor;
        }
    }
    SetLastError(0);
    auto flags = mode ? saved->style & ~LONG_PTR(WS_CAPTION | WS_THICKFRAME) : saved->style;
    if (!SetWindowLongPtrW(window, GWL_STYLE, flags) && GetLastError())
        return 0;
    if (SetWindowPos(window, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE))
        return 1;
    if (mode)
        SetWindowLongPtrW(window, GWL_STYLE, saved->style);
    return 0;
}
extern "C" uint32_t tool_network(uint64_t *values, wchar_t *labels, uint32_t cap) {
    MIB_IF_TABLE2 *table = nullptr;
    if (GetIfTable2(&table) != NO_ERROR)
        return 0;
    uint32_t count = 0;
    for (ULONG i = 0; i < table->NumEntries && count < cap; i++) {
        const auto &row = table->Table[i];
        if (row.Type == IF_TYPE_SOFTWARE_LOOPBACK || row.OperStatus != IfOperStatusUp)
            continue;
        values[2 * count] = row.InOctets;
        values[2 * count + 1] = row.OutOctets;
        wcsncpy_s(labels + 256 * count, 256, row.Alias, _TRUNCATE);
        count++;
    }
    FreeMibTable(table);
    return count;
}
extern "C" void tool_metadata(const wchar_t *path, wchar_t *dest, size_t cap) {
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IPropertyStore *store = nullptr;
    if (SUCCEEDED(SHGetPropertyStoreFromParsingName(path, nullptr, GPS_DEFAULT, IID_PPV_ARGS(&store)))) {
        DWORD count = 0;
        store->GetCount(&count);
        size_t used = 0;
        for (DWORD i = 0; i < count && i < 512; i++) {
            PROPERTYKEY key = {};
            if (FAILED(store->GetAt(i, &key)))
                continue;
            PROPVARIANT v = {};
            if (FAILED(store->GetValue(key, &v)))
                continue;
            PWSTR name = nullptr;
            PWSTR value = nullptr;
            if (SUCCEEDED(PSGetNameFromPropertyKey(key, &name)) &&
                SUCCEEDED(PropVariantToStringAlloc(v, &value)) && value && *value) {
                size_t n = wcslen(name) + wcslen(value) + 4;
                if (used + n < cap) {
                    swprintf_s(dest + used, cap - used, L"%ls   %ls\n", name, value);
                    used += n;
                }
            }
            CoTaskMemFree(name);
            CoTaskMemFree(value);
            PropVariantClear(&v);
        }
        store->Release();
    }
    if (SUCCEEDED(init))
        CoUninitialize();
}
