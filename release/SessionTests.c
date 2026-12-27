// Exercise the real inherited-handle bridge with no system hooks or clipboard.
#include <windows.h>
static SHORT key_state[256];
static HWND mouse_target;
static int hook_installs, hook_removals;
static HHOOK test_hook(int type, HOOKPROC callback, HINSTANCE module, DWORD thread) {
    if (type != WH_MOUSE_LL || !callback || !module || thread) return NULL;
    ++hook_installs;
    return (HHOOK)&hook_installs;
}
static BOOL test_unhook(HHOOK hook) {
    if (hook != (HHOOK)&hook_installs) return FALSE;
    ++hook_removals;
    return TRUE;
}
#define SetWindowsHookExW test_hook
#define UnhookWindowsHookEx test_unhook
#define GetAsyncKeyState(vk) key_state[(vk)]
#define CallNextHookEx(hook, code, wp, lp) 0
#define WindowFromPoint(pt) mouse_target
#define GetForegroundWindow() NULL
#define PP_SESSION_TEST
#include "../native/pp_win.c"
#include "../native/ui_wait.h"
#include <stdio.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "Session test failed at %d: %s\n", __LINE__, #x); \
    return __LINE__; \
} } while (0)

static const size_t sizes[] = {1, 16, PP_SESSION_CAP - 1, PP_SESSION_CAP,
                               PP_SESSION_CAP + 1, 32 * 1024 * 1024 + 3};

static int test_worker_wake(void) {
    HANDLE handles[5] = {CreateEventW(NULL, FALSE, FALSE, NULL),
                         CreateEventW(NULL, FALSE, FALSE, NULL)};
    HANDLE timer = NULL;
    CHECK(handles[0] && handles[1] && !pp_win_worker_pending());
    CHECK(pp_win_worker_events(1));
    HANDLE worker = pp_win_worker_pending();
    CHECK(worker && WaitForSingleObject(worker, 0) == WAIT_TIMEOUT);
    // A result queued before the UI starts waiting must stay observable.
    // The two existing handles keep priority, including the frame token.
    pp_win_worker_signal();
    pp_win_worker_signal();
    CHECK(SetEvent(handles[1]));
    CHECK(pp_wait_for_ui(handles, 2, 16, NULL) == WAIT_OBJECT_0 + 1);
    CHECK(pp_wait_for_ui(handles, 2, 14, &timer) == WAIT_OBJECT_0 + 2);
    CHECK(WaitForSingleObject(worker, 0) == WAIT_TIMEOUT);
    pp_win_worker_signal();
    // Conversion can complete with no live windows.
    HANDLE empty[2] = {0};
    CHECK(pp_wait_for_ui(empty, 0, 250, NULL) == WAIT_OBJECT_0);
    CHECK(pp_win_worker_events(0) && !pp_win_worker_pending());
    if (timer && timer != INVALID_HANDLE_VALUE) CloseHandle(timer);
    CloseHandle(handles[1]);
    CloseHandle(handles[0]);
    return 0;
}

static void fill_image(uint8_t *data, size_t n, unsigned seed) {
    for (size_t i = 0; i < n; ++i) data[i] = (uint8_t)(i*7 + (i >> 16) + seed);
}

static int test_local_images(void) {
    const size_t n = 2 * PP_SESSION_CAP + 13;
    uint8_t *expected = malloc(n), *actual = malloc(n);
    CHECK(expected && actual && !in_session);
    CHECK(!pp_win_load_image(0, actual, n));
    CHECK(!pp_win_save_image(2, expected, n));
    for (unsigned slot = 0; slot < 2; ++slot) {
        fill_image(expected, n, slot);
        CHECK(pp_win_save_image(slot, expected, n));
    }
    for (unsigned i = 0; i < 4; ++i) {
        fill_image(expected, n, i % 2);
        CHECK(pp_win_load_image(i % 2, actual, n) && !memcmp(actual, expected, n));
    }
    free(actual);
    free(expected);
    return 0;
}

