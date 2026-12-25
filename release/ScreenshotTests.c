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
static HDC paint_dc;
static unsigned presents;
static POINT rim, caption;
static bool check_frame, complete;

static HDC test_begin_paint(HWND hwnd, PAINTSTRUCT *ps) {
    paint_dc = BeginPaint(hwnd, ps);
    return paint_dc;
}

static BOOL synthetic_blit(HDC dst, int x, int y, int w, int h, HDC src, int sx, int sy, DWORD op) {
    if (check_frame && dst == paint_dc) {
        ++presents;
        // Inspect what is sent to the window at the instant of presentation.
        // Checking after EndPaint would miss intermediate, half-drawn frames.
        complete = GetPixel(src, sx + rim.x - x, sy + rim.y - y) == RGB(255, 255, 255) &&
                   GetPixel(src, sx + caption.x - x, sy + caption.y - y) == RGB(21, 24, 31);
    }
    if (!(op & CAPTUREBLT)) return BitBlt(dst, x, y, w, h, src, sx, sy, op);
    return PatBlt(dst, 0, 0, w, h, BLACKNESS) &&
        SetPixelV(dst, 8, 9, RGB(11, 22, 33)) && SetPixelV(dst, 10, 10, RGB(44, 55, 66));
}
#define BeginPaint test_begin_paint
#define BitBlt synthetic_blit
#define OpenClipboard(hwnd) ((hwnd) != NULL && !busy)
#define EmptyClipboard() (copied == NULL)
#define SetClipboardData(fmt, data) ((fmt) == CF_DIB ? (copied = (data)) : NULL)
#define CloseClipboard() ((void)0)
#include "../native/screenshot.h"

// Match the packed Blood theme, including the user's UI scale.
static const uint32_t theme[] = {
    1000, 14, 0x1A1D25, 0x15181F, 0x0E1016, 0x383E4B, 0x78A8FF, 0xB5D2FF,
    0xF4F4F5, 0xB0B8C9, 0x949DB0, 0x30323B, 0x1C1D24, 0x41434D, 0xDFE1EA,
    0x1B2D4A, 0x162134, 0x32486A, 0x4589E8, 0xADCBF5
};
static_assert(sizeof(theme) == sizeof(ShotPalette));
static uint8_t font_path[4096], test_icon[48*48*4];
static size_t font_len;
static int capture(int desktop) {
    return pp_win_screenshot(desktop, theme, ARRAYSIZE(theme), test_icon, sizeof(test_icon), font_path, font_len);
}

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

