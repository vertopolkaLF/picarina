// Exercise the real overlay on an inactive desktop. Substitute both the
// screen pixels and the clipboard, even if the caller has a real desktop.
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <stdbool.h>
#include <stdio.h>
#include "../native/pp_win.h"

static HGLOBAL copied;
static bool busy;
static BOOL synthetic_blit(HDC dst, int x, int y, int w, int h, HDC src, int sx, int sy, DWORD op) {
    if (!(op & CAPTUREBLT)) return BitBlt(dst, x, y, w, h, src, sx, sy, op);
    return PatBlt(dst, 0, 0, w, h, BLACKNESS) &&
        SetPixelV(dst, 8, 9, RGB(11, 22, 33)) && SetPixelV(dst, 10, 10, RGB(44, 55, 66));
}
#define BitBlt synthetic_blit
#define OpenClipboard(hwnd) ((hwnd) != NULL && !busy)
#define EmptyClipboard() (copied == NULL)
#define SetClipboardData(fmt, data) ((fmt) == CF_DIB ? (copied = (data)) : NULL)
#define CloseClipboard() ((void)0)
#include "../native/screenshot.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Screenshot test failed at %d: %s\n", __LINE__, #x); return 1; } } while (0)

static bool wait_for_probe(HWND hwnd) {
    Screenshot *s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!s || !s->probe) return false;
    SendMessageW(hwnd, WM_TIMER, SHOT_PROBE_TIMER, 0);
    ULONGLONG until = GetTickCount64() + 4000;
    while (GetTickCount64() < until) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            DispatchMessageW(&msg);
            if (msg.message == SHOT_HIT_READY && msg.hwnd == hwnd) return true;
        }
        MsgWaitForMultipleObjects(0, NULL, FALSE, 20, QS_ALLINPUT);
    }
    return false;
}

static int test_window_selection(void) {
    HINSTANCE instance = GetModuleHandleW(NULL);
    HWND panel = CreateWindowExW(0, L"STATIC", L"Panel", WS_POPUP | WS_VISIBLE,
        100, 110, 480, 320, NULL, NULL, instance, NULL);
    HWND container = CreateWindowExW(0, L"STATIC", L"Group", WS_CHILD | WS_VISIBLE,
        30, 40, 300, 160, panel, NULL, instance, NULL);
    HWND button = CreateWindowExW(0, L"BUTTON", L"Sample", WS_CHILD | WS_VISIBLE,
        20, 20, 100, 36, container, NULL, instance, NULL);
    CHECK(panel && container && button);
    INITCOMMONCONTROLSEX init = {sizeof(init), ICC_BAR_CLASSES};
    CHECK(InitCommonControlsEx(&init));
    HWND bar = CreateWindowExW(0, TOOLBARCLASSNAMEW, NULL,
        WS_CHILD | WS_VISIBLE | CCS_NOPARENTALIGN | CCS_NORESIZE | TBSTYLE_FLAT,
        20, 230, 400, 50, panel, NULL, instance, NULL);
    CHECK(bar);
    SendMessageW(bar, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    TBBUTTON tool = {.iBitmap = I_IMAGENONE, .idCommand = 1, .fsState = TBSTATE_ENABLED,
        .fsStyle = BTNS_BUTTON | BTNS_AUTOSIZE | BTNS_SHOWTEXT, .iString = (INT_PTR)L"Copy selection"};
    CHECK(SendMessageW(bar, TB_ADDBUTTONSW, 1, (LPARAM)&tool));
    RECT tool_rect;
    CHECK(SendMessageW(bar, TB_GETITEMRECT, 0, (LPARAM)&tool_rect));
    MapWindowPoints(bar, NULL, (POINT *)&tool_rect, 2);
    CHECK(pp_win_screenshot(0));
    HWND hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    Screenshot *s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    RECT target;
    CHECK(GetWindowRect(button, &target));
    OffsetRect(&target, -s->x, -s->y);
    LPARAM point = MAKELPARAM(target.left + 10, target.top + 10);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, point);
    CHECK(s->path.window == panel && s->path.count == 3);
    RECT r = shot_selection(s);
    CHECK(EqualRect(&r, &target));
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
    r = shot_selection(s);
    CHECK(r.right - r.left == 300 && r.bottom - r.top == 160);
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), 0);
    r = shot_selection(s);
    CHECK(EqualRect(&r, &target));
    SendMessageW(hwnd, WM_KEYDOWN, VK_SHIFT, 0);
    r = shot_selection(s);
    CHECK(r.right - r.left == 480 && r.bottom - r.top == 320);
    SendMessageW(hwnd, WM_KEYUP, VK_SHIFT, 0);
    CHECK(wait_for_probe(hwnd));
    CHECK(s->path.levels[s->level].type == UIA_ButtonControlTypeId);
    OffsetRect(&tool_rect, -s->x, -s->y);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(tool_rect.left + 5, tool_rect.top + 5));
    CHECK(s->path.count == 2);
    CHECK(wait_for_probe(hwnd));
    r = shot_selection(s);
    CHECK(EqualRect(&r, &tool_rect));
    // Common Controls can expose toolbar commands as menu items or buttons.
    int role = s->path.levels[s->level].type;
    CHECK(role == UIA_ButtonControlTypeId || role == UIA_MenuItemControlTypeId);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, point);
    // A late answer for the toolbar must not replace the current target.
    SendMessageW(hwnd, SHOT_HIT_READY, s->probe->serial, 0);
    r = shot_selection(s);
    CHECK(EqualRect(&r, &target));
    UpdateWindow(hwnd);
    SendMessageW(hwnd, WM_LBUTTONDOWN, 0, point);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, point + 1);
    CHECK(copied && shot_result.width == 100 && shot_result.height == 36);
    copied = GlobalFree(copied);
    uint64_t meta[5];
    uint8_t preview[SHOT_PREVIEW * SHOT_PREVIEW * 4];
    CHECK(shot_poll(meta, preview, sizeof(preview)) > 0);
    CHECK(pp_win_screenshot(0));
    hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    SendMessageW(hwnd, WM_LBUTTONDOWN, 0, point);
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(target.left + 50, target.top + 30));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(target.left + 50, target.top + 30));
    CHECK(copied && shot_result.width == 40 && shot_result.height == 20);
    copied = GlobalFree(copied);
    CHECK(shot_poll(meta, preview, sizeof(preview)) > 0);
    DestroyWindow(panel);
    return 0;
}

