#pragma once
#include <dpapi.h>

// The tray owns the hooks, single-instance endpoint and updater. Shortcuts run
// on the main thread. A disposable UI process can also use the same queue and
// image store through inherited handles. The hook thread never waits on the UI.
enum { SESSION_POLL, SESSION_KEYS, SESSION_RECORD, SESSION_UPDATE, SESSION_STORE, SESSION_LOAD, SESSION_LANGUAGE, SESSION_TRAY_CLICKS };
#define PP_SESSION_MAGIC 0x50505331u
#define PP_SESSION_CAP (128u * 1024u) // one UTF-8 Windows path + command

typedef struct {
    DWORD magic;
    HANDLE parent, pending, request, reply;
    int op, arg;
    int64_t result;
    uint64_t meta[5];
    LONG last_vk;
    uint8_t data[PP_SESSION_CAP];
    size_t saved_len;
    uint8_t saved[PP_SESSION_CAP];
    WINDOWPLACEMENT placement;
} pp_session_t;

static pp_session_t *session;
static HANDLE session_map;
static HANDLE queue_ready;
static bool in_session;
static HANDLE images[2]; // original behind a pasted file, manual converter

// Borrowed for one MsgWaitForMultipleObjectsEx on the UI thread. The tray
// resets this manual-reset event only after polling the last queued command.
HANDLE pp_win_session_pending(void) {
    return in_session ? session->pending : (g_lock_ready ? queue_ready : NULL);
}

// Only the UI process and its conversion thread use this event. The UI
// creates it before spawning the worker and closes it after joining. One
// wake is sufficient because a turn drains the entire results channel.
static HANDLE worker_pending;

int32_t pp_win_worker_events(int32_t start) {
    if (!start) {
        if (worker_pending) CloseHandle(worker_pending);
        worker_pending = NULL;
        return 1;
    }
    if (!worker_pending) worker_pending = CreateEventW(NULL, FALSE, FALSE, NULL);
    return worker_pending != NULL;
}

HANDLE pp_win_worker_pending(void) { return worker_pending; }
void pp_win_worker_signal(void) {
    if (worker_pending) SetEvent(worker_pending);
}

static LONG process_ui_ru;
static bool session_call(int op, int arg);

int32_t pp_win_system_ru(void) {
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN;
}

PpLang pp_ui_lang(void) {
    return InterlockedCompareExchange(&process_ui_ru, 0, 0)
        ? PP_LANG_RU : PP_LANG_EN;
}

int32_t pp_win_inherited_lang(void) {
    wchar_t tag[3];
    if (GetEnvironmentVariableW(L"PICARINA_UI_LANGUAGE", tag, ARRAYSIZE(tag)) != 2) return -1;
    return !wcscmp(tag, L"ru") ? 1 : !wcscmp(tag, L"en") ? 0 : -1;
}

int32_t pp_win_set_ui_lang(int32_t ru) {
    // Commit local state first. A dead tray must not leave workers on the old language.
    if (!SetEnvironmentVariableW(L"PICARINA_UI_LANGUAGE", ru ? L"ru" : L"en")) return 0;
    InterlockedExchange(&process_ui_ru, !!ru);
    if (g_settings_hwnd) SetWindowTextW(g_settings_hwnd, tr_shell_settings(pp_ui_lang()));
    return !in_session || (session_call(SESSION_LANGUAGE, !!ru) && session->result != 0);
}

static bool session_init(void) {
    session_map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(*session), NULL);
    if (!session_map) return false;
    session = MapViewOfFile(session_map, FILE_MAP_WRITE, 0, 0, sizeof(*session));
    if (!session) return false;
    session->magic = PP_SESSION_MAGIC;
    session->parent = OpenProcess(SYNCHRONIZE, FALSE, GetCurrentProcessId());
    queue_ready = session->pending = CreateEventW(NULL, TRUE, FALSE, NULL);
    session->request = CreateEventW(NULL, FALSE, FALSE, NULL);
    session->reply = CreateEventW(NULL, FALSE, FALSE, NULL);
    return session->parent && queue_ready && session->request && session->reply;
}

