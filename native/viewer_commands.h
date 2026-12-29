// Viewer-only commands. Files dropped on the window and paths pasted from
// Explorer use the same transactional folder switch as the initial image.
enum {
    CMD_PASTE = 200, CMD_REVEAL, CMD_PATH, CMD_FILE, CMD_RENAME, CMD_RECYCLE, CMD_HIDE, CMD_REFRESH,
    CMD_PREVIOUS, CMD_NEXT, CMD_PLAYBACK, CMD_PIXEL, CMD_TEXT_COLOR, CMD_SELECT_TEXT, CMD_CLEAR_TEXT,
    CMD_COPY_RESULT, CMD_LEAVE_TOOL, CMD_RULER_DOWN, CMD_RULER_UP
};

static void toggle_controls(HWND hwnd, Picture *pic) {
    if (pic->pin.active || !pic->pixels) return;
    if (GetCapture() == hwnd) ReleaseCapture();
    if (pic->inspect.mode) inspect_mode(hwnd, pic, BROWSE);
    if (pic->details_open) toggle_details(hwnd, pic);
    pic->hidden = !pic->hidden;
    stop_strip(hwnd);
    stop_feedback(hwnd, &pic->tools);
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

// Sample before entering the native menu loop. The pointer and even the GIF
// frame may change while the user is choosing a command.
typedef struct {
    bool valid;
    DWORD pixel, text;
} ViewerProbe;

static ViewerProbe viewer_probe(const Picture *pic, RECT area, POINT cursor) {
    POINT at;
    if (!image_point(pic, area, cursor, &at)) return (ViewerProbe){0};
    return (ViewerProbe){true, source_pixel(pic, at.x, at.y), text_color(pic, at)};
}

static void copy_probe(HWND hwnd, Picture *pic, ViewerProbe probe, bool text) {
    if (!probe.valid) return;
    wchar_t color[64];
    color_text(text ? probe.text : probe.pixel, pic->tools.format, color);
    copy_text(hwnd, pic, color);
}

static void append_playback(HMENU menu, const Picture *pic, PpLang lang) {
    if (!pic->gif || (pic->gif->ended && !pic->gif->decoder)) return;
    bool playing = gif_playing(pic);
    append_menu_shortcut(menu, MF_STRING, CMD_PLAYBACK,
                         playing ? tr_viewer_menu_pause(lang) : pic->gif->ended ?
                         tr_viewer_menu_replay(lang) : tr_viewer_menu_play(lang),
                         tr_viewer_key_space(lang), playing ? icon_menu_pause : icon_menu_play);
}

static void viewer_command(HWND hwnd, Picture *pic, UINT cmd) {
    const PpLang lang = pp_ui_lang();
    if (cmd == CMD_PREVIOUS || cmd == CMD_NEXT) {
        advance_gallery(hwnd, pic, cmd == CMD_PREVIOUS ? -1 : 1);
        return;
    }
    if (cmd == CMD_PLAYBACK && pic->gif) {
        if (pic->inspect.mode) inspect_mode(hwnd, pic, BROWSE);
        toggle_gif(hwnd, pic);
        return;
    }
    if (cmd == CMD_LEAVE_TOOL) { inspect_mode(hwnd, pic, BROWSE); return; }
    if (cmd == CMD_SELECT_TEXT || cmd == CMD_CLEAR_TEXT) {
        if (ocr.pressed.word >= 0) ReleaseCapture();
        if (cmd == CMD_CLEAR_TEXT) clear_selection(hwnd, pic);
        else if (ocr.result && ocr.result->count && !pic->inspect.mode)
            select_text(hwnd, pic, (OcrPosition){0}, (OcrPosition){ocr.result->count - 1, 0}, true);
        return;
    }
    if (cmd == CMD_COPY_RESULT) {
        if (ocr.anchor.word >= 0 && !pic->inspect.mode) {
            wchar_t *text = selected_text();
            if (text) copy_text(hwnd, pic, text);
            else toolbar_notice(hwnd, pic, tr_viewer_notice_not_enough_memory(lang));
            free(text);
        } else copy_inspection(hwnd, pic);
        return;
    }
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

static HMENU image_actions(const Picture *pic, ViewerProbe probe) {
    const PpLang lang = pp_ui_lang();
    HMENU menu = CreatePopupMenu();
    if (!menu) return NULL;
    const Inspector *i = &pic->inspect;
    bool selected = !i->mode && ocr.anchor.word >= 0;
    bool result = i->mode == SCAN_QR ? qr.value != NULL :
                  i->mode == RULER || i->mode == CONTRAST ? i->valid : pic->tools.sampled;
    if (selected || (i->mode && result))
        append_menu_shortcut(menu, 0, CMD_COPY_RESULT, selected ? tr_viewer_menu_copy_text(lang) :
                             tr_viewer_menu_copy_result(lang), L"Ctrl+C", icon_copy_fill);
    if (i->mode == RULER) {
        append_menu_shortcut(menu, pic->ruler_level == RULER_LEVELS ? MF_GRAYED : 0, CMD_RULER_UP,
                             tr_viewer_menu_ruler_up(lang), NULL, icon_menu_add);
        append_menu_shortcut(menu, pic->ruler_level == 1 ? MF_GRAYED : 0, CMD_RULER_DOWN,
                             tr_viewer_menu_ruler_down(lang), NULL, icon_menu_subtract);
    }
    if (!i->mode && ocr.result && ocr.result->count)
        append_menu_shortcut(menu, 0, CMD_SELECT_TEXT, tr_viewer_menu_select_all(lang), L"Ctrl+A", icon_menu_text_area);
    if (i->mode || selected)
        append_menu_shortcut(menu, 0, selected ? CMD_CLEAR_TEXT : CMD_LEAVE_TOOL,
                             selected ? tr_viewer_menu_clear_selection(lang) : tr_viewer_menu_leave_tool(lang),
                             L"Esc", icon_close_fill);
    if (GetMenuItemCount(menu)) AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    append_playback(menu, pic, lang);
    if (gallery.total > 1) {
        append_menu_shortcut(menu, gallery_target(-1) == gallery.wanted ? MF_GRAYED : 0, CMD_PREVIOUS,
                             tr_viewer_menu_previous(lang), NULL, icon_left_fill);
        append_menu_shortcut(menu, gallery_target(1) == gallery.wanted ? MF_GRAYED : 0, CMD_NEXT,
                             tr_viewer_menu_next(lang), NULL, icon_right_fill);
    }
    if (pic->gif || gallery.total > 1) AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    append_menu_shortcut(menu, 0, TOOL_COPY, tr_viewer_menu_copy_image(lang), L"Ctrl+Shift+C", icon_copy_fill);
    // A pending decoder can swap the active file during menu tracking.
    bool file_ready = pic->path && gallery.active == gallery.wanted && !gallery.retry;
    if (file_ready) {
        append_menu_shortcut(menu, 0, CMD_FILE, tr_viewer_menu_file(lang), L"Ctrl+Shift+F", icon_menu_copy_2);
        append_menu_shortcut(menu, 0, CMD_PATH, tr_viewer_menu_path(lang), L"Ctrl+Shift+P", icon_menu_external_link);
    }
    append_menu_shortcut(menu, 0, CMD_PASTE, tr_viewer_menu_paste(lang), L"Ctrl+V", icon_menu_clipboard);
    if (probe.valid) {
        AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        append_menu_shortcut(menu, 0, CMD_PIXEL, tr_viewer_menu_copy_pixel(lang), L"Tab", icon_color_picker_fill);
        append_menu_shortcut(menu, 0, CMD_TEXT_COLOR, tr_viewer_menu_copy_text_color(lang), L"Shift+Tab", icon_menu_text);
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    append_menu_shortcut(menu, pic->details_open ? MF_CHECKED : 0, TOOL_DETAILS,
                         tr_viewer_details_title(lang), L"M", icon_information_fill);
    append_menu_shortcut(menu, 0, CMD_HIDE, pic->hidden ? tr_viewer_menu_show(lang) : tr_viewer_menu_hide(lang),
                         L"H", pic->hidden ? icon_menu_eye : icon_menu_eye_close);
    if (gallery.path) append_menu_shortcut(menu, 0, CMD_REFRESH, tr_viewer_menu_refresh(lang), L"F5", icon_clockwise_fill);
    if (file_ready) {
        AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        append_menu_shortcut(menu, 0, CMD_REVEAL, tr_viewer_menu_reveal(lang), L"Ctrl+L", icon_menu_folder_open);
        append_menu_shortcut(menu, 0, CMD_RENAME, tr_viewer_menu_rename(lang), L"F2", icon_edit_fill);
        append_menu_shortcut(menu, 0, CMD_RECYCLE, tr_viewer_menu_recycle(lang), L"Del", icon_menu_delete);
    }
    return menu;
}

static void image_menu(HWND hwnd, Picture *pic, POINT point) {
    ViewerProbe probe = viewer_probe(pic, image_area(hwnd, pic), point);
    HMENU menu = image_actions(pic, probe);
    if (!menu) return;
    wchar_t count[48] = {0};
    if (gallery.total > 1) swprintf(count, ARRAYSIZE(count), L"%d / %d", gallery.active + 1, gallery.total);
    POINT screen = point;
    ClientToScreen(hwnd, &screen);
    gallery.modal = true;
    UINT id = viewer_popup(hwnd, pic, menu, screen, TPM_LEFTALIGN, 312, CMD_RECYCLE,
                           icon_menu_pic, tr_viewer_menu_image(pp_ui_lang()), count);
    gallery.modal = false;
    DestroyMenu(menu);
    if (!id || !IsWindow(hwnd)) return;
    if (id == CMD_PIXEL || id == CMD_TEXT_COLOR) copy_probe(hwnd, pic, probe, id == CMD_TEXT_COLOR);
    else if (id == CMD_RULER_UP || id == CMD_RULER_DOWN) {
        if (pic->inspect.mode == RULER) adjust_ruler(hwnd, pic, point, id == CMD_RULER_UP ? WHEEL_DELTA : -WHEEL_DELTA);
    } else viewer_command(hwnd, pic, id);
}
