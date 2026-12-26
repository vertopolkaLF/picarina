// Exercise the real inherited-handle bridge with no system hooks or clipboard.
#define PP_SESSION_TEST
#include "../native/pp_win.c"
#include <stdio.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "Session test failed at %d: %s\n", __LINE__, #x); \
    return __LINE__; \
} } while (0)

static const size_t sizes[] = {1, 16, PP_SESSION_CAP - 1, PP_SESSION_CAP,
                               PP_SESSION_CAP + 1, 32 * 1024 * 1024 + 3};

static int child(const char *handle) {
    CHECK(pp_win_attach_session(strtoull(handle, NULL, 10)));
    uint8_t mode[2] = {0};
    CHECK(pp_win_load_session(mode, sizeof(mode)) == 2);
    unsigned index = mode[0], slot = index % 2;
    CHECK(index < sizeof(sizes) / sizeof(*sizes));
    size_t n = sizes[index];
    uint8_t *expected = malloc(n), *actual = malloc(n);
    CHECK(expected && actual);
    for (size_t i = 0; i < n; ++i) expected[i] = (uint8_t)(i*7 + (i >> 18) + index);
    if (mode[1] == 'w') {
        CHECK(pp_win_save_image(slot, expected, n));
        uint64_t meta[5] = {0};
        uint8_t message[7000];
        CHECK(pp_win_poll_event(meta, 5, message, 1024) == -7000);
        CHECK(pp_win_poll_event(meta, 5, message, sizeof(message)) == 7000);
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

static unsigned count_menu_task(HMENU menu, unsigned task) {
    unsigned result = 0;
    for (int i = 0; i < GetMenuItemCount(menu); ++i) {
        HMENU child = GetSubMenu(menu, i);
        if (child) result += count_menu_task(child, task);
        else if (GetMenuItemID(menu, i) == STUDIO_MENU_BASE + task) ++result;
    }
    return result;
}

static int test_capture_menu(void) {
    CHECK(!wcscmp(studio_extras_title(0x419), L"Дополнительно"));
    CHECK(!wcscmp(studio_extras_title(0x409), L"Extras"));
    for (unsigned tray = 0; tray <= 1; ++tray) {
        HMENU root = CreatePopupMenu();
        CHECK(root);
        studio_menu(root, tray);
        CHECK(GetMenuItemCount(root) == 4);
        HMENU extras = GetSubMenu(root, 3);
        CHECK(extras && GetMenuItemCount(extras) == 4);
        CHECK(count_menu_task(extras, 41) == 1 && count_menu_task(extras, 52) == 1);
        CHECK(count_menu_task(extras, 45) == 1 && count_menu_task(extras, 69) == 1);
        CHECK(!count_menu_task(extras, 10) && !count_menu_task(extras, 16) && !count_menu_task(extras, 20));
        CHECK(count_menu_task(GetSubMenu(root, 0), 10) == 1 && count_menu_task(GetSubMenu(root, 1), 24) == 1);
        for (unsigned task = 1; task < ARRAYSIZE(studio_tasks); ++task) {
            bool native = task == 60 || task == 61;
            bool on_root = task == 1 || task == 16 || task == 20 || task == 22 || task == 54;
            CHECK(count_menu_task(root, task) == (unsigned)(!native && !(tray && on_root)));
        }
        DestroyMenu(root);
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
    HMENU menu = CreatePopupMenu();
    CHECK(menu && studio_profile_menu(menu, file));
    CHECK(DeleteFileW(file));
    CHECK(GetMenuItemCount(menu) == 2 && GetMenuItemID(menu, 0) == STUDIO_MENU_BASE + 55);
    CHECK(GetMenuItemID(menu, 1) == STUDIO_MENU_BASE + 1045);
    wchar_t label[80];
    CHECK(GetMenuStringW(menu, 1, label, ARRAYSIZE(label), MF_BYPOSITION));
    CHECK(!wcscmp(label, L"45. \u0424\u043e\u0442\u043e && Art"));
    DestroyMenu(menu);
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
    CHECK(!explorer_menu(root, exe, -1));
    CHECK(verb_entries(root, exe, 1, 8, false));
    CHECK(menu_entries(root, exe, -1, 8));
    CHECK(!explorer_menu(root, exe, -1));
    CHECK(verb_entries(root, exe, 1, ARRAYSIZE(menu_inputs), false));
    CHECK(explorer_menu(root, exe, -1));
    CHECK(!explorer_menu(root, exe, -2));
    CHECK(explorer_menu(root, exe, 1));
    CHECK(explorer_menu(root, L"C:\\Other.exe", 0));
    CHECK(explorer_menu(root, exe, -1));
    CHECK(explorer_menu(root, exe, -2));
    const wchar_t *view = L"Software\\Classes\\SystemFileAssociations\\.png\\shell\\Picarina.View\\command";
    wchar_t command[200], wanted[200];
    DWORD bytes = sizeof(command);
    swprintf(wanted, ARRAYSIZE(wanted), L"\"%ls\" --view \"%%1\"", exe);
    CHECK(!RegGetValueW(root, view, NULL, RRF_RT_REG_SZ, NULL, command, &bytes));
    CHECK(!wcscmp(command, wanted));
    const wchar_t *formats[] = {L"png", L"jpg", L"webp", L"bmp", L"gif", L"ico", L"avif", L"tiff", L"jxl"};
    for (unsigned i = 0; i < ARRAYSIZE(formats); ++i) {
        wchar_t key[200], expected[200], actual[200];
        swprintf(key, ARRAYSIZE(key), L"Software\\Classes\\SystemFileAssociations\\.svg\\shell\\Picarina.Convert\\shell\\%02u%ls\\command", i, formats[i]);
        swprintf(expected, ARRAYSIZE(expected), L"\"%ls\" --convert-file %ls \"%%1\"", exe, formats[i]);
        DWORD size = sizeof(actual);
        CHECK(RegGetValueW(root, key, NULL, RRF_RT_REG_SZ, NULL, actual, &size) == ERROR_SUCCESS);
        CHECK(!wcscmp(actual, expected));
    }
    CHECK(explorer_menu(root, exe, 0));
    CHECK(!explorer_menu(root, exe, -1));
    CHECK(RegGetValueW(root, view, NULL, RRF_RT_REG_SZ, NULL, command, &bytes) == ERROR_FILE_NOT_FOUND);
    RegCloseKey(root);
    CHECK(RegDeleteTreeW(HKEY_CURRENT_USER, path) == ERROR_SUCCESS);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--ui-session")) return child(argv[2]);
    const wchar_t *reserved[] = {L"background",L"quit",L"exit",L"paste-png",L"view",L"convert-file",
                                 L"update-failed",L"ui-session",L"grab",L"settings"};
    for (size_t i=1;i<ARRAYSIZE(studio_tasks);++i) {
        for (size_t k=0;k<ARRAYSIZE(reserved);++k) CHECK(wcscmp(studio_tasks[i].key,reserved[k]));
        for (size_t j=1;j<i;++j) CHECK(wcscmp(studio_tasks[i].key,studio_tasks[j].key));
    }
    CHECK(test_profile_menu() == 0);
    CHECK(test_capture_menu() == 0);
    CHECK(test_explorer_menu() == 0);
    CHECK(test_drop() == 0);
    CHECK(test_picker_commands() == 0);
    CHECK(argc == 1 && session_init());
    InitializeCriticalSection(&g_lock);
    g_lock_ready = true;
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(*sizes); ++i) {
        uint8_t mode[2] = {(uint8_t)i, 'w'}, message[7000] = {0};
        message[22] = (uint8_t)i;
        push_event(PP_EV_IPC_COMMAND, 0, 0, 0, 0, message, sizeof(message));
        CHECK(pp_win_wait_event(0) == 1);
        CHECK(pp_win_save_session(mode, 2) && pp_win_run_session() == 0);
        CHECK(pp_win_wait_event(0) == 0);
        mode[1] = 'r';
        CHECK(pp_win_save_session(mode, 2) && pp_win_run_session() == 0);
    }
    push_event(PP_EV_IPC_COMMAND, 0, 0, 0, 0, (const uint8_t *)"quit", 4);
    CHECK(pp_win_wait_event(0) == -1);
    clear_queue();
    DeleteCriticalSection(&g_lock);
    session_close();
    puts("Session and image transfer tests passed");
    return 0;
}