static void session_close(void) {
    for (unsigned i = 0; i < 2; ++i) {
        if (images[i]) CloseHandle(images[i]);
        images[i] = NULL;
    }
    if (session) {
        if (session->parent) CloseHandle(session->parent);
        if (session->pending) CloseHandle(session->pending);
        if (session->request) CloseHandle(session->request);
        if (session->reply) CloseHandle(session->reply);
        UnmapViewOfFile(session);
        session = NULL;
        queue_ready = NULL;
    }
    if (session_map) CloseHandle(session_map);
    session_map = NULL;
}

int32_t pp_win_attach_session(uint64_t handle) {
    HANDLE map = (HANDLE)(uintptr_t)handle;
    pp_session_t *s = MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, sizeof(*s));
    if (!s) return 0;
    if (s->magic != PP_SESSION_MAGIC || WaitForSingleObject(s->parent, 0) != WAIT_TIMEOUT) {
        UnmapViewOfFile(s);
        return 0;
    }
    // Only the UI should receive the bridge, never a program that it starts.
    HANDLE inherited[] = {map, s->parent, s->pending, s->request, s->reply};
    for (size_t i = 0; i < sizeof(inherited)/sizeof(*inherited); ++i)
        SetHandleInformation(inherited[i], HANDLE_FLAG_INHERIT, 0);
    session_map = map;
    session = s;
    in_session = true;
    return 1;
}

int32_t pp_win_save_session(const uint8_t *data, size_t len) {
    if (!session || !len || len > sizeof(session->saved)) return 0;
    memcpy(session->saved, data, len);
    session->saved_len = len;
    return 1;
}

int64_t pp_win_load_session(uint8_t *data, size_t cap) {
    if (!session || session->saved_len > sizeof(session->saved)) return 0;
    return copy_bytes_to_buf(session->saved, session->saved_len, data, cap);
}

// Only the consumer resets queue_ready, under the same lock as the producer.
// Events arriving during process teardown stay queued for the next session.
int32_t pp_win_wait_event(uint32_t timeout) {
    // Direct capture leaves the renderer and system message windows on this
    // thread. Dispatch their notifications without polling or extending the
    // updater's deadline. The command event always has priority.
    ULONGLONG started = GetTickCount64();
    DWORD left = timeout;
    DWORD flags = MWMO_INPUTAVAILABLE;
    for (;;) {
        DWORD rc = MsgWaitForMultipleObjectsEx(1, &queue_ready, left, QS_ALLINPUT, flags);
        if (rc == WAIT_OBJECT_0) break;
        if (rc == WAIT_TIMEOUT) return 0;
        if (rc != WAIT_OBJECT_0 + 1) return -1;
        MSG msg;
        // A sent message may already have been dispatched by PeekMessage.
        // If the queue is empty, wait for new input rather than a stale bit.
        flags = 0;
        for (int i = 0; i < 32 && PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE); ++i) {
            if (msg.message == WM_QUIT) return -1;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            flags = MWMO_INPUTAVAILABLE;
        }
        if (timeout != INFINITE) {
            ULONGLONG elapsed = GetTickCount64() - started;
            if (elapsed >= timeout) return 0;
            left = timeout - (DWORD)elapsed;
        }
    }
    EnterCriticalSection(&g_lock);
    pp_event_t *first = &g_queue[g_q_head];
    bool quit = g_q_count && (first->kind == PP_EV_TRAY_EXIT ||
        (first->kind == PP_EV_IPC_COMMAND && first->payload_len == 4 && !memcmp(first->payload, "quit", 4)));
    bool shortcut = g_q_count && first->kind == PP_EV_HOTKEY_FIRED;
    LeaveCriticalSection(&g_lock);
    return quit ? -1 : shortcut ? 2 : 1;
}

static bool session_call(int op, int arg) {
    session->op = op;
    session->arg = arg;
    HANDLE waits[] = {session->reply, session->parent};
    return SetEvent(session->request) && WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0;
}

// Preserve the two user-facing originals without retaining decoded images or
// large buffers in the tray. The temporary files cannot be opened by another
// process, are protected in chunks by the tray, and disappear with its handles.
static HANDLE temporary_image(void) {
    wchar_t dir[MAX_PATH], path[MAX_PATH + 64], id[40];
    GUID guid;
    DWORD n = GetTempPathW(MAX_PATH, dir);
    if (!n || n >= MAX_PATH || FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(&guid, id, 40))
        return NULL;
    swprintf(path, MAX_PATH + 64, L"%lsPicarina-%ls.tmp", dir, id);
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_NEW,
        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    return file == INVALID_HANDLE_VALUE ? NULL : file;
}