static int child(const char *handle) {
    CHECK(pp_win_attach_session(strtoull(handle, NULL, 10)));
    uint8_t mode[2] = {0};
    CHECK(pp_win_load_session(mode, sizeof(mode)) == 2);
    CHECK(pp_win_set_ui_lang(mode[1] == 'w'));
    CHECK(pp_win_set_tray_clicks(mode[1] == 'w' ? TRAY_MIDDLE : TRAY_DOUBLE | TRAY_RIGHT));
    CHECK(pp_ui_lang() == (mode[1] == 'w' ? PP_LANG_RU : PP_LANG_EN));
    unsigned index = mode[0], slot = index % 2;
    CHECK(index < sizeof(sizes) / sizeof(*sizes));
    size_t n = sizes[index];
    uint8_t *expected = malloc(n), *actual = malloc(n);
    CHECK(expected && actual);
    fill_image(expected, n, index + (mode[1] == 'm' ? 17 : 0));
    if (mode[1] == 'w') {
        CHECK(pp_win_save_image(slot, expected, n));
        uint64_t meta[5] = {0};
        uint8_t message[7000];
        HANDLE pending = pp_win_session_pending();
        CHECK(pending && MsgWaitForMultipleObjectsEx(1, &pending, 0, QS_ALLINPUT,
                                                      MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0);
        CHECK(pp_win_poll_event(meta, 5, message, 1024) == -7000);
        CHECK(WaitForSingleObject(pending, 0) == WAIT_OBJECT_0);
        CHECK(pp_win_poll_event(meta, 5, message, sizeof(message)) == 7000);
        CHECK(WaitForSingleObject(pending, 0) == WAIT_TIMEOUT);
        CHECK(meta[0] == PP_EV_IPC_COMMAND && message[22] == index);
        CHECK(pp_win_poll_event(meta, 5, message, sizeof(message)) == 0 && !meta[0]);
    } else {
        for (int i = 0; i < 2; ++i) {
            memset(actual, 0, n);
            CHECK(pp_win_load_image(slot, actual, n));
            CHECK(!memcmp(expected, actual, n));
        }
        CHECK(!pp_win_load_image(2, actual, n));
    }
    free(actual);
    free(expected);
    return 0;
}

static HDROP make_drop(const wchar_t *paths, size_t bytes) {
    HGLOBAL mem = GlobalAlloc(GHND, sizeof(DROPFILES) + bytes);
    DROPFILES *drop = GlobalLock(mem);
    if (!drop) { GlobalFree(mem); return NULL; }
    drop->pFiles = sizeof(DROPFILES);
    drop->fWide = TRUE;
    memcpy(drop + 1, paths, bytes);
    GlobalUnlock(mem);
    return (HDROP)mem;
}

static int test_capture_menu(void) {
    CHECK(!wcscmp(studio_tasks[11].key, L"record"));
    CHECK(!wcscmp(studio_tasks[11].title, L"Record screen"));
    CHECK(!wcscmp(studio_tasks[11].group, L"Video and GIF"));
    CHECK(!wcscmp(studio_tasks[12].key, L"gif"));
    CHECK(!wcscmp(studio_tasks[12].group, L"Video and GIF"));
    CHECK(!wcscmp(studio_tasks[41].key, L"play"));
    for (unsigned tray = 0; tray <= 1; ++tray) {
        // Exercise the exact UTF-8 menu payload the Blood renderer consumes.
        uint8_t data[32768];
        int64_t n = studio_menu_data(tray, L"", data, sizeof(data)-1);
        CHECK(n > 0 && n < (int64_t)sizeof(data));
        CHECK(studio_menu_data(tray, L"", NULL, 0) == -n);
        data[n] = 0;
        CHECK(!strncmp((char *)data, "E\tExtras\n", 9));
        unsigned counts[ARRAYSIZE(studio_tasks)] = {0};
        bool seen_record_in_video = false, seen_gif_in_video = false;
        char *line = strchr((char *)data, '\n')+1;
        while (*line) {
            char group[64] = {0};
            unsigned id = 0;
            CHECK(sscanf(line, "T\t%63[^\t]\t%u\t", group, &id) == 2 && id && id < ARRAYSIZE(counts));
            ++counts[id];
            if (!strcmp(group, "Video and GIF")) {
                if (id == 11) seen_record_in_video = true;
                if (id == 12) seen_gif_in_video = true;
            }
            char *end = strchr(line, '\n');
            CHECK(end);
            line = end+1;
        }
        CHECK(seen_record_in_video == (tray == 0));
        CHECK(seen_gif_in_video);
        for (unsigned task = 1; task < ARRAYSIZE(studio_tasks); ++task) {
            bool hidden = task == 22 || task == 23 || task == 41 || task == 60 || task == 61;
            bool on_root = task == 1 || task == 11 || task == 16 || task == 20 || task == 54;
            CHECK(counts[task] == (unsigned)(!hidden && !(tray && on_root)));
        }
    }
    return 0;
}

static int test_profile_menu(void) {
    CHECK(studio_profile_task(1) == 55 && studio_profile_task(3) == 57);
    CHECK(studio_profile_task(45) == 1045 && studio_profile_task(0) == 0);
    CHECK(studio_profile_id(L"60000", NULL) == 60000);
    CHECK(!studio_profile_id(L"0", NULL) && !studio_profile_id(L"60001", NULL));
    CHECK(!studio_profile_id(L"21x", NULL) && !studio_profile_id(L"03", NULL));
    wchar_t temp[MAX_PATH], file[MAX_PATH];
    DWORD size = GetTempPathW(ARRAYSIZE(temp), temp);
    CHECK(size && size < ARRAYSIZE(temp) && GetTempFileNameW(temp, L"pic", 0, file));
    const wchar_t text[] = L"\ufeff[Workflows]\r\n1=Review\r\n45=\u0424\u043e\u0442\u043e & Art\r\n123456=Bad\r\n";
    HANDLE stream = CreateFileW(file, GENERIC_WRITE, 0, NULL, TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(stream != INVALID_HANDLE_VALUE);
    DWORD bytes;
    CHECK(WriteFile(stream, text, sizeof(text)-sizeof(wchar_t), &bytes, NULL));
    CloseHandle(stream);
    studio_buf_t data = {0};
    CHECK(studio_profile_entries_from_path(&data, file));
    CHECK(DeleteFileW(file));
    const char expected[] = "T\tWorkflows\t55\t1. Review\nT\tWorkflows\t1045\t45. Фото & Art\n";
    CHECK(!data.oom && data.len == sizeof(expected)-1 && !memcmp(data.data, expected, data.len));
    free(data.data);
    return 0;
}

static void key_event(DWORD vk, bool down) {
    // Low-level hooks see the previous async state for the current key.
    KBDLLHOOKSTRUCT key = {.vkCode = vk};
    kbd_hook_proc(HC_ACTION, down ? WM_KEYDOWN : WM_KEYUP, (LPARAM)&key);
    key_state[vk] = down ? (SHORT)0x8000 : 0;
}

static bool record_event(uint64_t kind, uint8_t mods, uint16_t vk, uint8_t mouse) {
    uint64_t event[5] = {0};
    return !pp_win_poll_event(event, 5, NULL, 0) && event[0] == kind &&
           event[1] == mods && event[2] == vk && event[3] == mouse;
}

static int test_mouse_hook_lifetime(void) {
    pp_hotkey_t *bindings = calloc(2, sizeof(*bindings));
    CHECK(bindings);
    bindings[0] = (pp_hotkey_t){.id=1, .vk='V', .mods=PP_MOD_CTRL};
    tray_wnd_proc(NULL, PP_WM_SET_HOTKEYS, 1, (LPARAM)bindings);
    CHECK(!g_mouse_hook && !hook_installs);
    bindings = calloc(2, sizeof(*bindings));
    CHECK(bindings);
    bindings[0] = g_hotkeys[0];
    bindings[1] = (pp_hotkey_t){.id=2, .mouse_mask=PP_MOUSE_X1};
    tray_wnd_proc(NULL, PP_WM_SET_HOTKEYS, 2, (LPARAM)bindings);
    CHECK(g_mouse_hook && hook_installs == 1);
    tray_wnd_proc(NULL, PP_WM_SET_RECORD, 1, 0);
    tray_wnd_proc(NULL, PP_WM_SET_RECORD, 0, 0);
    CHECK(g_mouse_hook && hook_installs == 1 && !hook_removals);
    g_mouse_mask = g_active_mouse = PP_MOUSE_X1;
    g_active_binding_id = 2;
    tray_wnd_proc(NULL, PP_WM_SET_HOTKEYS, 0, 0);
    CHECK(!g_mouse_hook && !g_mouse_mask && !g_active_mouse && !g_active_binding_id);
    bindings = calloc(1, sizeof(*bindings));
    CHECK(bindings);
    bindings[0] = (pp_hotkey_t){.id=3, .mods=PP_MOD_CTRL, .modifiers_only=1};
    tray_wnd_proc(NULL, PP_WM_SET_HOTKEYS, 1, (LPARAM)bindings);
    CHECK(g_mouse_hook && hook_installs == 2);
    key_event(VK_LCONTROL, true);
    MSLLHOOKSTRUCT mouse = {0};
    mouse_hook_proc(HC_ACTION, WM_LBUTTONDOWN, (LPARAM)&mouse);
    mouse_hook_proc(HC_ACTION, WM_LBUTTONUP, (LPARAM)&mouse);
    key_event(VK_LCONTROL, false);
    CHECK(!g_mod_only_candidate && !g_q_count);
    tray_wnd_proc(NULL, PP_WM_SET_HOTKEYS, 0, 0);
    CHECK(!g_mouse_hook && hook_removals == 2);
    return 0;
}

static int test_hotkey_recording(void) {
    g_hwnd = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, NULL, NULL, GetModuleHandleW(NULL), NULL);
    CHECK(g_hwnd);

    // A missed Win release must not leak into a fresh recording.
    key_event(VK_LWIN, true);
    key_state[VK_LWIN] = 0;
    tray_wnd_proc(g_hwnd, PP_WM_SET_RECORD, 1, 0);
    CHECK(!g_mods && g_mouse_hook);
    key_event(VK_LCONTROL, true);
    key_event(VK_RSHIFT, true);
    key_event('A', true);
    CHECK(record_event(PP_EV_RECORD_LIVE, PP_MOD_CTRL, 0, 0));
    CHECK(record_event(PP_EV_RECORD_LIVE, PP_MOD_CTRL | PP_MOD_SHIFT, 0, 0));
    CHECK(record_event(PP_EV_RECORD_CAPTURED, PP_MOD_CTRL | PP_MOD_SHIFT, 'A', 0));
    tray_wnd_proc(g_hwnd, PP_WM_SYNC_MOUSE, 0, 0);
    CHECK(!g_mouse_hook);
    key_event('A', false);
    key_event(VK_RSHIFT, false);
    key_event(VK_LCONTROL, false);

    // A real Win chord still works when one side is released.
    key_event(VK_RWIN, true);
    tray_wnd_proc(g_hwnd, PP_WM_SET_RECORD, 1, 0);
    key_event(VK_LWIN, true);
    key_event(VK_LWIN, false);
    CHECK(record_event(PP_EV_RECORD_LIVE, PP_MOD_WIN, 0, 0));
    CHECK(g_mod_timer_running && g_mods == PP_MOD_WIN);
    key_state[VK_RWIN] = 0;
    g_mod_hold_start_tick -= 1000;
    tray_wnd_proc(g_hwnd, WM_TIMER, PP_TIMER_MOD_RECORD, 0);
    CHECK(record_event(PP_EV_RECORD_LIVE, 0, 0, 0));
    CHECK(!g_mod_timer_running && g_recording);

    // Ignore a plain settings click even if Win was released between events.
    mouse_target = g_hwnd;
    CHECK(SetPropW(mouse_target, L"Picarina.Settings", (HANDLE)1));
    key_event(VK_LWIN, true);
    key_state[VK_LWIN] = 0;
    MSLLHOOKSTRUCT mouse = {0};
    mouse_hook_proc(HC_ACTION, WM_LBUTTONDOWN, (LPARAM)&mouse);
    mouse_hook_proc(HC_ACTION, WM_LBUTTONUP, (LPARAM)&mouse);
    CHECK(record_event(PP_EV_RECORD_LIVE, PP_MOD_WIN, 0, 0));
    CHECK(g_recording && !g_record_mouse_peak && !g_mods);
    RemovePropW(mouse_target, L"Picarina.Settings");
    mouse_target = NULL;

    // Losing a release right before capture must also leave Escape usable.
    tray_wnd_proc(g_hwnd, PP_WM_SET_RECORD, 1, 0);
    key_event(VK_RWIN, true);
    key_state[VK_RWIN] = 0;
    key_event(VK_ESCAPE, true);
    key_event(VK_ESCAPE, false);
    CHECK(record_event(PP_EV_RECORD_LIVE, PP_MOD_WIN, 0, 0));
    CHECK(record_event(PP_EV_RECORD_CANCELLED, 0, 0, 0));

    tray_wnd_proc(g_hwnd, PP_WM_SET_RECORD, 1, 0);
    // The delayed cancellation must not disarm a new recording.
    tray_wnd_proc(g_hwnd, PP_WM_SYNC_MOUSE, 0, 0);
    CHECK(g_mouse_hook);
    key_event(VK_LWIN, true);
    mouse_hook_proc(HC_ACTION, WM_LBUTTONDOWN, (LPARAM)&mouse);
    key_event(VK_LWIN, false);
    mouse_hook_proc(HC_ACTION, WM_LBUTTONUP, (LPARAM)&mouse);
    CHECK(record_event(PP_EV_RECORD_LIVE, PP_MOD_WIN, 0, 0));
    CHECK(record_event(PP_EV_RECORD_LIVE, PP_MOD_WIN, 0, PP_MOUSE_L));
    CHECK(record_event(PP_EV_RECORD_CAPTURED, PP_MOD_WIN, 0, PP_MOUSE_L));
    tray_wnd_proc(g_hwnd, PP_WM_SYNC_MOUSE, 0, 0);
    CHECK(!g_mouse_hook && hook_installs == hook_removals);
    CHECK(DestroyWindow(g_hwnd));
    g_hwnd = NULL;
    return 0;
}

static int test_tray_clicks(void) {
    HWND hwnd = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, NULL, NULL, GetModuleHandleW(NULL), NULL);
    CHECK(hwnd);
    POINT pt = {-172, 480};
    uint64_t meta[5];
    uint8_t buf[128];
    CHECK(pp_win_set_tray_clicks(TRAY_LEFT | TRAY_DOUBLE | TRAY_MIDDLE | TRAY_RIGHT));
    tray_mouse(hwnd, WM_LBUTTONUP, pt, false);
    CHECK(tray_left_pending && !pp_win_wait_event(0));
    tray_mouse(hwnd, WM_LBUTTONDBLCLK, pt, false);
    tray_mouse(hwnd, WM_LBUTTONUP, pt, false);
    tray_wnd_proc(hwnd, WM_TIMER, PP_TIMER_TRAY_LEFT, 0);
    CHECK(pp_win_poll_event(meta, 5, buf, sizeof(buf)) > 0 && meta[0] == PP_EV_TRAY_CLICK);
    CHECK(meta[4] == (TRAY_DOUBLE << 1) && !pp_win_wait_event(0));

    tray_mouse(hwnd, WM_LBUTTONUP, pt, false);
    tray_wnd_proc(hwnd, WM_TIMER, PP_TIMER_TRAY_LEFT, 0);
    CHECK(pp_win_poll_event(meta, 5, buf, sizeof(buf)) > 0 && meta[4] == (TRAY_LEFT << 1));
    CHECK((int32_t)meta[1] == pt.x && meta[2] == (uint32_t)pt.y);
    tray_mouse(hwnd, WM_MBUTTONUP, pt, false);
    tray_mouse(hwnd, WM_RBUTTONUP, pt, false);
    CHECK(pp_win_poll_event(meta, 5, buf, sizeof(buf)) > 0 && meta[4] == (TRAY_MIDDLE << 1));
    CHECK(pp_win_poll_event(meta, 5, buf, sizeof(buf)) > 0 && meta[4] == (TRAY_RIGHT << 1));

    CHECK(pp_win_set_tray_clicks(TRAY_LEFT));
    tray_mouse(hwnd, WM_LBUTTONUP, pt, false);
    CHECK(!tray_left_pending && pp_win_poll_event(meta, 5, buf, sizeof(buf)) > 0 && meta[4] == (TRAY_LEFT << 1));
    CHECK(pp_win_set_tray_clicks(0));
    tray_mouse(hwnd, WM_LBUTTONUP, pt, false);
    tray_mouse(hwnd, WM_LBUTTONDBLCLK, pt, false);
    tray_mouse(hwnd, WM_MBUTTONUP, pt, false);
    tray_mouse(hwnd, WM_RBUTTONUP, pt, false);
    CHECK(!pp_win_wait_event(0));
    tray_mouse(hwnd, WM_RBUTTONUP, pt, true);
    CHECK(pp_win_poll_event(meta, 5, buf, sizeof(buf)) > 0 && meta[0] == PP_EV_TRAY_CLICK && !meta[4]);
    CHECK(pp_win_set_tray_clicks(TRAY_DOUBLE | TRAY_RIGHT));
    CHECK(DestroyWindow(hwnd));
    return 0;
}