int main(void) {
    wchar_t name[64];
    swprintf(name, ARRAYSIZE(name), L"PicarinaShotTest-%lu", GetCurrentProcessId());
    HDESK isolated = CreateDesktopW(name, NULL, NULL, 0, GENERIC_ALL, NULL);
    CHECK(isolated && SetThreadDesktop(isolated));
    CHECK(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2));
    uint64_t meta[5] = {0};
    uint8_t preview[SHOT_PREVIEW * SHOT_PREVIEW * 4];
    RECT clipped = shot_area((POINT){50, 30}, (POINT){-1, -2}, 20, 10);
    CHECK(!clipped.left && !clipped.top && clipped.right == 20 && clipped.bottom == 10);
    RECT edges = shot_area((POINT){0, 0}, (POINT){19, 9}, 20, 10);
    CHECK(EqualRect(&clipped, &edges));
    CHECK(!test_window_selection());

    CHECK(pp_win_screenshot(0));
    HWND hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd && IsWindowVisible(hwnd));
    SendMessageW(hwnd, WM_LBUTTONDOWN, 0, MAKELPARAM(11, 11));
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(8, 9));
    UpdateWindow(hwnd);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(8, 9));
    CHECK(!IsWindow(hwnd) && copied);
    CHECK(shot_poll(meta, NULL, 0) == -24);
    CHECK(shot_poll(meta, preview, sizeof(preview)) == 24);
    CHECK(meta[0] == PP_EV_SCREENSHOT && meta[1] == 3 && meta[2] == 2 && meta[3] == 3 && meta[4] == 2);
    CHECK(!memcmp(preview, (uint8_t[]){11, 22, 33, 255}, 4));
    CHECK(!memcmp(preview + 20, (uint8_t[]){44, 55, 66, 255}, 4));
    BITMAPINFOHEADER *header = GlobalLock(copied);
    CHECK(header && header->biWidth == 3 && header->biHeight == 2 && header->biSizeImage == 24);
    uint32_t *pixels = (uint32_t *)(header + 1);
    CHECK(pixels[3] == 0xff0b1621 && pixels[2] == 0xff2c3742 && pixels[1] == 0xff000000);
    GlobalUnlock(copied);
    copied = GlobalFree(copied);

    CHECK(pp_win_screenshot(0));
    hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    SendMessageW(hwnd, WM_LBUTTONDOWN, 0, MAKELPARAM(10, 10));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(10, 10));
    CHECK(IsWindow(hwnd) && !shot_result.kind);
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(!IsWindow(hwnd) && !copied && shot_poll(meta, NULL, 0) == 0 && meta[0] == PP_EV_SHOT_CANCELLED);

    CHECK(pp_win_screenshot(0));
    hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    RECT monitor = shot_monitor((Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    SendMessageW(hwnd, WM_KEYDOWN, VK_SPACE, 0);
    CHECK(copied && shot_poll(meta, preview, sizeof(preview)) > 0 && meta[0] == PP_EV_SCREENSHOT);
    CHECK(meta[1] == (unsigned)(monitor.right - monitor.left) && meta[2] == (unsigned)(monitor.bottom - monitor.top));
    copied = GlobalFree(copied);

    CHECK(pp_win_screenshot(1) && copied && shot_poll(meta, preview, sizeof(preview)) > 0);
    CHECK(meta[0] == PP_EV_SCREENSHOT && meta[1] == (unsigned)GetSystemMetrics(SM_CXVIRTUALSCREEN));
    CHECK(meta[2] == (unsigned)GetSystemMetrics(SM_CYVIRTUALSCREEN) && meta[3] <= SHOT_PREVIEW && meta[4] <= SHOT_PREVIEW);
    copied = GlobalFree(copied);
    CHECK(pp_win_screenshot(0));
    hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    CHECK(copied && shot_poll(meta, preview, sizeof(preview)) > 0 && meta[0] == PP_EV_SCREENSHOT);
    CHECK(meta[1] == (unsigned)GetSystemMetrics(SM_CXVIRTUALSCREEN) && meta[2] == (unsigned)GetSystemMetrics(SM_CYVIRTUALSCREEN));
    copied = GlobalFree(copied);
    busy = true;
    CHECK(pp_win_screenshot(1) && !copied && shot_poll(meta, NULL, 0) == 0 && meta[0] == PP_EV_SHOT_FAILED);
    puts("Screenshot overlay, DIB, thumbnail, cancel and clipboard tests passed");
    return 0;
}
