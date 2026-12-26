#pragma once

// Studio owns the document. The UI session receives a short-lived request
// name through tray IPC. No paths, clipboard data or pixels on the command line.
typedef struct {
    uint32_t magic, json, pixels;
    volatile LONG client, reply;
} StudioRequest;

int64_t pp_win_studio_ui(const uint8_t *key, size_t len, uint32_t op, uint8_t *buf, size_t cap) {
    if (!key || len != 32) return 0;
    wchar_t name[80] = L"Local\\Picarina.UI.";
    size_t prefix = wcslen(name);
    for (size_t i = 0; i < len; i++) {
        if (!((key[i] >= '0' && key[i] <= '9') || (key[i] >= 'a' && key[i] <= 'f'))) return 0;
        name[prefix + i] = key[i];
    }
    HANDLE file = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name);
    if (!file) return 0;
    StudioRequest *req = MapViewOfFile(file, FILE_MAP_WRITE, 0, 0, sizeof(StudioRequest));
    int64_t rc = 0;
    if (req && req->magic == 0x31554950) {
        LONG pid = (LONG)GetCurrentProcessId();
        LONG owner = op == 0 ? InterlockedCompareExchange(&req->client, pid, 0) : req->client;
        if ((owner == pid || (op == 0 && !owner)) && !req->reply) {
            if (op >= 2) {
                rc = InterlockedCompareExchange(&req->reply, (LONG)(op - 1), 0) == 0;
            } else {
                size_t json = req->json, pixels = req->pixels;
                size_t n = op == 0 ? json : pixels;
                if (json && json <= 1048576 && pixels <= 96 * 96 * 4 && n) {
                    if (n > cap) rc = -(int64_t)n;
                    else if (buf) {
                        const uint8_t *view = MapViewOfFile(file, FILE_MAP_READ, 0, 0, sizeof(*req) + json + pixels);
                        if (view) {
                            memcpy(buf, view + sizeof(*req) + (op == 0 ? 0 : json), n);
                            rc = (int64_t)n;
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