static int test_style(void) {
    wchar_t dir[1024];
    DWORD n = GetFullPathNameW(L"assets\\fonts", ARRAYSIZE(dir), dir, NULL);
    CHECK(n && n < ARRAYSIZE(dir));
    font_len = WideCharToMultiByte(CP_UTF8, 0, dir, (int)n, (char *)font_path, sizeof(font_path), NULL, NULL);
    CHECK(font_len);
    memset(test_icon, 255, sizeof(test_icon));
    CHECK(!pp_win_screenshot(0, theme, ARRAYSIZE(theme)-1, NULL, 0, NULL, 0));
    const unsigned scales[] = {750, 1000, 1250, 1500, 1600};
    for (unsigned i = 0; i < ARRAYSIZE(scales); ++i) {
        ShotStyle ui = {0};
        memcpy(&ui.palette, theme, sizeof(theme));
        ui.palette.scale = scales[i];
        CHECK(shot_init_style(&ui, 96, test_icon, sizeof(test_icon), font_path, font_len));
        CHECK(ui.unit == MulDiv(8, scales[i], 1000));
        CHECK(ui.tile.w == 4*ui.unit && ui.keycap.h == 3*ui.unit);
        CHECK(GetPixel(ui.tile.image.dc, ui.tile.w/2, ui.tile.h/2) == shot_color(ui.palette.glyph));
        HDC dc = ui.hint.image.dc;
        HGDIOBJ old = SelectObject(dc, ui.title);
        wchar_t face[64];
        CHECK(GetTextFaceW(dc, ARRAYSIZE(face), face) && !wcscmp(face, L"Google Sans SemiBold"));
        SelectObject(dc, ui.body);
        CHECK(shot_width(dc, L"Click to copy or drag to select") <= ui.hint.w - 23*ui.unit);
        CHECK(shot_width(dc, L"Shortcuts") <= 8*ui.unit);
        SelectObject(dc, ui.meta);
        CHECK(shot_width(dc, L"X  -32767    Y  -32767") <= 14*ui.unit);
        Screenshot shot = {.ui = ui, .x = -1920, .w = 6400, .h = 1440, .pointer = {2929, 717}};
        RECT window = {1920, 0, 4480, 1440};
        ShotReadout layout = shot_measure_readout(dc, &shot, window);
        CHECK(layout.text_x == layout.inset + ui.tile.w + 5*ui.unit/4);
        CHECK(layout.width - layout.text_x - layout.inset >= shot_width(dc, layout.coords));
        CHECK(layout.width <= 24*ui.unit);
        if (scales[i] == 1500) {
            CHECK(!layout.kind && layout.inset == 18);
            SelectObject(dc, ui.title);
            int trailing = layout.width - layout.text_x - shot_width(dc, layout.dims);
            CHECK(trailing >= layout.inset && trailing <= layout.inset + 1);
        }
        shot.pointer.x = 1920 + 999;
        CHECK(shot_measure_readout(dc, &shot, window).width == layout.width);
        shot.pointer.x++;
        CHECK(shot_measure_readout(dc, &shot, window).width == layout.width);
        SelectObject(dc, old);
        shot_release_style(&ui);
    }
    return 0;
}

static int test_loupe(void) {
    RECT monitor = {1920, 360, 4480, 1800}, empty = {0};
    POINT corners[] = {{1920, 360}, {4479, 360}, {1920, 1799}, {4479, 1799}};
    for (unsigned i = 0; i < ARRAYSIZE(corners); ++i) {
        RECT lens = shot_loupe_bounds(corners[i], monitor, empty, empty, 10, 170), clipped;
        CHECK(IntersectRect(&clipped, &monitor, &lens) && EqualRect(&clipped, &lens));
        CHECK(!PtInRect(&lens, corners[i]));
        CHECK(lens.right - lens.left == SHOT_CELLS * shot_zoom(monitor));
    }
    RECT button = {1920, 360, 2140, 420}, overlap;
    RECT lens = shot_loupe_bounds(corners[0], monitor, empty, button, 10, 240);
    CHECK(!IsRectEmpty(&lens) && !IntersectRect(&overlap, &lens, &button));
    // Both columns would be too narrow for a full readout at high DPI.
    RECT narrow = {0, 0, 600, 1080};
    POINT center = {300, 540};
    lens = shot_loupe_bounds(center, narrow, empty, narrow, 16, 384);
    CHECK(!IsRectEmpty(&lens) && !PtInRect(&lens, center));
    CHECK(lens.left >= 0 && lens.right <= narrow.right);

    // Render the guides and lens into an offscreen DIB. The test pattern is
    // asymmetric so mirroring, sampling a neighbor or reading the overlay fails.
    Screenshot *s = calloc(1, sizeof(*s));
    CHECK(s);
    s->w = 960; s->h = 720; s->x = -960; s->y = -100;
    s->pointer = (POINT){250, 180};
    CHECK(shot_surface(&s->original, NULL, s->w, s->h));
    CHECK(shot_surface(&s->shaded, NULL, s->w, s->h));
    memcpy(&s->ui.palette, theme, sizeof(theme));
    CHECK(shot_init_style(&s->ui, 96, NULL, 0, NULL, 0));
    shot_init_loupe(s);
    CHECK(s->guides && s->lens_pixels);
    int pos = s->pointer.y * s->w + s->pointer.x;
    s->original.pixels[pos] = 0x273cab;
    s->original.pixels[pos - s->w + 1] = 0xc13264;
    HDC dc = s->shaded.dc;
    SelectObject(dc, GetStockObject(DC_PEN));
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SetBkMode(dc, TRANSPARENT);
    shot_guides(dc, s);
    bool row = false, column = false;
    for (int i = 0; i < 40; ++i) {
        if (GetPixel(dc, i, s->pointer.y) == shot_color(s->ui.palette.accent)) row = true;
        if (GetPixel(dc, s->pointer.x, i) == shot_color(s->ui.palette.accent)) column = true;
    }
    CHECK(row && column);
    monitor = (RECT){0, 0, s->w, s->h};
    shot_loupe(dc, s, monitor, empty, empty, 8);
    lens = shot_loupe_bounds(s->pointer, monitor, empty, empty, 8, s->ui.coords.w);
    int scale = shot_zoom(monitor);
    int d = SHOT_CELLS * scale;
    int x = lens.left + (lens.right - lens.left - d)/2 + d/2, y = lens.top + d/2;
    CHECK(GetPixel(dc, s->pointer.x, s->pointer.y) == RGB(0, 0, 0));
    CHECK(GetPixel(dc, x, y) == RGB(39, 60, 171));
    CHECK(GetPixel(dc, x + scale, y - scale) == RGB(193, 50, 100));
    CHECK(GetPixel(dc, x + scale/2, y) == RGB(255, 255, 255));
    CHECK(s->original.pixels[pos] == 0x273cab);
    s->pointer = (POINT){0, 0};
    shot_loupe_pixels(s, scale);
    CHECK(s->lens_pixels[SHOT_CELLS * scale + 1] == s->ui.palette.deep);
    shot_free(s);
    return 0;
}