static int test_local_queue(void) {
    HANDLE waits[2] = {0};
    uint64_t meta[5] = {0};
    uint8_t buf[64];
    CHECK(queue_ready && pp_win_session_pending() == queue_ready && !pp_win_wait_event(0));
    g_hotkeys[0] = (pp_hotkey_t){.id = 42, .vk = VK_SNAPSHOT, .shortcut_mode = PP_SHORTCUT_SCREENSHOT};
    g_hotkey_count = 1;
    KBDLLHOOKSTRUCT key = {.vkCode = VK_SNAPSHOT};
    // Both presses are swallowed, but auto-repeat must enqueue only one shortcut.
    for (int i = 0; i < 2; ++i)
        CHECK(kbd_hook_proc(HC_ACTION, WM_KEYDOWN, (LPARAM)&key) == 1);
    key_event(VK_SNAPSHOT, false);
    g_hotkey_count = 0;
    push_event(PP_EV_IPC_COMMAND, 0, 0, 0, 0, (const uint8_t *)"grab", 4);
    CHECK(pp_win_wait_event(0) == 2 && pp_win_wait_event(0) == 2);
    CHECK(pp_wait_for_ui(waits, 0, 0, NULL) == WAIT_OBJECT_0);
    CHECK(!pp_win_poll_event(meta, 5, NULL, 0) && meta[0] == PP_EV_HOTKEY_FIRED && meta[1] == 42);
    CHECK(pp_win_wait_event(0) == 1);
    CHECK(pp_win_poll_event(meta, 5, buf, 3) == -4 && meta[0] == PP_EV_IPC_COMMAND);
    CHECK(pp_wait_for_ui(waits, 0, 0, NULL) == WAIT_OBJECT_0);
    CHECK(pp_win_poll_event(meta, 5, buf, 4) == 4 && !memcmp(buf, "grab", 4));
    CHECK(!pp_win_wait_event(0) && pp_wait_for_ui(waits, 0, 0, NULL) != WAIT_OBJECT_0);

    // A new notification after draining must survive a higher-priority preview.
    update_available = true;
    wcscpy(update_title, L"Test");
    push_event(PP_EV_TRAY_CLICK, 11, 22, 0, 0, NULL, 0);
    shot_result.kind = PP_EV_SCREENSHOT;
    shot_result.width = 320;
    shot_result.height = 200;
    shot_result.pw = shot_result.ph = 1;
    memcpy(shot_result.rgba, "RGBA", 4);
    CHECK(pp_win_poll_event(meta, 5, buf, 3) == -4);
    CHECK(pp_win_poll_event(meta, 5, buf, sizeof(buf)) == 4 && !memcmp(buf, "RGBA", 4));
    CHECK(meta[0] == PP_EV_SCREENSHOT && meta[1] == 320 && meta[2] == 200 && meta[3] == 1 && meta[4] == 1);
    CHECK(pp_wait_for_ui(waits, 0, 0, NULL) == WAIT_OBJECT_0 && pp_win_wait_event(0) == 1);
    CHECK(pp_win_poll_event(meta, 5, buf, 3) == -4 && meta[0] == PP_EV_TRAY_CLICK);
    CHECK(pp_win_wait_event(0) == 1);
    CHECK(pp_win_poll_event(meta, 5, buf, 4) == 4 && !memcmp(buf, "Test", 4));
    CHECK(meta[0] == PP_EV_TRAY_CLICK && meta[1] == 11 && meta[2] == 22 && !meta[3] && meta[4] == 1);
    update_available = false;
    wcscpy(update_title, L"Picarina");
    CHECK(!pp_win_poll_event(meta, 5, buf, sizeof(buf)) && meta[0] == PP_EV_NONE);
    CHECK(!pp_win_wait_event(0));
    push_event(PP_EV_TRAY_EXIT, 0, 0, 0, 0, NULL, 0);
    CHECK(pp_win_wait_event(0) == -1);
    CHECK(!pp_win_poll_event(meta, 5, NULL, 0) && meta[0] == PP_EV_TRAY_EXIT);
    CHECK(!pp_win_wait_event(0));
    // A local session can be torn down with a pending result and input target.
    uint32_t pixels[4] = {0};
    Screenshot s = {.w=2, .h=2, .original.pixels=pixels};
    shot_card_keep(&s, (RECT){0, 0, 2, 2});
    shot_result.kind = PP_EV_SCREENSHOT;
    edit_menu_owner = (HWND)(uintptr_t)1;
    CHECK(shot_cards && shot_card_bytes == sizeof(pixels));
    pp_win_end_local_ui();
    CHECK(!shot_cards && !shot_card_bytes && !shot_result.kind && !edit_menu_owner);
    return 0;
}

