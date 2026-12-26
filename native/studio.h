#pragma once
#include "studio_launch.h"

// IDs are stored in hotkey JSON. Append new entries, never renumber existing ones.
typedef struct { const wchar_t *key, *title, *group; } StudioTask;
static const StudioTask studio_tasks[] = {
    {NULL, NULL, NULL},
    {L"capture-edit", L"Capture and edit", L"Capture"}, // 1
    {L"window", L"Active window", L"Capture"}, // 2
    {L"monitor", L"Active monitor", L"Capture"}, // 3
    {L"windows", L"Choose window...", L"Capture"}, // 4
    {L"monitors", L"Choose monitor...", L"Capture"}, // 5
    {L"last", L"Last region", L"Capture"}, // 6
    {L"custom", L"Custom region...", L"Capture"}, // 7
    {L"delay", L"Delayed capture...", L"Capture"}, // 8
    {L"auto", L"Auto capture...", L"Capture"}, // 9
    {L"scroll", L"Scrolling capture", L"Capture"}, // 10
    {L"record", L"Record screen", L"Video and GIF"}, // 11
    {L"gif", L"Record GIF", L"Video and GIF"}, // 12
    {L"quick", L"Quick task menu", L"Capture"}, // 13
    {L"capture-save", L"Save area to file", L"Capture"}, // 14
    {L"capture-pin", L"Pin area", L"Capture"}, // 15
    {L"ocr", L"Recognize text", L"Text and QR"}, // 16
    {L"qr", L"Scan QR code", L"Text and QR"}, // 17
    {L"color", L"Screen color picker", L"Capture"}, // 18
    {L"ruler", L"Screen ruler", L"Capture"}, // 19
    {L"editor", L"Image editor...", L"Images"}, // 20
    {L"clipboard", L"Edit clipboard", L"Images"}, // 21
    {L"history", L"Capture history", L"Images"}, // 22
    {L"restore", L"Restore previous", L"Images"}, // 23
    {L"pin-clipboard", L"Pin clipboard", L"Images"}, // 24
    {L"pin-file", L"Pin image file...", L"Images"}, // 25
    {L"unpin", L"Close all pins", L"Images"}, // 26
    {L"combine", L"Combine images...", L"Images"}, // 27
    {L"compare", L"Compare images...", L"Images"}, // 28
    {L"split", L"Split image...", L"Image utilities"}, // 29
    {L"batch", L"Resize and convert...", L"Image utilities"}, // 30
    {L"thumbnails", L"Make thumbnails...", L"Image utilities"}, // 31
    {L"watermark", L"Watermark images...", L"Image utilities"}, // 32
    {L"remove-background", L"Remove background...", L"Image utilities"}, // 33
    {L"beautify", L"Beautify image...", L"Images"}, // 34
    {L"icon", L"Create icon...", L"Image utilities"}, // 35
    {L"effects", L"Image effects...", L"Images"}, // 36
    {L"video", L"Convert video...", L"Video and GIF"}, // 37
    {L"trim", L"Trim video or GIF...", L"Video and GIF"}, // 38
    {L"gif-maker", L"Make animated GIF...", L"Video and GIF"}, // 39
    {L"video-thumbs", L"Video thumbnails...", L"Video and GIF"}, // 40
    {L"play", L"Play video...", L"Video and GIF"}, // 41
    {L"qr-make", L"Generate QR code...", L"Text and data"}, // 42
    {L"palette", L"Color picker...", L"Images"}, // 43
    {L"highlighter", L"Mouse highlighter", L"System"}, // 44
    {L"hash", L"Check file hashes...", L"Text and data"}, // 45
    {L"index", L"Index folder...", L"Text and data"}, // 46
    {L"metadata", L"Read metadata...", L"Text and data"}, // 47
    {L"clipboard-view", L"Clipboard viewer", L"Text and data"}, // 48
    {L"inspect", L"Inspect window...", L"System"}, // 49
    {L"borderless", L"Borderless window...", L"System"}, // 50
    {L"monitor-test", L"Monitor test", L"System"}, // 51
    {L"network", L"Network monitor", L"System"}, // 52
    {L"watch", L"Watch folder...", L"System"}, // 53
    {L"capture-settings", L"Capture settings...", L"Capture"}, // 54
    {L"workflow-1", L"Capture workflow 1", L"Workflows"}, // 55
    {L"workflow-2", L"Capture workflow 2", L"Workflows"}, // 56
    {L"workflow-3", L"Capture workflow 3", L"Workflows"}, // 57
    {L"annotate", L"Annotate full screen", L"Capture"}, // 58
    {L"local-ocr", L"Read text from file...", L"Text and QR"}, // 59
    {L"area", L"Capture area", L"Capture"}, // 60
    {L"desktop", L"Capture full desktop", L"Capture"}, // 61
    {L"project", L"Open editable project...", L"Images"}, // 62
    {L"qr-file", L"Scan QR from file...", L"Text and QR"}, // 63
    {L"qr-screen", L"Scan QR on desktop", L"Text and QR"}, // 64
    {L"scroll-up", L"Scrolling capture upwards", L"Capture"}, // 65
    {L"delay3", L"Capture area in 3 seconds", L"Capture"}, // 66
    {L"pin", L"Pin to screen...", L"Images"}, // 67
    {L"analyze", L"Analyze colors...", L"Images"}, // 68
    {L"contact-sheet", L"Image contact sheet...", L"Image utilities"}, // 69
    {L"gif-trim", L"Trim animated GIF...", L"Video and GIF"}, // 70
    {L"batch-effects", L"Image effects preset...", L"Image utilities"}, // 71
    {L"remove-meta", L"Remove image metadata...", L"Text and data"}, // 72
    {L"save-clipboard", L"Save clipboard image", L"Images"}, // 73
    {L"screen-text", L"Recognize desktop text", L"Text and QR"}, // 74
    {L"clipboard-ocr", L"Recognize clipboard text", L"Text and QR"}, // 75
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

// Both the tray menu and the hotkey chooser use this same tree. Task IDs
// remain unchanged when a utility moves into or out of a submenu.
static const wchar_t *studio_extras_title(LANGID locale) {
    return PRIMARYLANGID(locale) == LANG_RUSSIAN ? L"Дополнительно" : L"Extras";
}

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
    size_t n = (size_t)(need - 1);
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

static void studio_buf_append_task(studio_buf_t *b, const wchar_t *group, unsigned task, const wchar_t *title) {
    char id_buf[32];
    int n = snprintf(id_buf, sizeof(id_buf), "%u", task);
    if (n <= 0) return;
    studio_buf_append_cstr(b, "T\t");
    studio_buf_append_wide(b, group);
    studio_buf_append_cstr(b, "\t");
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
            studio_buf_append_task(b, L"Workflows", studio_profile_task(id), caption);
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

static void studio_emit_group(studio_buf_t *b, const wchar_t *name, bool tray, const wchar_t *workflows_path) {
    if (!wcscmp(name, L"Workflows") && studio_named_profile_entries(b, workflows_path)) return;
    for (unsigned i = 1; i < ARRAYSIZE(studio_tasks); ++i) {
        const StudioTask *t = &studio_tasks[i];
        if (wcscmp(t->group, name)) continue;
        // The two native capture actions have dedicated controls in both UIs.
        if (i == 60 || i == 61) continue;
        if (tray && (i == 1 || i == 11 || i == 16 || i == 20 || i == 22 || i == 54)) continue;
        studio_buf_append_task(b, name, i, t->title);
    }
}

static int64_t studio_menu_data_with_locale(int32_t tray, LANGID locale, const wchar_t *workflows_path,
                                            uint8_t *buf, size_t cap) {
    studio_buf_t out = {0};
    studio_buf_append_cstr(&out, "E\t");
    studio_buf_append_wide(&out, studio_extras_title(locale));
    studio_buf_append_cstr(&out, "\n");
    const wchar_t *groups[] = {
        L"Capture", L"Text and QR", L"Images", L"Workflows",
        L"Video and GIF", L"Image utilities", L"Text and data", L"System"
    };
    for (unsigned i = 0; i < ARRAYSIZE(groups); ++i)
        studio_emit_group(&out, groups[i], tray != 0, workflows_path);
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

int64_t pp_win_studio_menu_data(int32_t tray, uint8_t *buf, size_t cap) {
    return studio_menu_data_with_locale(tray, GetUserDefaultLangID(), NULL, buf, cap);
}

static bool studio_run(unsigned task, HWND foreground) {
    wchar_t args[256], profile[32];
    const wchar_t *key;
    if (task > STUDIO_PROFILE_BASE + 3 && task <= STUDIO_PROFILE_BASE + STUDIO_PROFILE_MAX) {
        swprintf(profile, ARRAYSIZE(profile), L"workflow-%u", task - STUDIO_PROFILE_BASE);
        key = profile;
    } else if (task && task < ARRAYSIZE(studio_tasks)) key = studio_tasks[task].key;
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
    if (!wcsncmp(command, L"workflow-", 9)) {
        unsigned task = studio_profile_task(studio_profile_id(command + 9, NULL));
        return task ? pp_win_studio(task) : 0;
    }
    for (unsigned i = 1; i < ARRAYSIZE(studio_tasks); ++i) {
        if (!wcscmp(studio_tasks[i].key, command)) return pp_win_studio(i);
    }
    return -1;
}
