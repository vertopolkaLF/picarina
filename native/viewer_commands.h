// Viewer-only commands. Files dropped on the window and paths pasted from
// Explorer use the same transactional folder switch as the initial image.
enum { CMD_PASTE = 200, CMD_REVEAL, CMD_PATH, CMD_FILE, CMD_RENAME, CMD_RECYCLE, CMD_HIDE, CMD_REFRESH };

static void toggle_controls(HWND hwnd, Picture *pic) {
    if (pic->pin.active || !pic->pixels) return;
    if (GetCapture() == hwnd) ReleaseCapture();
    if (pic->inspect.mode) inspect_mode(hwnd, pic, BROWSE);
    if (pic->details_open) toggle_details(hwnd, pic);
    pic->hidden = !pic->hidden;
    pic->tools.hot = TOOL_NONE;
    if (pic->tools.tips) SendMessageW(pic->tools.tips, TTM_ACTIVATE, !pic->hidden, 0);
    toolbar_layout(hwnd, pic);
    clamp_pan(pic, image_area(hwnd, pic));
    refresh_strip(hwnd, pic);
    viewer_redraw(hwnd, pic, NULL);
}

static wchar_t *drop_path(HDROP drop) {
    UINT n = drop ? DragQueryFileW(drop, 0, NULL, 0) : 0;
    if (!n || n >= 32768) return NULL;
    wchar_t *path = calloc(n + 1, sizeof(wchar_t));
    if (!path || DragQueryFileW(drop, 0, path, n + 1) != n) {
        free(path);
        return NULL;
    }
    return path;
}

