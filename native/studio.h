#pragma once
#include "studio_launch.h"

// IDs are stored in hotkey JSON. Append new entries, never renumber existing ones.
// The presentation order and localized captions live in ui_tray.blood.
static const wchar_t *const studio_tasks[] = {
    NULL,
    L"capture-edit", // 1
    L"window", // 2
    L"monitor", // 3
    L"windows", // 4
    L"monitors", // 5
    L"last", // 6
    L"custom", // 7
    L"delay", // 8
    L"auto", // 9
    L"scroll", // 10
    L"record", // 11
    L"gif", // 12
    L"quick", // 13
    L"capture-save", // 14
    L"capture-pin", // 15
    L"ocr", // 16
    L"qr", // 17
    L"color", // 18
    NULL, // 19 reserved
    L"editor", // 20
    L"clipboard", // 21
    NULL, // 22 reserved
    NULL, // 23 reserved
    L"pin-clipboard", // 24
    L"pin-file", // 25
    L"unpin", // 26
    L"combine", // 27
    L"compare", // 28
    L"split", // 29
    L"batch", // 30
    L"thumbnails", // 31
    L"watermark", // 32
    L"remove-background", // 33
    L"beautify", // 34
    L"icon", // 35
    L"effects", // 36
    L"video", // 37
    L"trim", // 38
    L"gif-maker", // 39
    L"video-thumbs", // 40
    L"play", // 41
    L"qr-make", // 42
    L"palette", // 43
    L"highlighter", // 44
    L"hash", // 45
    L"index", // 46
    L"metadata", // 47
    L"clipboard-view", // 48
    L"inspect", // 49
    L"borderless", // 50
    L"monitor-test", // 51
    L"network", // 52
    L"watch", // 53
    L"capture-settings", // 54
    L"workflow-1", // 55
    L"workflow-2", // 56
    L"workflow-3", // 57
    L"annotate", // 58
    NULL, // 59 reserved
    L"area", // 60
    L"desktop", // 61
    L"project", // 62
    L"qr-file", // 63
    L"qr-screen", // 64
    L"scroll-up", // 65
    L"delay3", // 66
    L"pin", // 67
    L"analyze", // 68
    L"contact-sheet", // 69
    L"gif-trim", // 70
    L"batch-effects", // 71
    L"remove-meta", // 72
    L"save-clipboard", // 73
    NULL, // 74 reserved
    NULL, // 75 reserved
};

enum { STUDIO_PROFILE_BASE = 1000, STUDIO_PROFILE_MAX = 60000 };

// Preserve the three original task IDs. User-defined IDs are never reused
// when a workflow is deleted, so an old shortcut cannot launch a new action.
static unsigned studio_profile_task(unsigned id) {
    if (id < 1 || id > STUDIO_PROFILE_MAX) return 0;
    return id < 4 ? 54 + id : STUDIO_PROFILE_BASE + id;
}

static unsigned studio_profile_id(const wchar_t *value, const wchar_t **end) {
    unsigned id = 0;
    if (*value < L'1' || *value > L'9') return 0;
    while (*value >= L'0' && *value <= L'9') {
        id = id * 10 + *value++ - L'0';
        if (id > STUDIO_PROFILE_MAX) return 0;
    }
    if (end) *end = value;
    else if (*value) return 0;
    return id;
}

// Only user-defined workflow names need to cross the native UI boundary.
typedef struct {
    char *data;
    size_t len;
    size_t cap;
    bool oom;
} studio_buf_t;