static int test_picker_commands(void) {
    // Simulate WM_HOTKEY messages without registering keys on the user's desktop.
    HWND window = (HWND)(uintptr_t)42;
    picker_window = window;
    uint64_t meta[5] = {0};
    for (unsigned i = 0; i < ARRAYSIZE(picker_keys); ++i) {
        if (picker_keys[i].vk == VK_RIGHT || picker_keys[i].vk == VK_RETURN)
            card_proc(window, WM_HOTKEY, PICK_BASE + i, 0, 0, 0);
    }
    CHECK(pp_win_poll_event(meta, 5, NULL, 0) == 0);
    CHECK(meta[0] == PP_EV_CHOOSER_KEY && meta[1] == 42 && meta[2] == PICK_NEXT);
    CHECK(pp_win_poll_event(meta, 5, NULL, 0) == 0);
    CHECK(meta[2] == PICK_ACCEPT && !picker_action && !picker_steps);
    picker_window = NULL;
    picker_target = 0;
    return 0;
}

static int test_drop(void) {
    const wchar_t path[] = L"C:\\My Pictures\\\u0424\u043e\u0442\u043e.png\0";
    const wchar_t multiple[] = L"C:\\a.png\0C:\\b.jpg\0";
    uint64_t meta[5] = {0};
    uint8_t buf[128] = {0};
    HDROP drop = make_drop(path, sizeof(path));
    CHECK(drop);
    frameless_wnd_proc(NULL, WM_DROPFILES, (WPARAM)drop, 0);
    int64_t needed = pp_win_poll_event(meta, 5, buf, 2);
    CHECK(needed < 0 && g_image_drop == drop);
    CHECK(pp_win_poll_event(meta, 5, buf, sizeof(buf)) == -needed);
    CHECK(!g_image_drop && meta[0] == PP_EV_IMAGE_DROP);
    CHECK(!strcmp((char *)buf, "C:\\My Pictures\\\xd0\xa4\xd0\xbe\xd1\x82\xd0\xbe.png"));
    drop = make_drop(multiple, sizeof(multiple));
    CHECK(drop);
    frameless_wnd_proc(NULL, WM_DROPFILES, (WPARAM)drop, 0);
    const char files[] = "C:\\a.png\tC:\\b.jpg";
    CHECK(pp_win_poll_event(meta, 5, buf, sizeof(buf)) == sizeof(files) - 1);
    CHECK(!memcmp(buf, files, sizeof(files) - 1));
    CHECK(!g_image_drop && meta[0] == PP_EV_IMAGE_DROP);
    const wchar_t selection[] = L"C:\\\0a.png\0b.jpg\0";
    CHECK(dialog_paths(selection, buf, 3) == -(int64_t)(sizeof(files) - 1));
    CHECK(dialog_paths(selection, buf, sizeof(buf)) == sizeof(files) - 1);
    CHECK(!memcmp(buf, files, sizeof(files) - 1));

    // Exercise OLE against an invisible window without moving the real cursor.
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, NULL, NULL, NULL, NULL);
    CHECK(window);
    enable_window_drop(window);
    CHECK(drop_registered);
    IDataObject *data = NULL;
    CHECK(SUCCEEDED(SHCreateDataObject(NULL, 0, NULL, NULL, &IID_IDataObject, (void **)&data)));
    FORMATETC format = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM medium = { .tymed = TYMED_HGLOBAL, .hGlobal = make_drop(multiple, sizeof(multiple)) };
    CHECK(medium.hGlobal && SUCCEEDED(data->lpVtbl->SetData(data, &format, &medium, TRUE)));
    IDropTarget *target = &settings_drop_target;
    POINTL pt = {0};
    DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
    CHECK(!pp_win_drag_count(1));
    CHECK(SUCCEEDED(target->lpVtbl->DragEnter(target, data, 0, pt, &effect)));
    CHECK(effect == DROPEFFECT_COPY && pp_win_drag_count(1) == 2 && !g_image_drop);
    CHECK(SUCCEEDED(target->lpVtbl->DragLeave(target)));
    CHECK(!pp_win_drag_count(1) && !g_image_drop);
    CHECK(SUCCEEDED(target->lpVtbl->DragEnter(target, data, 0, pt, &effect)));
    CHECK(SUCCEEDED(target->lpVtbl->Drop(target, data, 0, pt, &effect)));
    data->lpVtbl->Release(data);
    CHECK(effect == DROPEFFECT_COPY && !pp_win_drag_count(1));
    CHECK(pp_win_poll_event(meta, 5, buf, sizeof(buf)) == sizeof(files) - 1);
    CHECK(!memcmp(buf, files, sizeof(files) - 1));
    disable_window_drop(window);
    DestroyWindow(window);
    return 0;
}

