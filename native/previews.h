// HKCU shadows machine-wide providers. Back up only values we actually replace
// and leave any subsequent user/third-party change untouched on removal.
#define PP_PREV L"Software\\Picarina\\ExplorerPreviews"
#define PP_THUMB_ID L"{09776CE1-211F-4389-81D1-FD600806A712}"
#define PP_PANE_ID L"{997685A6-971C-4516-9EB9-464800570873}"
#define PP_THUMB_KEY L"\\shellex\\{E357FCCD-A995-4576-B01F-234630154E96}"
#define PP_PANE_KEY L"\\shellex\\{8895B1C6-B41F-4C1C-A562-0D564250836F}"
#define PP_HANDLERS L"Software\\Microsoft\\Windows\\CurrentVersion\\PreviewHandlers"
#define PP_CLS L"Software\\Classes\\CLSID\\"
#define PP_EXT L"Software\\Classes\\"

typedef struct {
    int group;
    const wchar_t *path, *backup, *provider;
} PreviewSlot;

static const PreviewSlot preview_slots[] = {
    {1, PP_EXT L".svg" PP_THUMB_KEY, L"Svg", PP_THUMB_ID},
    {2, PP_EXT L".jxl" PP_THUMB_KEY, L"Jxl", PP_THUMB_ID},
    {3, PP_EXT L".svg" PP_PANE_KEY, L"SvgPane", PP_PANE_ID},
    {3, PP_EXT L".jxl" PP_PANE_KEY, L"JxlPane", PP_PANE_ID},
};

static bool preview_slot(HKEY root, const PreviewSlot *slot, bool enable) {
    wchar_t previous[256];
    DWORD bytes = sizeof(previous);
    bool ours = viewer_matches(root, slot->path, NULL, slot->provider);
    if (enable) {
        if (ours) return true;
        LONG rc = RegGetValueW(root, slot->path, NULL, RRF_RT_REG_SZ, NULL, previous, &bytes);
        if (!viewer_missing_or_ok(rc)) return false;
        // A missing value is different from an explicitly empty one.
        if (rc == ERROR_SUCCESS) {
            if (!menu_string(root, PP_PREV, slot->backup, previous)) return false;
        } else if (!viewer_missing_or_ok(RegDeleteKeyValueW(root, PP_PREV, slot->backup))) return false;
        return menu_string(root, slot->path, NULL, slot->provider);
    }
    if (ours) {
        LONG rc = RegGetValueW(root, PP_PREV, slot->backup, RRF_RT_REG_SZ, NULL, previous, &bytes);
        if (!viewer_missing_or_ok(rc)) return false;
        if (rc == ERROR_SUCCESS) {
            if (!menu_string(root, slot->path, NULL, previous)) return false;
        } else {
            if (!viewer_missing_or_ok(RegDeleteKeyValueW(root, slot->path, NULL))) return false;
            // Removing the empty leaf lets the machine registration show through.
            HKEY key;
            if (!RegOpenKeyExW(root, slot->path, 0, KEY_READ, &key)) {
                DWORD keys = 0, values = 0;
                LONG info = RegQueryInfoKeyW(key, NULL,NULL,NULL,&keys,NULL,NULL,&values,NULL,NULL,NULL,NULL);
                RegCloseKey(key);
                if (!info && !keys && !values) RegDeleteKeyW(root, slot->path);
            }
        }
    }
    return viewer_missing_or_ok(RegDeleteKeyValueW(root, PP_PREV, slot->backup));
}

static bool preview_enabled(HKEY root, int group) {
    for (size_t i = 0; i < ARRAYSIZE(preview_slots); i++) {
        const PreviewSlot *s = &preview_slots[i];
        if ((!group || s->group == group) && !viewer_matches(root, s->path, NULL, s->provider)) return false;
    }
    return true;
}

static bool preview_directory(wchar_t *dir) {
    return SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, SHGFP_TYPE_CURRENT, dir)) &&
           !wcscat_s(dir, MAX_PATH, L"\\Picarina\\Shell");
}

