// Per-user static cascading verbs. Keep other applications' file associations intact.
static const wchar_t *const menu_inputs[] = {
    L"png", L"jpg", L"jpeg", L"webp", L"bmp", L"gif", L"ico", L"svg", L"avif", L"tif", L"tiff", L"jxl"
};

static bool menu_string(HKEY key, const wchar_t *subkey, const wchar_t *name,
                        const wchar_t *value) {
    return RegSetKeyValueW(key, subkey, name, REG_SZ, value,
                           (DWORD)((wcslen(value) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

static bool write_menu(HKEY key, const wchar_t *exe) {
    // Match all_output_formats() and OutputFormat.ext().
    static const struct { const wchar_t *label, *ext; } formats[] = {
        {L"PNG", L"png"}, {L"JPEG", L"jpg"}, {L"WebP", L"webp"},
        {L"BMP", L"bmp"}, {L"GIF", L"gif"}, {L"ICO", L"ico"},
        {L"AVIF", L"avif"}, {L"TIFF", L"tiff"}, {L"JXL", L"jxl"}
    };
    wchar_t value[MAX_PATH * 2 + 64];
    swprintf(value, ARRAYSIZE(value), L"\"%ls\",0", exe);
    if (!menu_string(key, NULL, L"MUIVerb", L"Convert with PicPaster") ||
        !menu_string(key, NULL, L"Icon", value) ||
        !menu_string(key, NULL, L"MultiSelectModel", L"Document") ||
        !menu_string(key, NULL, L"SubCommands", L"")) return false;
    for (unsigned i = 0; i < ARRAYSIZE(formats); ++i) {
        wchar_t verb[64];
        swprintf(verb, ARRAYSIZE(verb), L"shell\\%02u%ls", i, formats[i].ext);
        if (!menu_string(key, verb, L"MUIVerb", formats[i].label) ||
            !menu_string(key, verb, L"MultiSelectModel", L"Document")) return false;
        wcscat_s(verb, ARRAYSIZE(verb), L"\\command");
        swprintf(value, ARRAYSIZE(value), L"\"%ls\" --convert-file %ls \"%%1\"", exe, formats[i].ext);
        if (!menu_string(key, verb, NULL, value)) return false;
    }
    return menu_string(key, NULL, L"PicPasterPath", exe);
}

// Check ownership before removal so uninstalling a second copy leaves the active one alone.
static bool menu_entries(HKEY root, const wchar_t *exe, int mode, unsigned count) {
    bool ok = true;
    for (unsigned i = 0; i < count; ++i) {
        wchar_t path[128], owner[MAX_PATH * 2];
        swprintf(path, ARRAYSIZE(path), L"Software\\Classes\\SystemFileAssociations\\.%ls\\shell\\PicPaster.Convert", menu_inputs[i]);
        if (mode == 1) {
            HKEY key;
            if (RegCreateKeyExW(root, path, 0, NULL, 0, KEY_WRITE, NULL, &key, NULL) != ERROR_SUCCESS)
                return false;
            bool written = write_menu(key, exe);
            RegCloseKey(key);
            if (!written) return false;
        } else {
            DWORD size = sizeof(owner);
            LONG result = RegGetValueW(root, path, L"PicPasterPath", RRF_RT_REG_SZ, NULL, owner, &size);
            if (result != ERROR_SUCCESS || _wcsicmp(owner, exe)) {
                if (mode == -1) return false;
                if (result != ERROR_SUCCESS && result != ERROR_FILE_NOT_FOUND && result != ERROR_PATH_NOT_FOUND)
                    ok = false;
                continue;
            }
            if (mode == 0 && RegDeleteTreeW(root, path) != ERROR_SUCCESS) ok = false;
        }
    }
    return ok;
}

static bool explorer_menu(HKEY root, const wchar_t *exe, int mode) {
    return menu_entries(root, exe, mode, ARRAYSIZE(menu_inputs));
}

int32_t pp_win_explorer_menu(int32_t mode) {
    wchar_t exe[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
    if (!n || n >= ARRAYSIZE(exe)) return 0;
    if (mode == 2) {
        // Upgrade single-file verbs only if this copy owns the original associations.
        if (!menu_entries(HKEY_CURRENT_USER, exe, -1, 8)) return 1;
        wchar_t model[32];
        DWORD size = sizeof(model);
        if (explorer_menu(HKEY_CURRENT_USER, exe, -1) &&
            RegGetValueW(HKEY_CURRENT_USER, L"Software\\Classes\\SystemFileAssociations\\.png\\shell\\PicPaster.Convert",
                         L"MultiSelectModel", RRF_RT_REG_SZ, NULL, model, &size) == ERROR_SUCCESS &&
            !wcscmp(model, L"Document")) return 1;
        mode = 1;
    }
    bool ok = explorer_menu(HKEY_CURRENT_USER, exe, mode);
    if (mode != -1) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return ok;
}