static int test_viewer_registration(HKEY root, const wchar_t *exe) {
    ViewerTypes types = {0};
    viewer_types(&types);
    CHECK(types.count >= ARRAYSIZE(menu_inputs));
    CHECK(viewer_has(&types, L".SVG"));
    CHECK(viewer_has(&types, L".jxl"));
    CHECK(viewer_has(&types, L".png"));
    unsigned count = types.count;
    viewer_add(&types, L".PNG");
    viewer_add(&types, L".bad\\path");
    viewer_add(&types, L".");
    CHECK(types.count == count);
    const wchar_t *key = L"Software\\Classes\\.svg\\OpenWithProgids";
    CHECK(menu_string(root, key, L"Other.Viewer", L""));
    CHECK(menu_string(root, L"Software\\Classes\\.svg", NULL, L"Other.Viewer"));
    viewer_add(&types, L".testimage");
    CHECK(viewer_register(root, exe, &types));
    CHECK(viewer_matches(root, VIEW_APPS, L"Picarina", VIEW_CAPS));
    wchar_t wanted[200];
    swprintf(wanted, ARRAYSIZE(wanted), L"\"%ls\" --view \"%%1\"", exe);
    CHECK(viewer_matches(root, VIEW_CLASS L"\\shell\\open\\command", NULL, wanted));
    for (unsigned i = 0; i < types.count; ++i) {
        wchar_t path[100];
        swprintf(path, ARRAYSIZE(path), L"Software\\Classes\\%ls\\OpenWithProgids", types.ext[i]);
        CHECK(viewer_matches(root, VIEW_TYPES, types.ext[i], VIEW_PROGID));
        CHECK(!RegGetValueW(root, path, VIEW_PROGID, RRF_RT_REG_NONE, NULL, NULL, NULL));
    }
    types.count = count;
    CHECK(viewer_register(root, exe, &types));
    CHECK(!viewer_matches(root, VIEW_TYPES, L".testimage", VIEW_PROGID));
    CHECK(RegGetValueW(root, L"Software\\Classes\\.testimage\\OpenWithProgids",
                       VIEW_PROGID, RRF_RT_REG_NONE, NULL, NULL, NULL) == ERROR_FILE_NOT_FOUND);
    CHECK(viewer_unregister(root, L"C:\\Other.exe"));
    CHECK(viewer_matches(root, VIEW_APPS, L"Picarina", VIEW_CAPS));
    CHECK(viewer_matches(root, L"Software\\Classes\\.svg", NULL, L"Other.Viewer"));
    CHECK(viewer_unregister(root, exe));
    CHECK(viewer_unregister(root, exe));
    CHECK(!viewer_matches(root, VIEW_APPS, L"Picarina", VIEW_CAPS));
    CHECK(!viewer_matches(root, VIEW_CLASS L"\\shell\\open\\command", NULL, wanted));
    CHECK(RegGetValueW(root, key, VIEW_PROGID, RRF_RT_REG_NONE, NULL, NULL, NULL) == ERROR_FILE_NOT_FOUND);
    CHECK(viewer_matches(root, key, L"Other.Viewer", L""));
    CHECK(viewer_matches(root, L"Software\\Classes\\.svg", NULL, L"Other.Viewer"));
    return 0;
}