static void studio_buf_append(studio_buf_t *b, const char *src, size_t n) {
    if (b->oom || !n) return;
    if (b->len + n > b->cap) {
        size_t next = b->cap ? b->cap * 2u : 2048u;
        while (next < b->len + n) next *= 2u;
        char *grown = realloc(b->data, next);
        if (!grown) { b->oom = true; return; }
        b->data = grown;
        b->cap = next;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void studio_buf_append_cstr(studio_buf_t *b, const char *s) {
    studio_buf_append(b, s, strlen(s));
}

static void studio_buf_append_wide(studio_buf_t *b, const wchar_t *w) {
    if (b->oom || !w || !*w) return;
    int need = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (need <= 1) return;
    // WideCharToMultiByte writes the terminator even though the next field replaces it.
    size_t n = (size_t)need;
    if (b->len + n > b->cap) {
        size_t next = b->cap ? b->cap * 2u : 2048u;
        while (next < b->len + n) next *= 2u;
        char *grown = realloc(b->data, next);
        if (!grown) { b->oom = true; return; }
        b->data = grown;
        b->cap = next;
    }
    int written = WideCharToMultiByte(CP_UTF8, 0, w, -1, b->data + b->len, need, NULL, NULL);
    if (written > 1) b->len += (size_t)(written - 1);
}

static void studio_buf_append_profile(studio_buf_t *b, unsigned task, const wchar_t *title) {
    char id_buf[32];
    int n = snprintf(id_buf, sizeof(id_buf), "%u", task);
    if (n <= 0) return;
    studio_buf_append(b, id_buf, (size_t)n);
    studio_buf_append_cstr(b, "\t");
    studio_buf_append_wide(b, title);
    studio_buf_append_cstr(b, "\n");
}

static bool studio_profile_entries_from_path(studio_buf_t *b, const wchar_t *path) {
    wchar_t *section = calloc(32768, sizeof(*section));
    if (!section) return false;
    DWORD len = GetPrivateProfileSectionW(L"Workflows", section, 32768, path);
    bool found = false;
    if (len && len < 32766) {
        for (const wchar_t *entry = section; *entry; entry += wcslen(entry) + 1) {
            const wchar_t *name = NULL;
            unsigned id = studio_profile_id(entry, &name);
            if (!id || !name || *name++ != L'=') continue;
            wchar_t caption[128];
            int n = swprintf(caption, ARRAYSIZE(caption), L"%u. ", id);
            if (n <= 0) continue;
            for (int i = 0; name[i] && i < 64 && n + 1 < (int)ARRAYSIZE(caption); ++i) {
                if (name[i] < 32) continue;
                caption[n++] = name[i];
            }
            caption[n] = 0;
            studio_buf_append_profile(b, studio_profile_task(id), caption);
            found = true;
        }
    }
    free(section);
    return found;
}

static bool studio_named_profile_entries(studio_buf_t *b, const wchar_t *override_path) {
    if (override_path) return studio_profile_entries_from_path(b, override_path);
    wchar_t path[4096];
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", path, ARRAYSIZE(path));
    if (!len || len + 32 >= ARRAYSIZE(path)) return false;
    wcscat_s(path, ARRAYSIZE(path), L"\\Picarina\\Workflows.ini");
    return studio_profile_entries_from_path(b, path);
}

static int64_t studio_menu_data(const wchar_t *workflows_path, uint8_t *buf, size_t cap) {
    studio_buf_t out = {0};
    studio_named_profile_entries(&out, workflows_path);
    if (out.oom) {
        free(out.data);
        return 0;
    }
    int64_t res = 0;
    if (out.len > cap || (out.len > 0 && !buf)) {
        res = -(int64_t)out.len;
    } else {
        if (out.len > 0) memcpy(buf, out.data, out.len);
        res = (int64_t)out.len;
    }
    free(out.data);
    return res;
}

int64_t pp_win_studio_menu_data(uint8_t *buf, size_t cap) {
    return studio_menu_data(NULL, buf, cap);
}

static bool studio_run(unsigned task, HWND foreground) {
    wchar_t args[256], profile[32];
    const wchar_t *key;
    if (task > STUDIO_PROFILE_BASE + 3 && task <= STUDIO_PROFILE_BASE + STUDIO_PROFILE_MAX) {
        swprintf(profile, ARRAYSIZE(profile), L"workflow-%u", task - STUDIO_PROFILE_BASE);
        key = profile;
    } else if (task && task < ARRAYSIZE(studio_tasks) && studio_tasks[task]) key = studio_tasks[task];
    else return false;
    swprintf(args, ARRAYSIZE(args), L"--task %ls %llu", key,
             (unsigned long long)(uintptr_t)foreground);
    return studio_launch(args, NULL);
}

int32_t pp_win_studio_for_window(uint32_t task, uint64_t foreground) {
    HWND fg = (HWND)(uintptr_t)foreground;
    if (!fg || !IsWindow(fg)) fg = GetForegroundWindow();
    return studio_run(task, fg) ? 1 : 0;
}

int32_t pp_win_studio(uint32_t task) {
    return studio_run(task, GetForegroundWindow());
}

// Return -1 for a normal Picarina command, 0 on launch failure, 1 on success.
int32_t pp_win_studio_cli(const uint8_t *key, size_t len, const uint8_t *path, size_t path_len) {
    if (len < 3 || len > 64 || key[0] != '-' || key[1] != '-') return -1;
    wchar_t command[65] = {0};
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)key+2, (int)len-2,
                              command, ARRAYSIZE(command)-1)) return -1;
    if ((!wcscmp(command,L"edit") || !wcscmp(command,L"run") || !wcscmp(command,L"link")) && path_len && path_len < 32760) {
        wchar_t *args = calloc(path_len + 12, sizeof(wchar_t));
        if (!args) return 0;
        wcscpy(args, !wcscmp(command,L"link") ? L"--link \"" : !wcscmp(command,L"run") ? L"--run \"" : L"--edit \"");
        size_t prefix=wcslen(args);
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)path, (int)path_len,
                                    args+prefix, (int)path_len);
        bool valid = n && !wcschr(args+prefix, L'"') && args[prefix+n-1] != L'\\';
        args[prefix+n] = L'"';
        bool ok = valid && studio_launch(args, NULL);
        free(args);
        return ok;
    }
    if (path_len) return -1;
    // An obsolete shortcut must not fall through to opening Settings.
    if (!wcscmp(command, L"ruler") || !wcscmp(command, L"local-ocr") ||
        !wcscmp(command, L"screen-text") || !wcscmp(command, L"clipboard-ocr")) return 0;
    if (!wcsncmp(command, L"workflow-", 9)) {
        unsigned task = studio_profile_task(studio_profile_id(command + 9, NULL));
        return task ? pp_win_studio(task) : 0;
    }
    for (unsigned i = 1; i < ARRAYSIZE(studio_tasks); ++i) {
        if (studio_tasks[i] && !wcscmp(studio_tasks[i], command)) return pp_win_studio(i);
    }
    return -1;
}
