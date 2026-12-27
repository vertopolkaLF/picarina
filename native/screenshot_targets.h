#pragma once
#include <uiautomation.h>

// Targets use physical screen coordinates, including negative monitor origins.
// The first level is always the window. All subsequent levels are nested.
enum { SHOT_LEVELS = 24, SHOT_HIT_READY = WM_APP + 91 };
typedef struct { RECT rect; int type; } ShotTarget;
typedef struct {
    HWND window;
    POINT point;
    unsigned count;
    ShotTarget levels[SHOT_LEVELS];
} ShotPath;

typedef struct {
    struct { HWND window; RECT rect; } items[512];
    unsigned count;
    bool taskbar_is_desktop;
} ShotWindows;

static BOOL CALLBACK shot_window(HWND hwnd, LPARAM param) {
    ShotWindows *windows = (ShotWindows *)param;
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || hwnd == GetShellWindow() ||
        GetPropW(hwnd, L"Picarina.Card") || GetPropW(hwnd, L"Picarina.TrayMenu")) return TRUE;
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TRANSPARENT) && (ex & WS_EX_LAYERED)) return TRUE;
    wchar_t cls[64] = {0};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (!wcscmp(cls, L"PicarinaScreenshot") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Progman") ||
        !wcscmp(cls, L"tooltips_class32") || !wcscmp(cls, L"SysShadow")) return TRUE;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return TRUE;
    RECT r;
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) &&
        !GetWindowRect(hwnd, &r)) return TRUE;
    if (IsRectEmpty(&r)) return TRUE;
    // A taskbar covers any window behind it but is not itself a screenshot target.
    bool taskbar = windows->taskbar_is_desktop &&
        (!wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"Shell_SecondaryTrayWnd"));
    windows->items[windows->count].window = taskbar ? NULL : hwnd;
    windows->items[windows->count++].rect = r;
    return windows->count < ARRAYSIZE(windows->items);
}

static bool shot_add_level(ShotPath *path, RECT rect, int type) {
    if (path->count == SHOT_LEVELS || !PtInRect(&rect, path->point)) return false;
    ShotTarget *parent = &path->levels[path->count - 1];
    RECT visible;
    if (!IntersectRect(&visible, &parent->rect, &rect) ||
        visible.right - visible.left < 4 || visible.bottom - visible.top < 4) return false;
    if (EqualRect(&parent->rect, &visible)) {
        if (path->count > 1 && type) parent->type = type;
        return false;
    }
    path->levels[path->count++] = (ShotTarget){visible, type};
    return true;
}

// The topmost HWND under the pointer is now our own overlay. Use the Z order
// saved with the frozen frame. Default selection stops at this top-level lookup.
static HWND shot_window_at(const ShotWindows *windows, POINT point, RECT screen, RECT *bounds) {
    for (unsigned i = 0; i < windows->count; ++i) {
        if (PtInRect(&windows->items[i].rect, point) &&
            IntersectRect(bounds, &windows->items[i].rect, &screen)) return windows->items[i].window;
    }
    return NULL;
}

static ShotPath shot_native_path(const ShotWindows *windows, POINT point, RECT screen) {
    ShotPath path = {.point = point};
    RECT r;
    HWND parent = path.window = shot_window_at(windows, point, screen, &r);
    if (!parent) return path;
    path.levels[path.count++] = (ShotTarget){r, UIA_WindowControlTypeId};
    for (unsigned depth = 0; depth < SHOT_LEVELS; ++depth) {
        POINT local = point;
        if (!ScreenToClient(parent, &local)) break;
        HWND child = ChildWindowFromPointEx(parent, local, CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT);
        if (!child || child == parent || !GetWindowRect(child, &r)) break;
        shot_add_level(&path, r, 0);
        parent = child;
    }
    return path;
}

// Keep UI Automation calls on an MTA worker. A slow or hung accessibility
// provider must never block repaint, manual selection, cancellation or exit.
typedef struct {
    SRWLOCK lock;
    HANDLE wake;
    HDESK desktop;
    HWND overlay;
    ShotPath request, reply;
    LONG serial;
    LONG refs;
} ShotProbe;

static void shot_probe_release(ShotProbe *probe) {
    if (!InterlockedDecrement(&probe->refs)) {
        CloseHandle(probe->wake);
        free(probe);
    }
}

static bool shot_probe_current(ShotProbe *probe, LONG serial) {
    return InterlockedCompareExchange(&probe->serial, 0, 0) == serial;
}

static bool shot_leaf(int type) {
    return type == UIA_ButtonControlTypeId || type == UIA_CheckBoxControlTypeId ||
        type == UIA_RadioButtonControlTypeId || type == UIA_HyperlinkControlTypeId ||
        type == UIA_MenuItemControlTypeId || type == UIA_TabItemControlTypeId ||
        type == UIA_SplitButtonControlTypeId || type == UIA_EditControlTypeId;
}

