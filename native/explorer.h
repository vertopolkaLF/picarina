// Per-user static cascading verbs. Keep other applications' file associations intact.
#include "viewer_types.h"

static bool menu_string(HKEY key, const wchar_t *subkey, const wchar_t *name,
                        const wchar_t *value) {
    return RegSetKeyValueW(key, subkey, name, REG_SZ, value,
                           (DWORD)((wcslen(value) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

// Only the UI thread writes verbs. The UTF-16 labels live through this synchronous call.
static uint32_t menu_mask = 511;
static wchar_t *menu_presets;
static bool menu_current(HKEY key) {
    DWORD mask = 0, size = sizeof(mask);
    if (RegGetValueW(key, NULL, L"FormatMask", RRF_RT_REG_DWORD, NULL, &mask, &size) || mask != menu_mask)
        return false;
    const wchar_t *expected = menu_presets ? menu_presets : L"";
    size = (DWORD)((wcslen(expected) + 1) * sizeof(wchar_t));
    wchar_t *actual = malloc(size);
    if (!actual) return false;
    bool same = !RegGetValueW(key, NULL, L"PresetList", RRF_RT_REG_SZ, NULL, actual, &size) &&
                !wcscmp(actual, expected);
    free(actual);
    return same;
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
    if (!menu_string(key, NULL, L"MUIVerb", tr_shell_convert(pp_ui_lang())) ||
        !menu_string(key, NULL, L"Icon", value) ||
        !menu_string(key, NULL, L"MultiSelectModel", L"Document") ||
        !menu_string(key, NULL, L"SubCommands", L"")) return false;
    RegDeleteValueW(key, L"FormatMask");
    LONG removed = RegDeleteTreeW(key, L"shell");
    if (removed != ERROR_SUCCESS && removed != ERROR_FILE_NOT_FOUND && removed != ERROR_PATH_NOT_FOUND) return false;
    for (unsigned i = 0; i < ARRAYSIZE(formats); ++i) {
        if (!(menu_mask & (1u << i))) continue;
        wchar_t verb[64];
        swprintf(verb, ARRAYSIZE(verb), L"shell\\%02u%ls", i, formats[i].ext);
        if (!menu_string(key, verb, L"MUIVerb", formats[i].label) ||
            !menu_string(key, verb, L"MultiSelectModel", L"Document")) return false;
        wcscat_s(verb, ARRAYSIZE(verb), L"\\command");
        swprintf(value, ARRAYSIZE(value), L"\"%ls\" --convert-file %ls \"%%1\"", exe, formats[i].ext);
        if (!menu_string(key, verb, NULL, value)) return false;
    }
    for (wchar_t *row = menu_presets; row && *row;) {
        wchar_t *sep = NULL;
        unsigned long long id = wcstoull(row, &sep, 10);
        if (sep == row || *sep != L'\t') return false;
        wchar_t *end = wcschr(sep + 1, L'\n');
        if (!end) return false;
        wchar_t verb[64];
        swprintf(verb, ARRAYSIZE(verb), L"shell\\preset-%llu", id);
        *end = 0;
        bool ok = menu_string(key, verb, L"MUIVerb", sep + 1);
        *end = L'\n';
        if (!ok || !menu_string(key, verb, L"MultiSelectModel", L"Document")) return false;
        wcscat_s(verb, ARRAYSIZE(verb), L"\\command");
        swprintf(value, ARRAYSIZE(value), L"\"%ls\" --convert-file preset-%llu \"%%1\"", exe, id);
        if (!menu_string(key, verb, NULL, value)) return false;
        row = end + 1;
    }
    return menu_string(key, NULL, L"PicarinaPath", exe) &&
           menu_string(key, NULL, L"PresetList", menu_presets ? menu_presets : L"") &&
           RegSetValueExW(key, L"FormatMask", 0, REG_DWORD, (const BYTE *)&menu_mask, sizeof(menu_mask)) == ERROR_SUCCESS;
}

// Only remove verbs owned by this copy, including the old standalone View command.
static bool remove_menu_entries(HKEY root, const wchar_t *exe, const wchar_t *verb, bool *changed) {
    bool ok = true;
    for (unsigned i = 0; i < ARRAYSIZE(menu_inputs); ++i) {
        wchar_t path[128], owner[MAX_PATH * 2];
        swprintf(path, ARRAYSIZE(path), L"Software\\Classes\\SystemFileAssociations\\.%ls\\shell\\Picarina.%ls",
                 menu_inputs[i], verb);
        DWORD size = sizeof(owner);
        LONG result = RegGetValueW(root, path, L"PicarinaPath", RRF_RT_REG_SZ, NULL, owner, &size);
        if (result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND) continue;
        if (result != ERROR_SUCCESS) {
            ok = false;
        } else if (!_wcsicmp(owner, exe)) {
            if (RegDeleteTreeW(root, path) == ERROR_SUCCESS) *changed = true;
            else ok = false;
        }
    }
    return ok;
}

static bool menu_entries(HKEY root, const wchar_t *exe, int mode, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
        wchar_t path[128], owner[MAX_PATH * 2];
        swprintf(path, ARRAYSIZE(path), L"Software\\Classes\\SystemFileAssociations\\.%ls\\shell\\Picarina.Convert",
                 menu_inputs[i]);
        HKEY key;
        if (mode == 1) {
            if (RegCreateKeyExW(root, path, 0, NULL, 0, KEY_WRITE | KEY_READ | DELETE, NULL, &key, NULL) != ERROR_SUCCESS)
                return false;
            bool written = write_menu(key, exe);
            RegCloseKey(key);
            if (!written) return false;
        } else {
            DWORD size = sizeof(owner);
            if (RegGetValueW(root, path, L"PicarinaPath", RRF_RT_REG_SZ, NULL, owner, &size) ||
                _wcsicmp(owner, exe)) return false;
            if (mode == -2) {
                if (RegOpenKeyExW(root, path, 0, KEY_READ, &key)) return false;
                wchar_t caption[128];
                DWORD bytes = sizeof(caption);
                bool current = !RegGetValueW(key, NULL, L"MUIVerb", RRF_RT_REG_SZ, NULL, caption, &bytes) &&
                               !wcscmp(caption, tr_shell_convert(pp_ui_lang())) && menu_current(key);
                RegCloseKey(key);
                if (!current) return false;
            }
        }
    }
    return true;
}

static bool explorer_menu(HKEY root, const wchar_t *exe, int mode, bool *changed) {
    const unsigned count = ARRAYSIZE(menu_inputs);
    *changed = false;
    if (mode < 0) return menu_entries(root, exe, mode, count);
    // Clean up even when Convert is already current or has been disabled.
    bool ok = remove_menu_entries(root, exe, L"View", changed);
    if (mode == 0) return remove_menu_entries(root, exe, L"Convert", changed) && ok;
    if (mode == 2 || mode == 3) {
        if (!menu_entries(root, exe, -1, mode == 2 ? 8 : count)) return mode == 2 && ok;
        if (menu_entries(root, exe, -2, count)) return ok;
    }
    *changed = true;
    return menu_entries(root, exe, 1, count) && ok;
}

int32_t pp_win_explorer_menu(int32_t mode) {
    wchar_t exe[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
    if (!n || n >= ARRAYSIZE(exe)) return 0;
    bool changed;
    bool ok = explorer_menu(HKEY_CURRENT_USER, exe, mode, &changed);
    if (changed) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return ok;
}

int32_t pp_win_configure_menu(int32_t mode, uint32_t mask, const uint8_t *names, size_t len) {
    if (len > INT_MAX || (len && !names)) return 0;
    wchar_t *rows = calloc(len + 1, sizeof(wchar_t));
    if (!rows) return 0;
    if (len && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)names,
                                    (int)len, rows, (int)len)) {
        free(rows);
        return 0;
    }
    menu_presets = rows;
    menu_mask = mask & 511u;
    if (!menu_mask && !len) menu_mask = 511;
    int32_t result = pp_win_explorer_menu(mode);
    menu_presets = NULL;
    menu_mask = 511;
    free(rows);
    return result;
}