static int check_motion_frame(HWND hwnd, LPARAM point, bool dragging) {
    SendMessageW(hwnd, WM_MOUSEMOVE, dragging ? MK_LBUTTON : 0, point);
    Screenshot *s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    CHECK(s && s->help == SHOT_QUIET && s->dragging == dragging);
    RECT monitor = shot_monitor(s);
    int u = s->ui.unit;
    ShotReadout layout = shot_measure_readout(s->frame.dc, s, shot_selection(s));
    RECT box = shot_loupe_bounds(s->pointer, monitor, (RECT){0}, shot_selection(s), u, layout.width);
    CHECK(!IsRectEmpty(&box));
    int scale = shot_zoom(monitor), d = SHOT_CELLS * scale;
    int center = box.left + (box.right - box.left - d)/2 + d/2;
    rim = (POINT){center + scale/2, box.top + d/2};
    caption = (POINT){center, box.bottom - 2};
    presents = 0;
    complete = false;
    check_frame = true;
    UpdateWindow(hwnd);
    check_frame = false;
    CHECK(presents == 1 && complete);
    return 0;
}

// Any old crosshair, lens or selection pixels left by a partial repaint
// will differ from a fresh render of the very same state.
static int check_clean_frame(HWND hwnd) {
    Screenshot *s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    size_t bytes = (size_t)s->w * s->h * sizeof(uint32_t);
    void *partial = malloc(bytes);
    CHECK(partial && GdiFlush());
    memcpy(partial, s->frame.pixels, bytes);
    shot_compose(s, NULL);
    CHECK(GdiFlush());
    bool identical = !memcmp(partial, s->frame.pixels, bytes);
    free(partial);
    CHECK(identical);
    return 0;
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
    CHECK(capture(0));
    HWND hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    Screenshot *s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    CHECK(s->help == SHOT_HINT);
    SendMessageW(hwnd, WM_TIMER, SHOT_HINT_TIMER, 0);
    CHECK(s->help == SHOT_QUIET);
    SendMessageW(hwnd, WM_KEYDOWN, VK_F1, 0);
    SendMessageW(hwnd, WM_KEYDOWN, VK_F1, 1L << 30);
    SendMessageW(hwnd, WM_TIMER, SHOT_HINT_TIMER, 0);
    CHECK(s->help == SHOT_SHORTCUTS && !copied);
    UpdateWindow(hwnd);
    SendMessageW(hwnd, WM_KEYDOWN, VK_F1, 0);
    CHECK(s->help == SHOT_QUIET);
    RECT target;
    CHECK(GetWindowRect(button, &target));
    OffsetRect(&target, -s->x, -s->y);
    LPARAM point = MAKELPARAM(target.left + 10, target.top + 10);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, point);
    CHECK(s->path.window == panel && s->path.count == 3);
    RECT r = shot_selection(s);
    CHECK(EqualRect(&r, &target));
    UpdateWindow(hwnd);
    for (int i = 1; i <= 16; ++i) CHECK(!check_motion_frame(hwnd, point + i, false));
    CHECK(!check_clean_frame(hwnd));
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, point);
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
    CHECK(capture(0));
    hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    SendMessageW(hwnd, WM_KEYDOWN, VK_F1, 0);
    SendMessageW(hwnd, WM_LBUTTONDOWN, 0, point);
    CHECK(!check_motion_frame(hwnd, MAKELPARAM(target.left + 50, target.top + 30), true));
    CHECK(((Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA))->help == SHOT_QUIET);
    CHECK(!check_motion_frame(hwnd, MAKELPARAM(target.left + 520, target.top + 350), true));
    CHECK(!check_motion_frame(hwnd, MAKELPARAM(target.left + 485, target.top + 340), true));
    CHECK(!check_clean_frame(hwnd));
    CHECK(!check_motion_frame(hwnd, MAKELPARAM(target.left - 30, target.top - 60), true));
    CHECK(!check_clean_frame(hwnd));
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
    CHECK(!test_style());
    CHECK(!test_loupe());
    CHECK(!test_window_selection());

    CHECK(capture(0));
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

    CHECK(capture(0));
    hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    SendMessageW(hwnd, WM_LBUTTONDOWN, 0, MAKELPARAM(10, 10));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(10, 10));
    CHECK(IsWindow(hwnd) && !shot_result.kind);
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(!IsWindow(hwnd) && !copied && shot_poll(meta, NULL, 0) == 0 && meta[0] == PP_EV_SHOT_CANCELLED);

    CHECK(capture(0));
    hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    RECT monitor = shot_monitor((Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    SendMessageW(hwnd, WM_KEYDOWN, VK_SPACE, 0);
    CHECK(copied && shot_poll(meta, preview, sizeof(preview)) > 0 && meta[0] == PP_EV_SCREENSHOT);
    CHECK(meta[1] == (unsigned)(monitor.right - monitor.left) && meta[2] == (unsigned)(monitor.bottom - monitor.top));
    copied = GlobalFree(copied);

    CHECK(capture(1) && copied && shot_poll(meta, preview, sizeof(preview)) > 0);
    CHECK(meta[0] == PP_EV_SCREENSHOT && meta[1] == (unsigned)GetSystemMetrics(SM_CXVIRTUALSCREEN));
    CHECK(meta[2] == (unsigned)GetSystemMetrics(SM_CYVIRTUALSCREEN) && meta[3] <= SHOT_PREVIEW && meta[4] <= SHOT_PREVIEW);
    copied = GlobalFree(copied);
    CHECK(capture(0));
    hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    CHECK(copied && shot_poll(meta, preview, sizeof(preview)) > 0 && meta[0] == PP_EV_SCREENSHOT);
    CHECK(meta[1] == (unsigned)GetSystemMetrics(SM_CXVIRTUALSCREEN) && meta[2] == (unsigned)GetSystemMetrics(SM_CYVIRTUALSCREEN));
    copied = GlobalFree(copied);
    busy = true;
    CHECK(capture(1) && !copied && shot_poll(meta, NULL, 0) == 0 && meta[0] == PP_EV_SHOT_FAILED);
    puts("Screenshot loupe, guides, window targeting, DIB, thumbnail, cancel and clipboard tests passed");
    return 0;
}