static int test_previews(HKEY root, const wchar_t *exe) {
    const wchar_t *svg = PP_EXT L".svg" PP_THUMB_KEY;
    const wchar_t *jxl = PP_EXT L".jxl" PP_THUMB_KEY;
    CHECK(menu_string(root, svg, NULL, L"Old provider"));
    CHECK(menu_string(root, jxl, L"Other", L"untouched"));
    CHECK(preview_servers(root, exe, L"C:\\picarina_shell.dll"));
    CHECK(preview_needs_refresh(root, 0, 1, 1) && preview_needs_refresh(root, 0, 1, 2));
    CHECK(preview_needs_refresh(root, 1, 1, 1) && !preview_needs_refresh(root, 1, 1, 2));
    CHECK(preview_needs_refresh(root, 2, 1, 2) && !preview_needs_refresh(root, 2, 1, 1));
    for (int format = 1; format <= 2; ++format) {
        CHECK(!preview_needs_refresh(root, 3, 1, format));
        CHECK(!preview_needs_refresh(root, 0, 0, format));
        CHECK(!preview_needs_refresh(root, 0, 2, format));
    }
    CHECK(preview_change(root, 2, true));
    CHECK(preview_needs_refresh(root, 0, 1, 1) && !preview_needs_refresh(root, 0, 1, 2));
    CHECK(preview_change(root, 0, true));
    CHECK(!preview_needs_refresh(root, 0, 1, 1) && !preview_needs_refresh(root, 0, 1, 2));
    CHECK(preview_change(root, 0, true));
    CHECK(preview_enabled(root, 1) && preview_enabled(root, 2) && preview_enabled(root, 3));
    CHECK(preview_change(root, 1, false));
    CHECK(preview_needs_refresh(root, 1, 1, 1));
    CHECK(!preview_enabled(root, 1) && preview_enabled(root, 2) && preview_enabled(root, 3));
    CHECK(viewer_matches(root, svg, NULL, L"Old provider"));
    CHECK(menu_string(root, PP_EXT L".svg" PP_PANE_KEY, NULL, L"New provider"));
    CHECK(preview_change(root, 0, false));
    CHECK(preview_remove_unused(root));
    CHECK(viewer_matches(root, PP_EXT L".svg" PP_PANE_KEY, NULL, L"New provider"));
    CHECK(viewer_matches(root, jxl, L"Other", L"untouched"));
    CHECK(RegGetValueW(root, jxl, NULL, RRF_RT_REG_SZ, NULL, NULL, NULL) == ERROR_FILE_NOT_FOUND);
    CHECK(!viewer_matches(root, PP_PREV, L"Owner", exe));
    CHECK(!refresh_local_path(L"\\\\server\\folder\\image.svg"));
    CHECK(!refresh_local_path(L"relative.jxl"));
    ThumbnailRefresh job = {.directories = {L"C:\\Pictures"}, .count = 1};
    CHECK(refresh_seen(&job, L"C:\\PICTURES\\icon.svg", 11));
    CHECK(!refresh_seen(&job, L"C:\\Pictures2\\icon.svg", 12));
    CHECK(!refresh_seen(&job, L"C:\\Pictures\\sub\\icon.svg", 15));
    return 0;
}

