// Per-user Default Apps registration. The Explorer menu is an independent
// preference. Never write extension defaults or Windows UserChoice values.
#include "viewer_types.h"

#define VIEW_CAPS L"Software\\Picarina\\Capabilities"
#define VIEW_TYPES VIEW_CAPS L"\\FileAssociations"
#define VIEW_APPS L"Software\\RegisteredApplications"
#define VIEW_PROGID L"Picarina.Image"
#define VIEW_CLASS L"Software\\Classes\\" VIEW_PROGID
#define VIEW_UNINSTALL L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Picarina_is1"

static bool viewer_matches(HKEY root, const wchar_t *key, const wchar_t *name, const wchar_t *expected) {
    wchar_t actual[2 * MAX_PATH + 64];
    DWORD size = sizeof(actual);
    return !RegGetValueW(root, key, name, RRF_RT_REG_SZ, NULL, actual, &size) &&
           !_wcsicmp(actual, expected);
}

static bool viewer_missing_or_ok(LONG rc) {
    return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND;
}

// Remove only our own Open With values, including formats whose optional
// codec has since been removed. Leave other handlers and the shared keys alone.
static bool viewer_prune(HKEY root, const ViewerTypes *keep) {
    HKEY key;
    LONG rc = RegOpenKeyExW(root, VIEW_TYPES, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key);
    if (rc) return viewer_missing_or_ok(rc);
    bool ok = true;
    for (DWORD index = 0; ; ) {
        wchar_t ext[17], path[100];
        DWORD len = ARRAYSIZE(ext);
        rc = RegEnumValueW(key, index, ext, &len, NULL, NULL, NULL, NULL);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc) { ok = false; break; }
        if (!viewer_extension(ext) || viewer_has(keep, ext) || !viewer_matches(key, NULL, ext, VIEW_PROGID)) {
            ++index;
            continue;
        }
        swprintf(path, ARRAYSIZE(path), L"Software\\Classes\\%ls\\OpenWithProgids", ext);
        if (!viewer_missing_or_ok(RegDeleteKeyValueW(root, path, VIEW_PROGID)) ||
            RegDeleteValueW(key, ext)) { ok = false; break; }
    }
    RegCloseKey(key);
    return ok;
}

static bool viewer_register(HKEY root, const wchar_t *exe, const ViewerTypes *types) {
    wchar_t icon[2 * MAX_PATH + 64], command[2 * MAX_PATH + 64];
    swprintf(icon, ARRAYSIZE(icon), L"\"%ls\",0", exe);
    swprintf(command, ARRAYSIZE(command), L"\"%ls\" --view \"%%1\"", exe);
    if (!menu_string(root, VIEW_CAPS, L"PicarinaPath", exe) ||
        !menu_string(root, VIEW_CAPS, L"ApplicationName", L"Picarina") ||
        !menu_string(root, VIEW_CAPS, L"ApplicationDescription", tr_shell_description(pp_ui_lang())) ||
        !menu_string(root, VIEW_CAPS, L"ApplicationIcon", icon) ||
        !menu_string(root, VIEW_CLASS, NULL, tr_shell_image(pp_ui_lang())) ||
        !menu_string(root, VIEW_CLASS L"\\Application", L"ApplicationName", L"Picarina") ||
        !menu_string(root, VIEW_CLASS L"\\Application", L"ApplicationIcon", icon) ||
        !menu_string(root, VIEW_CLASS L"\\DefaultIcon", NULL, icon) ||
        !menu_string(root, VIEW_CLASS L"\\shell\\open\\command", NULL, command)) return false;
    for (unsigned i = 0; i < types->count; ++i) {
        wchar_t path[100];
        swprintf(path, ARRAYSIZE(path), L"Software\\Classes\\%ls\\OpenWithProgids", types->ext[i]);
        if (!menu_string(root, VIEW_TYPES, types->ext[i], VIEW_PROGID) ||
            RegSetKeyValueW(root, path, VIEW_PROGID, REG_NONE, NULL, 0)) return false;
    }
    return viewer_prune(root, types) && menu_string(root, VIEW_APPS, L"Picarina", VIEW_CAPS);
}

static bool viewer_unregister(HKEY root, const wchar_t *exe) {
    if (!viewer_matches(root, VIEW_CAPS, L"PicarinaPath", exe)) return true;
    if (!viewer_prune(root, &(ViewerTypes){0})) return false;
    if (viewer_matches(root, VIEW_APPS, L"Picarina", VIEW_CAPS) &&
        !viewer_missing_or_ok(RegDeleteKeyValueW(root, VIEW_APPS, L"Picarina"))) return false;
    return viewer_missing_or_ok(RegDeleteTreeW(root, VIEW_CLASS)) &&
           viewer_missing_or_ok(RegDeleteTreeW(root, VIEW_CAPS));
}

// 0 uninstall, 1 register, 2 migrate a previous installation, 3 user clicked
// Choose defaults, 4 refresh localized labels only. Do not claim registration just by running a portable copy.
int32_t pp_win_viewer_registration(int32_t action) {
    wchar_t exe[2 * MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
    if (!n || n >= ARRAYSIZE(exe)) return 0;
    HKEY root = HKEY_CURRENT_USER;
    if (action == 2 || action == 4) {
        // Language changes only refresh labels owned by this copy. Never re-register
        // an uninstalled handler or change the user's extension defaults.
        if (viewer_matches(root, VIEW_APPS, L"Picarina", VIEW_CAPS)) {
            if (!viewer_matches(root, VIEW_CAPS, L"PicarinaPath", exe)) return 1;
            const wchar_t *description = tr_shell_description(pp_ui_lang());
            const wchar_t *image = tr_shell_image(pp_ui_lang());
            if (viewer_matches(root, VIEW_CAPS, L"ApplicationDescription", description) &&
                viewer_matches(root, VIEW_CLASS, NULL, image)) return 1;
            if (!menu_string(root, VIEW_CAPS, L"ApplicationDescription", description) ||
                !menu_string(root, VIEW_CLASS, NULL, image)) return 0;
            SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
            return 1;
        }
        if (action == 4 || !viewer_matches(root, VIEW_UNINSTALL, L"DisplayIcon", exe)) return 1;
    }
    if (action == 0) {
        if (!viewer_unregister(root, exe)) return 0;
    } else {
        ViewerTypes types = {0};
        viewer_types(&types);
        if (!viewer_register(root, exe, &types)) return 0;
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    if (action != 3) return 1;
    const wchar_t *url = pp_win_get_win_build() >= 22000
        ? L"ms-settings:defaultapps?registeredAppUser=Picarina" : L"ms-settings:defaultapps";
    return (INT_PTR)ShellExecuteW(NULL, L"open", url, NULL, NULL, SW_SHOWNORMAL) > 32;
}