static wchar_t *clipboard_path(void) {
    if (!OpenClipboard(NULL)) return NULL;
    wchar_t *path = drop_path((HDROP)GetClipboardData(CF_HDROP));
    if (!path && !IsClipboardFormatAvailable(CF_DIB) && !IsClipboardFormatAvailable(CF_DIBV5) &&
        !IsClipboardFormatAvailable(RegisterClipboardFormatW(L"PNG"))) {
        HANDLE data = GetClipboardData(CF_UNICODETEXT);
        size_t capacity = data ? GlobalSize(data) / sizeof(wchar_t) : 0;
        const wchar_t *s = capacity && capacity <= 32770 ? GlobalLock(data) : NULL;
        if (s) {
            size_t len = wcsnlen(s, capacity);
            if (len && len < capacity) {
                if (len >= 2 && s[0] == L'"' && s[len-1] == L'"') { ++s; len -= 2; }
                if (len > 2 && ((s[1] == L':' && (s[2] == L'\\' || s[2] == L'/')) ||
                    (s[0] == L'\\' && s[1] == L'\\'))) {
                    path = calloc(len+1, sizeof(wchar_t));
                    if (path) wmemcpy(path, s, len);
                }
            }
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    return path;
}

static bool reveal_file(const wchar_t *path) {
    PIDLIST_ABSOLUTE id = ILCreateFromPathW(path);
    if (!id) return false;
    HRESULT status = SHOpenFolderAndSelectItems(id, 0, NULL, 0);
    ILFree(id);
    return SUCCEEDED(status);
}

static bool copy_file_path(const wchar_t *path) {
    int n = WideCharToMultiByte(CP_UTF8, 0, path, -1, NULL, 0, NULL, NULL);
    BYTE *bytes = n > 1 ? malloc(n) : NULL;
    bool ok = bytes && WideCharToMultiByte(CP_UTF8, 0, path, -1, (char *)bytes, n, NULL, NULL)
              && pp_win_clipboard_write_file(bytes, n - 1);
    free(bytes);
    return ok;
}

static bool recycle_file(HWND hwnd, const wchar_t *path) {
    const PpLang lang = pp_ui_lang();
    // Do not silently fall back to permanent deletion on a network share.
    wchar_t volume[MAX_PATH];
    if (!GetVolumePathNameW(path, volume, ARRAYSIZE(volume)) || GetDriveTypeW(volume) != DRIVE_FIXED)
        return false;
    if (MessageBoxW(hwnd, file_title(path), tr_viewer_file_confirm(lang),
                    MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) != IDYES) return true;
    IFileOperation *op = NULL;
    IShellItem *item = NULL;
    BOOL aborted = TRUE;
    bool ok = SUCCEEDED(SHCreateItemFromParsingName(path, NULL, &IID_IShellItem, (void **)&item)) &&
        SUCCEEDED(CoCreateInstance(&CLSID_FileOperation, NULL, CLSCTX_INPROC_SERVER,
                                   &IID_IFileOperation, (void **)&op)) &&
        SUCCEEDED(IFileOperation_SetOwnerWindow(op, hwnd)) &&
        SUCCEEDED(IFileOperation_SetOperationFlags(op, FOFX_RECYCLEONDELETE | FOFX_ADDUNDORECORD |
                                                    FOF_ALLOWUNDO | FOF_WANTNUKEWARNING | FOF_SILENT)) &&
        SUCCEEDED(IFileOperation_DeleteItem(op, item, NULL)) &&
        SUCCEEDED(IFileOperation_PerformOperations(op)) &&
        SUCCEEDED(IFileOperation_GetAnyOperationsAborted(op, &aborted)) && !aborted;
    if (op) IFileOperation_Release(op);
    if (item) IShellItem_Release(item);
    return ok;
}

static bool valid_leaf(const wchar_t *name) {
    size_t len = wcslen(name);
    if (!len || len > 255 || name[len-1] == L'.' || name[len-1] == L' ' ||
        wcspbrk(name, L"\\/:*?\"<>|")) return false;
    for (size_t i = 0; i < len; ++i) if (name[i] < 32) return false;
    return true;
}

static INT_PTR CALLBACK rename_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    const PpLang lang = pp_ui_lang();
    if (msg == WM_INITDIALOG) {
        const wchar_t *old = file_title((const wchar_t *)lp);
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        SetWindowTextW(dlg, tr_viewer_menu_rename(lang));
        HWND input = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", old, WS_CHILD | WS_VISIBLE |
            WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 1, 1, dlg, (HMENU)101, NULL, NULL);
        HWND ok = CreateWindowW(L"BUTTON", tr_viewer_menu_rename(lang), WS_CHILD | WS_VISIBLE |
            WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 0, 1, 1, dlg, (HMENU)IDOK, NULL, NULL);
        HWND cancel = CreateWindowW(L"BUTTON", tr_viewer_menu_cancel(lang), WS_CHILD | WS_VISIBLE |
            WS_TABSTOP, 0, 0, 1, 1, dlg, (HMENU)IDCANCEL, NULL, NULL);
        HWND windows[] = {input, ok, cancel};
        RECT boxes[] = {{9,10,253,26}, {87,35,167,52}, {173,35,253,52}};
        for (int i = 0; i < 3; ++i) {
            RECT r = boxes[i];
            MapDialogRect(dlg, &r);
            MoveWindow(windows[i], r.left, r.top, r.right-r.left, r.bottom-r.top, TRUE);
            SendMessageW(windows[i], WM_SETFONT, SendMessageW(dlg, WM_GETFONT, 0, 0), TRUE);
        }
        SendMessageW(input, EM_SETLIMITTEXT, 255, 0);
        const wchar_t *dot = wcsrchr(old, L'.');
        SetFocus(input);
        SendMessageW(input, EM_SETSEL, 0, dot && dot > old ? dot-old : -1);
        return FALSE;
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(dlg, IDCANCEL);
        return TRUE;
    }
    if (msg != WM_COMMAND || LOWORD(wp) != IDOK) return FALSE;
    const wchar_t *path = (const wchar_t *)GetWindowLongPtrW(dlg, DWLP_USER);
    wchar_t name[256];
    GetDlgItemTextW(dlg, 101, name, ARRAYSIZE(name));
    size_t dir = file_title(path) - path;
    wchar_t *target = calloc(dir + ARRAYSIZE(name), sizeof(wchar_t));
    if (target && valid_leaf(name)) {
        wmemcpy(target, path, dir);
        wcscpy_s(target + dir, ARRAYSIZE(name), name);
        if (!wcscmp(path, target) || MoveFileExW(path, target, 0)) {
            free(target);
            EndDialog(dlg, IDOK);
            return TRUE;
        }
    }
    free(target);
    MessageBoxW(dlg, tr_viewer_file_bad_name(lang), tr_viewer_menu_rename(lang), MB_OK | MB_ICONWARNING);
    return TRUE;
}

static bool rename_file(HWND hwnd, const wchar_t *path) {
    // A native modal edit control handles IME, keyboard selection, and DPI.
    DWORD buffer[64] = {0};
    DLGTEMPLATE *tpl = (DLGTEMPLATE *)buffer;
    tpl->style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER | DS_SETFONT;
    tpl->cx = 262;
    tpl->cy = 61;
    WORD *font = (WORD *)(tpl + 1) + 3;
    *font++ = 9;
    wcscpy_s((wchar_t *)font, 32, L"Segoe UI");
    return DialogBoxIndirectParamW(GetModuleHandleW(NULL), tpl, hwnd, rename_proc, (LPARAM)path) >= 0;
}