static int test_explorer_menu(void) {
    wchar_t path[128];
    swprintf(path, ARRAYSIZE(path), L"Software\\PicarinaMenuTest-%lu", GetCurrentProcessId());
    HKEY root;
    DWORD created;
    CHECK(RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, NULL, REG_OPTION_NON_VOLATILE,
                          KEY_ALL_ACCESS, NULL, &root, &created) == ERROR_SUCCESS);
    CHECK(created == REG_CREATED_NEW_KEY);
    const wchar_t *exe = L"C:\\My Apps\\\u0424\u043e\u0442\u043e\\picarina.exe";
    CHECK(test_viewer_registration(root, exe) == 0);
    CHECK(test_previews(root, exe) == 0);
    bool changed;
    HKEY view_key;
    const wchar_t *view = L"Software\\Classes\\SystemFileAssociations\\.png\\shell\\Picarina.View";
    const wchar_t *other = L"C:\\Other.exe";
    CHECK(menu_string(root, view, L"PicarinaPath", exe));
    CHECK(explorer_menu(root, exe, 2, &changed) && changed);
    CHECK(RegOpenKeyExW(root, view, 0, KEY_READ, &view_key) == ERROR_FILE_NOT_FOUND);
    CHECK(!explorer_menu(root, exe, -1, &changed));
    CHECK(menu_entries(root, exe, 1, 8));
    CHECK(menu_entries(root, exe, -1, 8));
    CHECK(!explorer_menu(root, exe, -1, &changed));
    CHECK(explorer_menu(root, exe, 2, &changed) && changed);
    CHECK(explorer_menu(root, exe, -1, &changed));
    CHECK(explorer_menu(root, exe, -2, &changed));
    CHECK(RegOpenKeyExW(root, view, 0, KEY_READ, &view_key) == ERROR_FILE_NOT_FOUND);

    // A current Convert submenu must not short-circuit cleanup on upgrade.
    CHECK(menu_string(root, view, L"PicarinaPath", exe));
    CHECK(menu_string(root, L"Software\\Classes\\SystemFileAssociations\\.png\\shell\\Picarina.View\\command", NULL, L"old"));
    CHECK(explorer_menu(root, other, 0, &changed) && !changed);
    CHECK(viewer_matches(root, view, L"PicarinaPath", exe));
    CHECK(explorer_menu(root, exe, 2, &changed) && changed);
    CHECK(RegOpenKeyExW(root, view, 0, KEY_READ, &view_key) == ERROR_FILE_NOT_FOUND);
    CHECK(explorer_menu(root, exe, 2, &changed) && !changed);
    CHECK(menu_string(root, view, L"PicarinaPath", other));
    CHECK(pp_win_set_ui_lang(1));
    CHECK(!explorer_menu(root, exe, -2, &changed));
    CHECK(explorer_menu(root, exe, 3, &changed) && changed);
    CHECK(explorer_menu(root, exe, -2, &changed));
    CHECK(viewer_matches(root, view, L"PicarinaPath", other));
    wchar_t filter[512];
    CHECK(file_dialog_filter(1, filter, ARRAYSIZE(filter)) == filter);
    CHECK(!wcsncmp(filter, L"Файлы JSON", 10));
    const wchar_t *pattern = filter + wcslen(filter) + 1;
    CHECK(!wcscmp(pattern, L"*.json"));
    const wchar_t *all = pattern + wcslen(pattern) + 1;
    CHECK(!wcscmp(all, L"Все файлы"));
    pattern = all + wcslen(all) + 1;
    CHECK(!wcscmp(pattern, L"*.*") && !pattern[4]);
    CHECK(pp_win_set_ui_lang(0));
    CHECK(!explorer_menu(root, exe, -2, &changed));
    CHECK(menu_string(root, view, L"PicarinaPath", exe));
    CHECK(explorer_menu(root, exe, 1, &changed) && changed);
    CHECK(explorer_menu(root, exe, -2, &changed));
    CHECK(RegOpenKeyExW(root, view, 0, KEY_READ, &view_key) == ERROR_FILE_NOT_FOUND);
    const wchar_t *formats[] = {L"png", L"jpg", L"webp", L"bmp", L"gif", L"ico", L"avif", L"tiff", L"jxl"};
    for (unsigned i = 0; i < ARRAYSIZE(formats); ++i) {
        wchar_t key[200], expected[200], actual[200];
        swprintf(key, ARRAYSIZE(key), L"Software\\Classes\\SystemFileAssociations\\.svg\\shell\\Picarina.Convert\\shell\\%02u%ls\\command", i, formats[i]);
        swprintf(expected, ARRAYSIZE(expected), L"\"%ls\" --convert-file %ls \"%%1\"", exe, formats[i]);
        DWORD size = sizeof(actual);
        CHECK(RegGetValueW(root, key, NULL, RRF_RT_REG_SZ, NULL, actual, &size) == ERROR_SUCCESS);
        CHECK(!wcscmp(actual, expected));
    }
    CHECK(menu_string(root, view, L"PicarinaPath", exe));
    CHECK(explorer_menu(root, exe, 0, &changed) && changed);
    CHECK(!explorer_menu(root, exe, -1, &changed));
    CHECK(RegOpenKeyExW(root, view, 0, KEY_READ, &view_key) == ERROR_FILE_NOT_FOUND);
    RegCloseKey(root);
    CHECK(RegDeleteTreeW(HKEY_CURRENT_USER, path) == ERROR_SUCCESS);
    return 0;
}

static int test_record_frame(void) {
    RECT monitor = {-1920, 0, 0, 1080}, selection = {-1800, 100, -200, 900};
    RECT outer = record_frame_bounds(selection, monitor, 3, true);
    InflateRect(&outer, -3, -3);
    CHECK(EqualRect(&selection, &outer));
    outer = record_frame_bounds(monitor, monitor, 4, true);
    CHECK(EqualRect(&monitor, &outer));
    outer = record_frame_bounds(monitor, monitor, 4, false);
    InflateRect(&outer, -4, -4);
    CHECK(EqualRect(&monitor, &outer));

    // Exercise the real window region and lifetime without showing either HWND.
    HWND owner = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                 NULL, NULL, GetModuleHandleW(NULL), NULL);
    CHECK(owner);
    HWND frame = create_record_frame(owner);
    CHECK(frame && GetWindow(frame, GW_OWNER) == owner);
    CHECK(SendMessageW(frame, WM_NCHITTEST, 0, 0) == HTTRANSPARENT);
    CHECK(GetWindowLongPtrW(frame, GWL_EXSTYLE) & WS_EX_NOACTIVATE);
    CHECK(record_frame_region(frame, 640, 360, 3));
    HRGN ring = CreateRectRgn(0, 0, 0, 0);
    CHECK(ring && GetWindowRgn(frame, ring) == COMPLEXREGION);
    CHECK(PtInRegion(ring, 2, 200) && PtInRegion(ring, 637, 200));
    CHECK(PtInRegion(ring, 320, 2) && PtInRegion(ring, 320, 357));
    RECT hole = {3, 3, 637, 357};
    CHECK(!RectInRegion(ring, &hole));
    DeleteObject(ring);
    pp_win_record_frame((uintptr_t)owner, 0, 0, 0, 0, 0, 0);
    CHECK(!IsWindow(frame) && !GetPropW(owner, frame_class));
    frame = create_record_frame(owner);
    CHECK(frame && DestroyWindow(owner) && !IsWindow(frame));
    return 0;
}