// Query one generation at a time under the selected HWND. ElementFromPoint
// would identify our overlay, and walking the whole desktop can be enormous.
// Cache geometry and type only. No names, values or document text are read.
static void shot_probe_path(ShotProbe *probe, LONG serial, ShotPath *path, IUIAutomation *client,
                            IUIAutomationCondition *all, IUIAutomationCacheRequest *cache) {
    IUIAutomationElement *node = NULL;
    if (FAILED(client->lpVtbl->ElementFromHandle(client, path->window, &node)) || !node) return;
    ShotPath found = *path;
    found.count = 1;
    for (int depth = 0; depth < SHOT_LEVELS && shot_probe_current(probe, serial); ++depth) {
        IUIAutomationElementArray *children = NULL;
        if (FAILED(node->lpVtbl->FindAllBuildCache(node, TreeScope_Children, all, cache, &children)) ||
            !children) break;
        int count = 0;
        children->lpVtbl->get_Length(children, &count);
        IUIAutomationElement *next = NULL;
        RECT best = {0};
        int type = 0;
        for (int i = 0; i < count && shot_probe_current(probe, serial); ++i) {
            IUIAutomationElement *child = NULL;
            if (FAILED(children->lpVtbl->GetElement(children, i, &child)) || !child) continue;
            RECT r;
            BOOL hidden = FALSE;
            child->lpVtbl->get_CachedIsOffscreen(child, &hidden);
            if (!hidden && SUCCEEDED(child->lpVtbl->get_CachedBoundingRectangle(child, &r)) &&
                PtInRect(&r, path->point) && (!next ||
                (int64_t)(r.right - r.left) * (r.bottom - r.top) <
                (int64_t)(best.right - best.left) * (best.bottom - best.top))) {
                if (next) next->lpVtbl->Release(next);
                next = child;
                best = r;
                type = 0;
                child->lpVtbl->get_CachedControlType(child, &type);
            } else child->lpVtbl->Release(child);
        }
        children->lpVtbl->Release(children);
        if (!next) break;
        node->lpVtbl->Release(node);
        node = next;
        shot_add_level(&found, best, type);
        if (shot_leaf(type)) break; // Prefer the button over its text or glyph.
    }
    node->lpVtbl->Release(node);
    // Keep the deeper native hit when a provider only reports a container.
    RECT inner = path->levels[path->count - 1].rect;
    RECT hit = found.levels[found.count - 1].rect;
    if (found.count > 1 && (EqualRect(&inner, &hit) || inner.left < hit.left ||
        inner.top < hit.top || inner.right > hit.right || inner.bottom > hit.bottom))
        *path = found;
}

static DWORD WINAPI shot_probe_thread(void *arg) {
    ShotProbe *probe = arg;
    // Not provided by all Windows uuid libraries.
    static const CLSID cls = {0xff48dba4,0x60ef,0x4201,{0xaa,0x87,0x54,0x10,0x3e,0xef,0x59,0x4e}};
    static const IID iid = {0x30cbe57d,0xd9d0,0x452a,{0xab,0x13,0x7a,0xc5,0xac,0x48,0x25,0xee}};
    if (GetThreadDesktop(GetCurrentThreadId()) != probe->desktop && !SetThreadDesktop(probe->desktop)) {
        shot_probe_release(probe);
        return 0;
    }
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HRESULT init = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IUIAutomation *client = NULL;
    IUIAutomationCondition *all = NULL;
    IUIAutomationCacheRequest *cache = NULL;
    if (SUCCEEDED(init) && SUCCEEDED(CoCreateInstance(&cls, NULL, CLSCTX_INPROC_SERVER, &iid, (void **)&client)) &&
        SUCCEEDED(client->lpVtbl->CreateTrueCondition(client, &all)) &&
        SUCCEEDED(client->lpVtbl->CreateCacheRequest(client, &cache)) &&
        SUCCEEDED(cache->lpVtbl->AddProperty(cache, UIA_BoundingRectanglePropertyId)) &&
        SUCCEEDED(cache->lpVtbl->AddProperty(cache, UIA_ControlTypePropertyId)) &&
        SUCCEEDED(cache->lpVtbl->AddProperty(cache, UIA_IsOffscreenPropertyId))) {
        while (WaitForSingleObject(probe->wake, INFINITE) == WAIT_OBJECT_0) {
            AcquireSRWLockShared(&probe->lock);
            ShotPath path = probe->request;
            LONG serial = probe->serial;
            bool stopped = !probe->overlay;
            ReleaseSRWLockShared(&probe->lock);
            if (stopped) break;
            shot_probe_path(probe, serial, &path, client, all, cache);
            AcquireSRWLockExclusive(&probe->lock);
            if (probe->overlay && probe->serial == serial) {
                probe->reply = path;
                PostMessageW(probe->overlay, SHOT_HIT_READY, (WPARAM)serial, 0);
            }
            ReleaseSRWLockExclusive(&probe->lock);
        }
    }
    if (cache) cache->lpVtbl->Release(cache);
    if (all) all->lpVtbl->Release(all);
    if (client) client->lpVtbl->Release(client);
    if (SUCCEEDED(init)) CoUninitialize();
    shot_probe_release(probe);
    return 0;
}

static ShotProbe *shot_probe_start(HWND hwnd) {
    ShotProbe *probe = calloc(1, sizeof(*probe));
    if (!probe) return NULL;
    probe->overlay = hwnd;
    probe->desktop = GetThreadDesktop(GetCurrentThreadId());
    probe->refs = 2;
    probe->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!probe->wake) { free(probe); return NULL; }
    HANDLE thread = CreateThread(NULL, 0, shot_probe_thread, probe, 0, NULL);
    if (!thread) { CloseHandle(probe->wake); free(probe); return NULL; }
    CloseHandle(thread);
    return probe;
}

static void shot_probe_send(ShotProbe *probe, const ShotPath *path) {
    AcquireSRWLockExclusive(&probe->lock);
    InterlockedIncrement(&probe->serial);
    if (path) probe->request = *path;
    else probe->overlay = NULL;
    SetEvent(probe->wake);
    ReleaseSRWLockExclusive(&probe->lock);
    if (!path) shot_probe_release(probe);
}