static void viewer_command(HWND hwnd, Picture *pic, UINT cmd) {
    const PpLang lang = pp_ui_lang();
    if (cmd == CMD_HIDE) { toggle_controls(hwnd, pic); return; }
    if (cmd == CMD_PASTE) {
        wchar_t *path = clipboard_path();
        queue_scan(path ? OPEN_PATH : PASTE_PIXELS, path, false);
        free(path);
        return;
    }
    if (cmd == CMD_REFRESH) {
        gallery.retries = 0;
        if (gallery.path) queue_scan(REFRESH_LIST, pic->path ? pic->path : gallery.path, true);
        return;
    }
    if (cmd == TOOL_DETAILS && pic->hidden) toggle_controls(hwnd, pic);
    if (cmd == TOOL_COPY || cmd == TOOL_DETAILS) { use_tool(hwnd, pic, (Tool)cmd); return; }
    if (!pic->path || gallery.modal || gallery.wanted != gallery.active || gallery.retry) return;
    if (cmd == CMD_PATH) { copy_text(hwnd, pic, pic->path); return; }
    if (cmd == CMD_FILE) {
        toolbar_notice(hwnd, pic, copy_file_path(pic->path) ? tr_viewer_notice_copied(lang) :
                       tr_viewer_notice_clipboard_unavailable(lang));
        return;
    }
    if (cmd != CMD_REVEAL && cmd != CMD_RENAME && cmd != CMD_RECYCLE) return;
    if (cmd != CMD_REVEAL && pic->bar.file_id && image_file_id(pic->path) != pic->bar.file_id) {
        SetTimer(hwnd, refresh_timer, 80, NULL);
        toolbar_notice(hwnd, pic, tr_viewer_notice_failed(lang));
        return;
    }
    wchar_t *path = _wcsdup(pic->path);
    if (!path) return;
    gallery.modal = true;
    bool ok = cmd == CMD_REVEAL ? reveal_file(path) :
              cmd == CMD_RENAME ? rename_file(hwnd, path) : recycle_file(hwnd, path);
    gallery.modal = false;
    free(path);
    if (!ok) MessageBoxW(hwnd, tr_viewer_file_failed(lang), L"Picarina", MB_OK | MB_ICONWARNING);
    if (cmd != CMD_REVEAL && ok && gallery.path)
        queue_scan(REFRESH_LIST, pic->path ? pic->path : gallery.path, false);
}

static void image_menu(HWND hwnd, Picture *pic, POINT point) {
    const PpLang lang = pp_ui_lang();
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    append_menu_shortcut(menu, MF_STRING, TOOL_COPY, tr_viewer_menu_copy_image(lang), L"Ctrl+Shift+C");
    if (pic->path) {
        append_menu_shortcut(menu, MF_STRING, CMD_FILE, tr_viewer_menu_file(lang), L"Ctrl+Shift+F");
        append_menu_shortcut(menu, MF_STRING, CMD_PATH, tr_viewer_menu_path(lang), L"Ctrl+Shift+P");
    }
    append_menu_shortcut(menu, MF_STRING, CMD_PASTE, tr_viewer_menu_paste(lang), L"Ctrl+V");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    if (pic->path) {
        append_menu_shortcut(menu, MF_STRING, CMD_REVEAL, tr_viewer_menu_reveal(lang), L"Ctrl+L");
        append_menu_shortcut(menu, MF_STRING, CMD_RENAME, tr_viewer_menu_rename(lang), L"F2");
        append_menu_shortcut(menu, MF_STRING, CMD_RECYCLE, tr_viewer_menu_recycle(lang), L"Del");
        AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    }
    if (gallery.path) append_menu_shortcut(menu, MF_STRING, CMD_REFRESH, tr_viewer_menu_refresh(lang), L"F5");
    append_menu_shortcut(menu, MF_STRING | (pic->details_open ? MF_CHECKED : 0),
                         TOOL_DETAILS, tr_viewer_details_title(lang), L"M");
    append_menu_shortcut(menu, MF_STRING, CMD_HIDE,
                         pic->hidden ? tr_viewer_menu_show(lang) : tr_viewer_menu_hide(lang), L"H");
    ClientToScreen(hwnd, &point);
    gallery.modal = true;
    UINT id = blood_popup_width(menu, TPM_RETURNCMD | TPM_NONOTIFY, point.x, point.y, hwnd, 316);
    gallery.modal = false;
    DestroyMenu(menu);
    if (id) viewer_command(hwnd, pic, id);
}
