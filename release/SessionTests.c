// Exercise the real inherited-handle bridge with no system hooks or clipboard.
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

static int test_explorer_menu(void) {
    wchar_t path[128];
    swprintf(path, ARRAYSIZE(path), L"Software\\PicPasterMenuTest-%lu", GetCurrentProcessId());
    HKEY root;
    DWORD created;
    CHECK(RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, NULL, REG_OPTION_NON_VOLATILE,
                          KEY_ALL_ACCESS, NULL, &root, &created) == ERROR_SUCCESS);
    CHECK(created == REG_CREATED_NEW_KEY);
    const wchar_t *exe = L"C:\\My Apps\\\u0424\u043e\u0442\u043e\\picpaster.exe";
    CHECK(!explorer_menu(root, exe, -1));
    CHECK(menu_entries(root, exe, 1, 8));
    CHECK(menu_entries(root, exe, -1, 8));
    CHECK(!explorer_menu(root, exe, -1));
    CHECK(explorer_menu(root, exe, 1));
    CHECK(explorer_menu(root, exe, 1));
    CHECK(explorer_menu(root, L"C:\\Other.exe", 0));
    CHECK(explorer_menu(root, exe, -1));
    const wchar_t *formats[] = {L"png", L"jpg", L"webp", L"bmp", L"gif", L"ico", L"avif", L"tiff", L"jxl"};
    for (unsigned i = 0; i < ARRAYSIZE(formats); ++i) {
        wchar_t key[200], expected[200], actual[200];
        swprintf(key, ARRAYSIZE(key), L"Software\\Classes\\SystemFileAssociations\\.svg\\shell\\PicPaster.Convert\\shell\\%02u%ls\\command", i, formats[i]);
        swprintf(expected, ARRAYSIZE(expected), L"\"%ls\" --convert-file %ls \"%%1\"", exe, formats[i]);
        DWORD size = sizeof(actual);
        CHECK(RegGetValueW(root, key, NULL, RRF_RT_REG_SZ, NULL, actual, &size) == ERROR_SUCCESS);
        CHECK(!wcscmp(actual, expected));
    }
    CHECK(explorer_menu(root, exe, 0));
    CHECK(!explorer_menu(root, exe, -1));
    RegCloseKey(root);
    CHECK(RegDeleteTreeW(HKEY_CURRENT_USER, path) == ERROR_SUCCESS);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--ui-session")) return child(argv[2]);
    CHECK(test_explorer_menu() == 0);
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
