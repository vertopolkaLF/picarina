// Switch presentation on the existing viewer. Reset WS_EX_LAYERED before
// changing between UpdateLayeredWindow and constant-alpha window painting.
static void resize_pin(HWND hwnd, Picture *pic, double width, POINT center) {
    MONITORINFO m = {.cbSize = sizeof(m)};
    if (!GetMonitorInfoW(MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST), &m)) return;
    RECT work = m.rcWork;
    double ratio = (double)pic->h / pic->w;
    double maximum = fmin(work.right-work.left, (work.bottom-work.top) / ratio);
    int w = view_max(1, (int)round(fmin(maximum, fmax(width, dp(pic, 72) / fmax(1, ratio)))));
    int h = view_max(1, (int)round(w * ratio));
    int x = view_max(work.left, view_min(work.right-w, center.x-w/2));
    int y = view_max(work.top, view_min(work.bottom-h, center.y-h/2));
    SetWindowPos(hwnd, HWND_TOPMOST, x, y, w, h, SWP_FRAMECHANGED | SWP_NOACTIVATE);
}

static void pin_opacity(HWND hwnd, Pin *pin, int percent) {
    pin->opacity = view_max(10, view_min(100, percent));
    SetLayeredWindowAttributes(hwnd, 0, MulDiv(pin->opacity, 255, 100), LWA_ALPHA);
}

static void toggle_pin(HWND hwnd, Picture *pic) {
    Pin *p = &pic->pin;
    if (!pic->pixels) return;
    stop_strip(hwnd);
    stop_feedback(hwnd, &pic->tools);
    if (GetCapture() == hwnd) ReleaseCapture();
    if (pic->inspect.mode) inspect_mode(hwnd, pic, BROWSE);
    if (!p->active) {
        p->fullscreen = pic->fullscreen;
        p->maximized = IsZoomed(hwnd);
        if (p->maximized) ShowWindow(hwnd, SW_RESTORE);
        GetWindowRect(hwnd, &p->window);
        p->scale = pic->scale;
        p->dx = pic->dx;
        p->dy = pic->dy;
    }
    p->active = !p->active;
    if (p->active) SetPropW(hwnd, L"Picarina.PinnedImage.v1", (HANDLE)(uintptr_t)1);
    else RemovePropW(hwnd, L"Picarina.PinnedImage.v1");
    pic->fullscreen = !p->active && p->fullscreen;
    pic->zoom_dirty = false;
    SetRectEmpty(&pic->dirty);
    release_overlay(&pic->overlay);
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & ~WS_EX_LAYERED;
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE) & ~(WS_OVERLAPPEDWINDOW | WS_POPUP);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);
    SetWindowLongPtrW(hwnd, GWL_STYLE, style | (p->active || pic->fullscreen ? WS_POPUP : WS_OVERLAPPEDWINDOW));
    if (p->active || pic->fullscreen) SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED);
    if (p->active) {
        pic->scale = pic->dx = pic->dy = 0;
        pin_opacity(hwnd, p, p->opacity ? p->opacity : 100);
        POINT center = {(p->window.left+p->window.right)/2, (p->window.top+p->window.bottom)/2};
        resize_pin(hwnd, pic, pic->w * fmin(1, (double)dp(pic, 480)/view_max(pic->w, pic->h)), center);
    } else {
        pic->scale = p->scale;
        pic->dx = p->dx;
        pic->dy = p->dy;
        RECT r = p->window;
        SetWindowPos(hwnd, HWND_NOTOPMOST, r.left, r.top, r.right-r.left, r.bottom-r.top,
                     SWP_FRAMECHANGED | SWP_NOACTIVATE);
        if (pic->fullscreen) position_viewer(hwnd, pic);
        else if (p->maximized) ShowWindow(hwnd, SW_MAXIMIZE);
    }
    toolbar_layout(hwnd, pic);
    viewer_redraw(hwnd, pic, NULL);
}

#include "blood_menu.h"