// Explorer may still be using a previous version. Leave locked copies alone
// and retry on the next refresh. Never delete a path supplied by the registry.
static void preview_cleanup(void) {
    wchar_t dir[MAX_PATH], path[2*MAX_PATH];
    if (!preview_directory(dir)) return;
    swprintf(path, ARRAYSIZE(path), L"%ls\\picarina_shell_????????????????.dll", dir);
    WIN32_FIND_DATAW item;
    HANDLE scan = FindFirstFileW(path, &item);
    if (scan == INVALID_HANDLE_VALUE) return;
    do {
        if (item.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (wcslen(item.cFileName) != 35 || wcsncmp(item.cFileName, L"picarina_shell_", 15) ||
            wcsspn(item.cFileName+15, L"0123456789abcdef") != 16 || wcscmp(item.cFileName+31, L".dll")) continue;
        swprintf(path, ARRAYSIZE(path), L"%ls\\%ls", dir, item.cFileName);
        if (!viewer_matches(HKEY_CURRENT_USER, PP_CLS PP_THUMB_ID L"\\InprocServer32", NULL, path) &&
            !viewer_matches(HKEY_CURRENT_USER, PP_CLS PP_PANE_ID L"\\InprocServer32", NULL, path))
            DeleteFileW(path);
    } while (FindNextFileW(scan, &item));
    FindClose(scan);
}

// Run a private, versioned copy so Explorer never locks an update payload.
static bool preview_copy(const wchar_t *exe, wchar_t *dll, size_t cap) {
    wchar_t src[2*MAX_PATH], dir[MAX_PATH];
    if (wcscpy_s(src, ARRAYSIZE(src), exe)) return false;
    wchar_t *leaf = wcsrchr(src, L'\\');
    if (!leaf || wcscpy_s(leaf+1, ARRAYSIZE(src)-(leaf+1-src), L"picarina_codecs.dll")) return false;
    WIN32_FILE_ATTRIBUTE_DATA attr;
    if (!GetFileAttributesExW(src, GetFileExInfoStandard, &attr) || !preview_directory(dir)) return false;
    int rc = SHCreateDirectoryExW(NULL, dir, NULL);
    if (rc && rc != ERROR_ALREADY_EXISTS) return false;
    if (swprintf(dll, cap, L"%ls\\picarina_shell_%08lx%08lx.dll", dir,
                 attr.ftLastWriteTime.dwHighDateTime, attr.ftLastWriteTime.dwLowDateTime) < 0) return false;
    WIN32_FILE_ATTRIBUTE_DATA existing;
    if (GetFileAttributesExW(dll, GetFileExInfoStandard, &existing) &&
        existing.nFileSizeLow == attr.nFileSizeLow && existing.nFileSizeHigh == attr.nFileSizeHigh &&
        !CompareFileTime(&attr.ftLastWriteTime, &existing.ftLastWriteTime)) return true;
    HMODULE module = LoadLibraryExW(src, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) return false;
    bool ok = GetProcAddress(module, "DllGetClassObject") != NULL;
    FreeLibrary(module);
    return ok && CopyFileW(src, dll, TRUE);
}

static bool preview_servers(HKEY root, const wchar_t *exe, const wchar_t *dll) {
    const wchar_t *thumb = PP_CLS PP_THUMB_ID L"\\InprocServer32";
    const wchar_t *pane = PP_CLS PP_PANE_ID L"\\InprocServer32";
    return menu_string(root, PP_PREV, L"Owner", exe) &&
        menu_string(root, thumb, NULL, dll) &&
        menu_string(root, thumb, L"ThreadingModel", L"Apartment") &&
        menu_string(root, pane, NULL, dll) &&
        menu_string(root, pane, L"ThreadingModel", L"Apartment") &&
        menu_string(root, PP_CLS PP_PANE_ID, L"AppID", L"{6D2B5079-2F0B-48DD-AB7F-97CEC514D30B}") &&
        menu_string(root, PP_HANDLERS, PP_PANE_ID, L"Picarina SVG and JPEG XL");
}

static bool preview_remove_unused(HKEY root) {
    for (size_t i = 0; i < ARRAYSIZE(preview_slots); i++) {
        const PreviewSlot *s = &preview_slots[i];
        if (viewer_matches(root, s->path, NULL, s->provider)) return true;
    }
    return viewer_missing_or_ok(RegDeleteKeyValueW(root, PP_HANDLERS, PP_PANE_ID)) &&
        viewer_missing_or_ok(RegDeleteTreeW(root, PP_CLS PP_PANE_ID)) &&
        viewer_missing_or_ok(RegDeleteTreeW(root, PP_CLS PP_THUMB_ID)) &&
        viewer_missing_or_ok(RegDeleteTreeW(root, PP_PREV));
}

static bool preview_change(HKEY root, int group, bool enable) {
    bool added[ARRAYSIZE(preview_slots)] = {false};
    for (size_t i = 0; i < ARRAYSIZE(preview_slots); i++) {
        const PreviewSlot *s = &preview_slots[i];
        if (group && group != s->group) continue;
        added[i] = enable && !viewer_matches(root, s->path, NULL, s->provider);
        if (!preview_slot(root, s, enable)) {
            for (size_t j = 0; j < i; j++)
                if (added[j]) preview_slot(root, &preview_slots[j], false);
            return false;
        }
    }
    return true;
}

// The settings session can exit at any time. Run each format in its own
// low-priority process, independent of the tray, the UI and the installer.
static void preview_start_refresh(const wchar_t *exe, int group) {
    wchar_t command[2*MAX_PATH + 64];
    swprintf(command, ARRAYSIZE(command), L"\"%ls\" --refresh-%ls-thumbnails",
             exe, group == 1 ? L"svg" : L"jxl");
    STARTUPINFOW startup = {0};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process;
    if (CreateProcessW(exe, command, NULL, NULL, FALSE, CREATE_NO_WINDOW | IDLE_PRIORITY_CLASS,
                       NULL, NULL, &startup, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
}

static bool preview_needs_refresh(HKEY root, int group, int mode, int format) {
    return mode == 1 && (group == 0 || group == format) && !preview_enabled(root, format);
}

// group 0 = all, 1 = SVG, 2 = JXL, 3 = pane. Mode 2 refreshes an opted-in copy.
int32_t pp_win_previews(int32_t group, int32_t mode) {
    HKEY root = HKEY_CURRENT_USER;
    wchar_t exe[2*MAX_PATH], dll[2*MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
    if (!n || n >= ARRAYSIZE(exe) || group < 0 || group > 3) return 0;
    bool owner = viewer_matches(root, PP_PREV, L"Owner", exe);
    if (mode == -1) return owner && preview_enabled(root, group);
    if (!owner && mode != 1) return mode == 2 || !group;
    if (mode != 0) {
        if (!preview_copy(exe, dll, ARRAYSIZE(dll))) return 0;
        if (mode == 2 && viewer_matches(root, PP_CLS PP_THUMB_ID L"\\InprocServer32", NULL, dll) &&
            viewer_matches(root, PP_CLS PP_PANE_ID L"\\InprocServer32", NULL, dll)) {
            preview_cleanup();
            return 1;
        }
        if (!preview_servers(root, exe, dll)) return 0;
    }
    bool svg = preview_needs_refresh(root, group, mode, 1);
    bool jxl = preview_needs_refresh(root, group, mode, 2);
    bool ok = mode == 2 || preview_change(root, group, mode == 1);
    if (!preview_remove_unused(root)) ok = false;
    preview_cleanup();
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    if (ok && svg) preview_start_refresh(exe, 1);
    if (ok && jxl) preview_start_refresh(exe, 2);
    return ok;
}