// A launcher can override the first SW_SHOW with SW_HIDE. Exercise the
// existing-window path used by the tray, entirely on an inactive desktop.
static int test_hidden_settings(void) {
    HDESK original = GetThreadDesktop(GetCurrentThreadId());
    wchar_t name[64];
    swprintf(name, ARRAYSIZE(name), L"PicarinaOpenTest-%lu", GetCurrentProcessId());
    HDESK isolated = CreateDesktopW(name, NULL, NULL, 0, GENERIC_ALL, NULL);
    CHECK(original && isolated && SetThreadDesktop(isolated));
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"Settings test", WS_POPUP,
                                0, 0, 64, 64, NULL, NULL, GetModuleHandleW(NULL), NULL);
    CHECK(hwnd);
    g_settings_hwnd = hwnd;
    static const uint8_t title[] = "Picarina Settings";
    ShowWindow(hwnd, SW_SHOW);
    ShowWindow(hwnd, SW_HIDE);
    CHECK(!IsWindowVisible(hwnd));
    CHECK(pp_win_focus_window_by_title(title, sizeof(title) - 1) && IsWindowVisible(hwnd));
    ShowWindow(hwnd, SW_MINIMIZE);
    CHECK(IsIconic(hwnd));
    CHECK(pp_win_focus_window_by_title(title, sizeof(title) - 1) && !IsIconic(hwnd));
    ShowWindow(hwnd, SW_HIDE);
    // Restoring geometry can show the HWND before the first frame.
    CHECK(session_init());
    session->placement = (WINDOWPLACEMENT){.length = sizeof(WINDOWPLACEMENT),
        .showCmd = SW_SHOWNORMAL, .rcNormalPosition = {42, 38, 562, 398}};
    prepare_settings_placement(hwnd);
    RECT before, after;
    CHECK(GetWindowRect(hwnd, &before) && EqualRect(&before, &session->placement.rcNormalPosition));
    DWORD cloak = 0;
    CHECK(SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloak, sizeof(cloak))));
    CHECK(cloak & DWM_CLOAKED_APP);
    CHECK(pp_win_focus_window_by_title(title, sizeof(title) - 1));
    CHECK(GetWindowRect(hwnd, &after) && EqualRect(&before, &after));
    CHECK(SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloak, sizeof(cloak))));
    CHECK(!(cloak & DWM_CLOAKED_APP));
    session_close();
    g_settings_hwnd = NULL;
    CHECK(DestroyWindow(hwnd));
    CHECK(SetThreadDesktop(original));
    CHECK(CloseDesktop(isolated));
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--ui-session")) return child(argv[2]);
    CHECK(test_hidden_settings() == 0);
    const wchar_t *reserved[] = {L"background",L"quit",L"exit",L"paste-png",L"view",L"convert-file",
                                 L"update-failed",L"ui-session",L"grab",L"settings"};
    CHECK(!studio_tasks[22].key && !studio_tasks[23].key);
    CHECK(!studio_run(22, NULL) && !studio_run(23, NULL));
    for (size_t i=1;i<ARRAYSIZE(studio_tasks);++i) {
        if (!studio_tasks[i].key) continue;
        for (size_t k=0;k<ARRAYSIZE(reserved);++k) CHECK(wcscmp(studio_tasks[i].key,reserved[k]));
        for (size_t j=1;j<i;++j) CHECK(!studio_tasks[j].key || wcscmp(studio_tasks[i].key,studio_tasks[j].key));
    }
    CHECK(test_record_frame() == 0);
    CHECK(test_profile_menu() == 0);
    CHECK(test_capture_menu() == 0);
    CHECK(test_explorer_menu() == 0);
    CHECK(test_drop() == 0);
    CHECK(test_picker_commands() == 0);
    CHECK(argc == 1 && session_init());
    CHECK(!pp_win_session_pending());
    CHECK(test_worker_wake() == 0);
    CHECK(SetEnvironmentVariableW(L"PICARINA_UI_LANGUAGE", NULL));
    CHECK(pp_win_inherited_lang() == -1);
    CHECK(SetEnvironmentVariableW(L"PICARINA_UI_LANGUAGE", L"ru-RU"));
    CHECK(pp_win_inherited_lang() == -1);
    CHECK(pp_win_set_ui_lang(0) && pp_win_inherited_lang() == 0);
    HANDLE request = session->request;
    session->request = NULL;
    in_session = true;
    CHECK(!pp_win_set_ui_lang(1));
    CHECK(pp_ui_lang() == PP_LANG_RU && pp_win_inherited_lang() == 1);
    in_session = false;
    session->request = request;
    CHECK(pp_win_set_ui_lang(0));
    InitializeCriticalSection(&g_lock);
    g_lock_ready = true;
    CHECK(test_mouse_hook_lifetime() == 0);
    CHECK(test_hotkey_recording() == 0);
    CHECK(test_tray_clicks() == 0);
    CHECK(test_local_queue() == 0);
    CHECK(test_local_images() == 0);
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(*sizes); ++i) {
        uint8_t mode[2] = {(uint8_t)i, 'w'}, message[7000] = {0};
        message[22] = (uint8_t)i;
        push_event(PP_EV_IPC_COMMAND, 0, 0, 0, 0, message, sizeof(message));
        CHECK(pp_win_wait_event(0) == 1);
        CHECK(pp_win_save_session(mode, 2) && pp_win_run_session() == 0);
        CHECK(pp_ui_lang() == PP_LANG_RU);
        CHECK(tray_clicks == TRAY_MIDDLE);
        wchar_t tag[4];
        CHECK(GetEnvironmentVariableW(L"PICARINA_UI_LANGUAGE", tag, ARRAYSIZE(tag)) == 2 && !wcscmp(tag, L"ru"));
        CHECK(pp_win_wait_event(0) == 0);
        mode[1] = 'r';
        CHECK(pp_win_save_session(mode, 2) && pp_win_run_session() == 0);
        CHECK(pp_ui_lang() == PP_LANG_EN);
        CHECK(tray_clicks == (TRAY_DOUBLE | TRAY_RIGHT));
        CHECK(GetEnvironmentVariableW(L"PICARINA_UI_LANGUAGE", tag, ARRAYSIZE(tag)) == 2 && !wcscmp(tag, L"en"));
        if (sizes[i] > PP_SESSION_CAP) {
            size_t n = sizes[i];
            uint8_t *expected = malloc(n), *actual = malloc(n);
            CHECK(expected && actual);
            fill_image(expected, n, i);
            CHECK(pp_win_load_image(i % 2, actual, n) && !memcmp(expected, actual, n));
            // Change the pattern so a stale child write cannot pass the reverse trip.
            fill_image(expected, n, i + 17);
            CHECK(pp_win_save_image(i % 2, expected, n));
            free(actual);
            free(expected);
            mode[1] = 'm';
            CHECK(pp_win_save_session(mode, 2) && pp_win_run_session() == 0);
        }
    }
    push_event(PP_EV_IPC_COMMAND, 0, 0, 0, 0, (const uint8_t *)"quit", 4);
    CHECK(pp_win_wait_event(0) == -1);
    clear_queue();
    DeleteCriticalSection(&g_lock);
    session_close();
    puts("Session and image transfer tests passed");
    return 0;
}