static void pin_menu(HWND hwnd, Picture *pic) {
    const PpLang lang = pp_ui_lang();
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    append_menu_shortcut(menu, 0, 1, tr_viewer_pin_unpin(lang), L"P", icon_pin_fill);
    append_playback(menu, pic, lang);
    append_menu_shortcut(menu, 0, 3, tr_viewer_menu_edit_image(lang), L"E", icon_edit_fill);
    append_menu_shortcut(menu, 0, 4, tr_viewer_pin_copy_image(lang), L"Ctrl+C", icon_copy_fill);
    append_menu_shortcut(menu, 0, 5, tr_viewer_pin_save_as(lang), L"Ctrl+S", icon_menu_save);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    for (int i = 100; i >= 20; i -= 20) {
        wchar_t pct[16], label[64];
        swprintf(pct, ARRAYSIZE(pct), L"%d", i);
        tr_viewer_pin_opacity(lang, pct, label, ARRAYSIZE(label));
        AppendMenuW(menu, MF_STRING | (pic->pin.opacity == i ? MF_CHECKED : 0), i, label);
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    append_menu_shortcut(menu, 0, 2, tr_viewer_menu_close(lang), L"Esc", icon_close_fill);
    POINT cursor;
    GetCursorPos(&cursor);
    int cmd = viewer_popup(hwnd, pic, menu, cursor, TPM_LEFTALIGN, 246, 2, icon_pin_fill,
                           tr_viewer_menu_pinned(lang), NULL);
    DestroyMenu(menu);
    if (cmd == 1) toggle_pin(hwnd, pic);
    else if (cmd == 2) DestroyWindow(hwnd);
    else if (cmd == 3) viewer_send(hwnd,pic,L"editor");
    else if (cmd == 4) copy_picture(hwnd, pic);
    else if (cmd == 5) viewer_send(hwnd,pic,L"save-as");
    else if (cmd == CMD_PLAYBACK) viewer_command(hwnd, pic, cmd);
    else if (cmd) pin_opacity(hwnd, &pic->pin, cmd);
}

static bool pin_input(HWND hwnd, Picture *pic, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_GETMINMAXINFO: return true;
    case WM_SETCURSOR: SetCursor(LoadCursorW(NULL, IDC_SIZEALL)); return true;
    case WM_LBUTTONDOWN:
        pic->last = (POINT){GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        SetCapture(hwnd);
        return true;
    case WM_MOUSEMOVE:
        if (GetCapture() == hwnd && (wp & MK_LBUTTON)) {
            RECT r;
            GetWindowRect(hwnd, &r);
            SetWindowPos(hwnd, NULL, r.left+GET_X_LPARAM(lp)-pic->last.x, r.top+GET_Y_LPARAM(lp)-pic->last.y,
                         0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return true;
    case WM_LBUTTONUP:
        if (GetCapture() == hwnd) ReleaseCapture();
        return true;
    case WM_LBUTTONDBLCLK: toggle_pin(hwnd, pic); return true;
    case WM_MBUTTONUP: {
        RECT r;
        GetWindowRect(hwnd,&r);
        pin_opacity(hwnd,&pic->pin,100);
        resize_pin(hwnd,pic,pic->w,(POINT){(r.left+r.right)/2,(r.top+r.bottom)/2});
        return true;
    }
    case WM_RBUTTONUP: pin_menu(hwnd, pic); return true;
    case WM_MOUSEHWHEEL: return true;
    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        if (wp & MK_CONTROL) {
            pin_opacity(hwnd, &pic->pin, pic->pin.opacity + (delta > 0 ? 5 : -5));
        } else {
            RECT r;
            GetWindowRect(hwnd, &r);
            POINT center = {(r.left+r.right)/2, (r.top+r.bottom)/2};
            resize_pin(hwnd, pic, (r.right-r.left)*pow(1.12, (double)delta/WHEEL_DELTA), center);
        }
        return true;
    }
    case WM_KEYDOWN:
        if (wp == 'E' && !(lp & (1L << 30))) viewer_send(hwnd,pic,L"editor");
        else if ((wp == 'C' || wp == 'S') && (GetKeyState(VK_CONTROL)&0x8000) && !(lp & (1L << 30))) {
            if (wp == 'C') copy_picture(hwnd, pic);
            else viewer_send(hwnd, pic, L"save-as");
        }
        else if (wp>=VK_LEFT && wp<=VK_DOWN) {
            int delta=GetKeyState(VK_SHIFT)&0x8000 ? 10 : 1;
            RECT r;
            GetWindowRect(hwnd,&r);
            SetWindowPos(hwnd,NULL,r.left+delta*((wp==VK_RIGHT)-(wp==VK_LEFT)),
                r.top+delta*((wp==VK_DOWN)-(wp==VK_UP)),0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        } else if (wp == VK_ESCAPE) DestroyWindow(hwnd);
        else if ((wp == 'P' || wp == VK_F11) && !(lp & (1L << 30))) toggle_pin(hwnd, pic);
        else if (wp == VK_SPACE && pic->gif && !(lp & (1L << 30))) viewer_command(hwnd, pic, CMD_PLAYBACK);
        return true;
    }
    return false;
}