static bool image_chunk(unsigned slot, bool save) {
    if (slot >= 2 || !session->meta[1] || session->meta[1] > PP_SESSION_CAP) return false;
    DWORD len = (DWORD)session->meta[1], done = 0;
    if (session->meta[0] == 0) {
        if (save) {
            if (images[slot]) CloseHandle(images[slot]);
            images[slot] = temporary_image();
        } else if (!SetFilePointerEx(images[slot], (LARGE_INTEGER){0}, NULL, FILE_BEGIN)) return false;
    }
    HANDLE file = images[slot];
    if (!file) return false;
    DWORD block = CRYPTPROTECTMEMORY_BLOCK_SIZE;
    DWORD size = (len + block - 1) / block * block;
    if (save) {
        memset(session->data + len, 0, size - len);
        return CryptProtectMemory(session->data, size, CRYPTPROTECTMEMORY_SAME_PROCESS) &&
            WriteFile(file, session->data, size, &done, NULL) && done == size;
    }
    return ReadFile(file, session->data, size, &done, NULL) && done == size &&
        CryptUnprotectMemory(session->data, size, CRYPTPROTECTMEMORY_SAME_PROCESS);
}

static int32_t transfer_image(uint32_t slot, const uint8_t *src, uint8_t *dst, size_t len) {
    if (!session || !len || slot >= 2) return 0;
    bool ok = true;
    for (size_t pos = 0; pos < len;) {
        size_t size = len - pos > PP_SESSION_CAP ? PP_SESSION_CAP : len - pos;
        session->meta[0] = pos;
        session->meta[1] = size;
        if (src) memcpy(session->data, src + pos, size);
        ok = in_session ? session_call(src ? SESSION_STORE : SESSION_LOAD, (int)slot) && session->result
                        : image_chunk(slot, src != NULL);
        if (!ok) break;
        if (dst) memcpy(dst + pos, session->data, size);
        pos += size;
    }
    SecureZeroMemory(session->data, sizeof(session->data));
    return ok;
}

int32_t pp_win_save_image(uint32_t slot, const uint8_t *src, size_t len) {
    return transfer_image(slot, src, NULL, len);
}

int32_t pp_win_load_image(uint32_t slot, uint8_t *dst, size_t len) {
    return transfer_image(slot, NULL, dst, len);
}

static int64_t session_poll(uint64_t *meta, uint8_t *buf, size_t cap) {
    if (WaitForSingleObject(session->parent, 0) != WAIT_TIMEOUT) {
        meta[0] = PP_EV_TRAY_EXIT;
        return 0;
    }
    if (WaitForSingleObject(session->pending, 0) != WAIT_OBJECT_0) {
        meta[0] = PP_EV_NONE;
        return 0;
    }
    if (!session_call(SESSION_POLL, (int)(cap > PP_SESSION_CAP ? PP_SESSION_CAP : cap))) {
        meta[0] = PP_EV_TRAY_EXIT;
        return 0;
    }
    memcpy(meta, session->meta, sizeof(session->meta));
    InterlockedExchange(&g_last_fired_vk_shared, session->last_vk);
    if (session->result <= 0) return session->result;
    if ((uint64_t)session->result > sizeof(session->data)) return 0;
    return copy_bytes_to_buf(session->data, (size_t)session->result, buf, cap);
}

int32_t pp_win_session_update(int32_t action, const uint8_t *version, size_t len, uint8_t *result, size_t cap) {
    if (!in_session) return pp_win_update_control(action, version, len, result, cap);
    if (len >= 40) return -2;
    memcpy(session->data, version, len);
    session->data[len] = 0;
    if (!session_call(SESSION_UPDATE, action)) return -2;
    if (session->result > 0) {
        if ((uint64_t)session->result > cap || session->result > 64) return -2;
        memcpy(result, session->data, (size_t)session->result);
    }
    return (int32_t)session->result;
}

