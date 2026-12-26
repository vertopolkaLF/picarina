#pragma once

// The native worker owns the document. The UI session receives a short-lived request
// name through tray IPC. No paths, clipboard data or pixels on the command line.
typedef struct {
    uint32_t magic, json, pixels;
    volatile LONG client, reply;
    uint32_t window;
    int32_t left, top, width, height;
} StudioRequest;
static_assert(sizeof(StudioRequest) == 40); // tools/bridge.rs HEADER

static void studio_window_info(StudioRequest *req, HWND hwnd) {
    RECT r;
    UINT dpi = GetDpiForWindow(hwnd);
    req->window = HandleToULong(hwnd);
    if (!dpi || IsIconic(hwnd) || !GetWindowRect(hwnd, &r)) return;
    int scale = (int)(uintptr_t)GetPropW(hwnd, L"Picarina.ToolScale");
    if (scale < 500 || scale > 4000) scale = 1000;
    req->left = MulDiv(r.left, 96, dpi);
    req->top = MulDiv(r.top, 96, dpi);
    req->width = MulDiv(r.right-r.left, 96000, dpi*scale);
    req->height = MulDiv(r.bottom-r.top, 96000, dpi*scale);
}

int64_t pp_win_studio_ui(const uint8_t *key, size_t len, uint32_t op, uint64_t window, uint8_t *buf, size_t cap) {
    if (!key || len != 32) return 0;
    wchar_t name[80] = L"Local\\Picarina.UI.";
    size_t prefix = wcslen(name);
    for (size_t i = 0; i < len; i++) {
        if (!((key[i] >= '0' && key[i] <= '9') || (key[i] >= 'a' && key[i] <= 'f'))) return 0;
        name[prefix + i] = key[i];
    }
    HANDLE file = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name);
    if (!file) return op == UINT32_MAX ? INT64_MIN : 0;
    StudioRequest *req = MapViewOfFile(file, FILE_MAP_WRITE, 0, 0, sizeof(StudioRequest));
    int64_t rc = 0;
    if (req && req->magic == 0x32554950) {
        LONG pid = (LONG)GetCurrentProcessId();
        LONG owner = op == 0 ? InterlockedCompareExchange(&req->client, pid, 0) : req->client;
        // A live form alternates between a positive action pending in the worker
        // and -1 when its next field snapshot is ready for the client.
        bool refresh = op == UINT32_MAX;
        if (refresh) op = 0;
        LONG expected = refresh ? -1 : 0;
        if ((owner == pid || (op == 0 && !owner)) && req->reply == expected) {
            if (op >= 2) {
                if (cap <= 1048576) {
                    uint8_t *reply = MapViewOfFile(file, FILE_MAP_WRITE, 0, 0, sizeof(*req) + cap);
                    if (reply) {
                        if (cap) memcpy(reply + sizeof(*req), buf, cap);
                        if (window) studio_window_info(req, (HWND)(uintptr_t)window);
                        req->json = (uint32_t)cap;
                        rc = InterlockedCompareExchange(&req->reply, (LONG)(op - 1), 0) == 0;
                        UnmapViewOfFile(reply);
                        if (rc) {
                            wchar_t event[96];
                            swprintf(event, ARRAYSIZE(event), L"%ls.reply", name);
                            HANDLE signal = OpenEventW(EVENT_MODIFY_STATE, FALSE, event);
                            if (signal) { SetEvent(signal); CloseHandle(signal); }
                        }
                    }
                }
            } else {
                size_t json = req->json, pixels = req->pixels;
                size_t n = op == 0 ? json : pixels;
                if (json && json <= 1048576 && pixels <= 4096 * 4096 * 4 && n) {
                    if (n > cap) rc = -(int64_t)n;
                    else if (buf) {
                        const uint8_t *view = MapViewOfFile(file, FILE_MAP_READ, 0, 0, sizeof(*req) + json + pixels);
                        if (view) {
                            memcpy(buf, view + sizeof(*req) + (op == 0 ? 0 : json), n);
                            rc = (int64_t)n;
                            if (refresh) InterlockedExchange(&req->reply, 0);
                            UnmapViewOfFile(view);
                        }
                    }
                }
            }
        }
    }
    if (req) UnmapViewOfFile(req);
    CloseHandle(file);
    return rc;
}