static int64_t poll_queued_event(uint64_t *meta, uint8_t *buf, size_t buf_cap);

static int64_t serve_request(DWORD pid) {
    int arg = session->arg;
    switch (session->op) {
    case SESSION_POLL: {
        if (arg < 0 || (size_t)arg > sizeof(session->data)) return 0;
        int64_t n = poll_queued_event(session->meta, session->data, (size_t)arg);
        session->last_vk = InterlockedCompareExchange(&g_last_fired_vk_shared, 0, 0);
        if (session->meta[0] == PP_EV_HOTKEY_FIRED || session->meta[0] == PP_EV_TRAY_CLICK ||
            (session->meta[0] == PP_EV_IPC_COMMAND &&
             ((n == 13 && !memcmp(session->data,"open-settings",13)) ||
              (n == 16 && !memcmp(session->data,"capture-settings",16)))))
            AllowSetForegroundWindow(pid);
        return n;
    }
    case SESSION_KEYS:
        if (arg < 0 || (unsigned)arg > PP_MAX_HOTKEYS) return 0;
        return pp_win_set_hotkeys(session->data, (size_t)arg * 16, (uint32_t)arg);
    case SESSION_RECORD:
        return pp_win_set_recording(arg);
    case SESSION_LANGUAGE:
        return pp_win_set_ui_lang(arg);
    case SESSION_TRAY_CLICKS:
        return pp_win_set_tray_clicks((uint32_t)arg);
    case SESSION_UPDATE:
        return pp_win_update_control(arg, session->data, strnlen((char *)session->data, 40), session->data, 64);
    case SESSION_STORE:
    case SESSION_LOAD:
        return image_chunk((unsigned)arg, session->op == SESSION_STORE);
    default:
        return -1;
    }
}

static bool start_session(PROCESS_INFORMATION *pi) {
    wchar_t exe[4096], cmd[4200];
    DWORD n = GetModuleFileNameW(NULL, exe, 4096);
    if (!n || n >= 4096) return false;
    swprintf(cmd, 4200, L"\"%ls\" --ui-session %llu", exe, (unsigned long long)(uintptr_t)session_map);
    STARTUPINFOEXW info = {0};
    info.StartupInfo.cb = sizeof(info);
    info.StartupInfo.dwFlags = STARTF_FORCEOFFFEEDBACK;
    HANDLE handles[] = {session_map, session->parent, queue_ready, session->request, session->reply};
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
    info.lpAttributeList = malloc(bytes);
    if (!info.lpAttributeList) return false;
    bool ok = false;
    if (InitializeProcThreadAttributeList(info.lpAttributeList, 1, 0, &bytes)) {
        for (size_t i = 0; i < sizeof(handles)/sizeof(*handles); ++i)
            SetHandleInformation(handles[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        ok = UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            handles, sizeof(handles), NULL, NULL) &&
            CreateProcessW(exe, cmd, NULL, NULL, TRUE, DETACHED_PROCESS | EXTENDED_STARTUPINFO_PRESENT,
                NULL, NULL, &info.StartupInfo, pi);
        for (size_t i = 0; i < sizeof(handles)/sizeof(*handles); ++i)
            SetHandleInformation(handles[i], HANDLE_FLAG_INHERIT, 0);
        DeleteProcThreadAttributeList(info.lpAttributeList);
    }
    free(info.lpAttributeList);
    return ok;
}

int32_t pp_win_run_session(void) {
    PROCESS_INFORMATION pi = {0};
    ResetEvent(session->request);
    ResetEvent(session->reply);
    if (!start_session(&pi)) return -1;
    CloseHandle(pi.hThread);
    HANDLE waits[] = {pi.hProcess, session->request};
    bool consumed = false;
    while (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
        session->result = serve_request(pi.dwProcessId);
        if (session->op == SESSION_POLL && session->result >= 0 && session->meta[0] != PP_EV_NONE)
            consumed = true;
        SetEvent(session->reply);
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    // A crashed editor must never leave the global shortcuts in record mode.
    pp_win_set_recording(0);
    if (code != 0) update_close();
    // Recover only after consuming an event, so a startup error cannot
    // continuously relaunch the same failed command.
    if (code != 0 && code != 10 && consumed) return -2;
    return (int32_t)code;
}
