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
static wchar_t test_ini[MAX_PATH];
static HDC paint_dc;
static unsigned presents;
static POINT rim, caption;
static bool check_frame, complete, cancel_in_paint;
static COLORREF sample_color = CLR_INVALID;
static unsigned live_reads, frozen_reads;
static POINT physical_pointer;
static bool physical_pointer_ready;

static BOOL test_cursor_position(POINT *point) {
    if (!physical_pointer_ready) return FALSE;
    *point = physical_pointer;
    return TRUE;
}
#define GetPhysicalCursorPos test_cursor_position

static HDC test_begin_paint(HWND hwnd, PAINTSTRUCT *ps) {
    paint_dc = BeginPaint(hwnd, ps);
    if (cancel_in_paint) {
        cancel_in_paint = false;
        SendMessageW(hwnd, WM_CANCELMODE, 0, 0);
    }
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
    if (w == 1 && h == 1 && sample_color != CLR_INVALID) {
        ++live_reads;
        return SetPixelV(dst, x, y, sample_color);
    }
    ++frozen_reads;
    RECT area = {x,y,x+w,y+h};
    return PatBlt(dst, x, y, w, h, BLACKNESS) &&
        (!PtInRect(&area, (POINT){8,9}) || SetPixelV(dst, 8, 9, RGB(11, 22, 33))) &&
        (!PtInRect(&area, (POINT){10,10}) || SetPixelV(dst, 10, 10, RGB(44, 55, 66)));
}
#define BeginPaint test_begin_paint
#define BitBlt synthetic_blit
#define OpenClipboard(hwnd) ((hwnd) != NULL && !busy)
#define EmptyClipboard() (copied == NULL)
#define SetClipboardData(fmt, data) ((fmt) == CF_DIB ? (copied = (data)) : NULL)
#define CloseClipboard() ((void)0)
// Two synthetic physical displays with independent sizes and a raised left origin.
static bool fake_monitors;
static HMONITOR test_monitor_from_point(POINT pt, DWORD flags) {
    if (!fake_monitors) return MonitorFromPoint(pt, flags);
    return (HMONITOR)(uintptr_t)(pt.x < 0 ? 1 : 2);
}
static BOOL test_monitor_info(HMONITOR monitor, MONITORINFO *info) {
    if (!fake_monitors) return GetMonitorInfoW(monitor, info);
    info->rcMonitor = (uintptr_t)monitor == 1 ? (RECT){-1920,-200,0,880} : (RECT){0,0,2560,1440};
    info->rcWork = info->rcMonitor;
    info->rcWork.bottom -= 48;
    return TRUE;
}
#define MonitorFromPoint test_monitor_from_point
#define GetMonitorInfoW test_monitor_info
static bool test_ctrl, test_shift;
static SHORT test_key_state(int vk) {
    return (vk==VK_CONTROL && test_ctrl) || (vk==VK_SHIFT && test_shift) ? (SHORT)0x8000 : 0;
}
#define GetKeyState test_key_state
#define PP_SHOT_TEST
static PpLang test_lang = PP_LANG_EN;
PpLang pp_ui_lang(void) { return test_lang; }
#include "../native/screenshot.h"

#include "NativeTheme.h"
static uint8_t font_path[4096], test_icon[48*48*4];
static size_t font_len;
static int capture(int desktop) {
    return pp_win_screenshot(desktop, theme, ARRAYSIZE(theme), test_icon, sizeof(test_icon), font_path, font_len);
}

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Screenshot test failed at %d: %s\n", __LINE__, #x); return 1; } } while (0)

static void toggle_lens(HWND hwnd, const Screenshot *s) {
    test_ctrl = s->mark.buttons != NULL;
    SendMessageW(hwnd, WM_KEYDOWN, 'L', 0);
    test_ctrl = false;
}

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
        CHECK(!ui.tile.image.dc && ui.glyph[24*48+24] == 255);
        BloodPaint tile = {0};
        shot_ui_tile(&tile, &ui, 0, 0);
        CHECK(tile.count == 3 && tile.items[2].mask == ui.glyph && tile.items[2].a == 48);
        CHECK((uint32_t)tile.items[2].color == ui.palette.glyph);
        bp_finish(&tile, NULL);
        CHECK(!ui.hint.image.dc && !ui.shortcuts.image.dc && !ui.coords.image.dc);
        CHECK(!ui.keycap.image.dc && !ui.micro.image.dc);
        CHECK(shot_prepare_card(&ui.hint, &ui));
        HDC dc = ui.hint.image.dc;
        CHECK(shot_prepare_card(&ui.hint, &ui) && ui.hint.image.dc == dc);
        HGDIOBJ old = SelectObject(dc, ui.title);
        wchar_t face[64];
        CHECK(GetTextFaceW(dc, ARRAYSIZE(face), face) && !wcscmp(face, L"Google Sans SemiBold"));
        SelectObject(dc, ui.body);
        CHECK(shot_width(dc, tr_capture_overlay_click_window_or_screen_or_drag(test_lang)) <= ui.hint.w - 23*ui.unit);
        CHECK(shot_width(dc, tr_capture_overlay_shortcuts(test_lang)) <= 8*ui.unit);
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
    int diameter = SHOT_CELLS * shot_zoom(monitor);
    POINT corners[] = {{1920, 360}, {4479, 360}, {1920, 1799}, {4479, 1799}};
    for (unsigned i = 0; i < ARRAYSIZE(corners); ++i) {
        RECT lens = shot_loupe_bounds(corners[i], monitor, empty, empty, 10, 170, diameter), clipped;
        CHECK(IntersectRect(&clipped, &monitor, &lens) && EqualRect(&clipped, &lens));
        CHECK(!PtInRect(&lens, corners[i]));
        CHECK(lens.right - lens.left == SHOT_CELLS * shot_zoom(monitor));
        RECT card = shot_loupe_bounds(corners[i], monitor, empty, empty, 10, 170, 0);
        CHECK(IntersectRect(&clipped, &monitor, &card) && EqualRect(&clipped, &card));
        CHECK(card.right - card.left == 170 && card.bottom - card.top == 40);
        CHECK(!PtInRect(&card, corners[i]));
    }
    RECT button = {1920, 360, 2140, 420}, overlap;
    RECT lens = shot_loupe_bounds(corners[0], monitor, empty, button, 10, 240, diameter);
    CHECK(!IsRectEmpty(&lens) && !IntersectRect(&overlap, &lens, &button));
    // Both columns would be too narrow for a full readout at high DPI.
    RECT narrow = {0, 0, 600, 1080};
    POINT center = {300, 540};
    lens = shot_loupe_bounds(center, narrow, empty, narrow, 16, 384, SHOT_CELLS * shot_zoom(narrow));
    CHECK(!IsRectEmpty(&lens) && !PtInRect(&lens, center));
    CHECK(lens.left >= 0 && lens.right <= narrow.right);

    // Render the guides and lens into an offscreen DIB. The test pattern is
    // asymmetric so mirroring, sampling a neighbor or reading the overlay fails.
    Screenshot *s = calloc(1, sizeof(*s));
    CHECK(s);
    s->w = 960; s->h = 720; s->x = -960; s->y = -100;
    s->pointer = (POINT){250, 180};
    CHECK(shot_surface(&s->original, NULL, s->w, s->h));
    CHECK(shot_surface(&s->frame, NULL, s->w, s->h));
    memcpy(&s->ui.palette, theme, sizeof(theme));
    CHECK(shot_init_style(&s->ui, 96, NULL, 0, NULL, 0));
    shot_init_loupe(s);
    CHECK(s->guides && s->lens_pixels);
    int pos = s->pointer.y * s->w + s->pointer.x;
    s->original.pixels[pos] = 0x273cab;
    s->original.pixels[pos - s->w + 1] = 0xc13264;
    HDC dc = s->frame.dc;
    SelectObject(dc, GetStockObject(DC_PEN));
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SetBkMode(dc, TRANSPARENT);
    shot_guides(dc, s);
    bool row = false, column = false;
    for (int i = 0; i < 40; ++i) {
        if (GetPixel(dc, i, s->pointer.y) == native_color(s->ui.palette.accent)) row = true;
        if (GetPixel(dc, s->pointer.x, i) == native_color(s->ui.palette.accent)) column = true;
    }
    CHECK(row && column);
    monitor = (RECT){0, 0, s->w, s->h};
    int scale = shot_zoom(monitor);
    int d = SHOT_CELLS * scale;
    shot_readout(dc, s, monitor, empty, empty, 8);
    lens = shot_loupe_bounds(s->pointer, monitor, empty, empty, 8, s->ui.coords.w, d);
    int x = lens.left + (lens.right - lens.left - d)/2 + d/2, y = lens.top + d/2;
    CHECK(GetPixel(dc, s->pointer.x, s->pointer.y) == RGB(0, 0, 0));
    CHECK(GetPixel(dc, x, y) == RGB(39, 60, 171));
    CHECK(GetPixel(dc, x + scale, y - scale) == RGB(193, 50, 100));
    CHECK(GetPixel(dc, x + scale/2, y) == RGB(255, 255, 255));
    CHECK(s->original.pixels[pos] == 0x273cab);
    CHECK(PatBlt(dc, 0, 0, s->w, s->h, BLACKNESS));
    s->hide_lens = true;
    shot_readout(dc, s, monitor, empty, empty, 8);
    RECT coords = shot_loupe_bounds(s->pointer, monitor, empty, empty, 8, s->ui.coords.w, 0);
    CHECK(GetPixel(dc, coords.left + s->ui.coords.w/2, coords.bottom - 2) == native_color(s->ui.palette.floating));
    CHECK(GetPixel(dc, x, y) == RGB(0, 0, 0));
    s->pointer = (POINT){0, 0};
    shot_loupe_pixels(s, scale);
    CHECK(s->lens_pixels[SHOT_CELLS * scale + 1] == s->ui.palette.deep);
    shot_free(s);
    return 0;
}

// Reference compositor retained only for synthetic DIB comparisons.
static void old_backdrop(Screenshot *s, ShotSurface shaded, HDC dc, HRGN dirty, RECT r) {
    SelectClipRgn(dc, dirty);
    if (!IsRectEmpty(&r)) {
        BitBlt(dc, r.left, r.top, r.right-r.left, r.bottom-r.top, s->original.dc, r.left, r.top, SRCCOPY);
        ExcludeClipRect(dc, r.left, r.top, r.right, r.bottom);
    }
    BitBlt(dc, 0, 0, s->w, s->h, shaded.dc, 0, 0, SRCCOPY);
    SelectClipRgn(dc, NULL);
}

static int check_backdrop(void) {
    Screenshot *s = calloc(1, sizeof(*s));
    CHECK(s);
    s->w = 2308; s->h = 137; s->x = -1920; s->y = -200;
    ShotSurface shaded = {0}, expected = {0};
    CHECK(shot_surface(&s->original, NULL, s->w, s->h));
    CHECK(shot_surface(&s->frame, NULL, s->w, s->h));
    CHECK(shot_surface(&shaded, NULL, s->w, s->h));
    CHECK(shot_surface(&expected, NULL, s->w, s->h));
    for (int i = 0; i < s->w*s->h; ++i) {
        uint32_t p = s->original.pixels[i] = i * 2654435761u;
        shaded.pixels[i] = ((p >> 1) & 0x007f7f7fu) + 0x00050912u;
    }
    HRGN clips[] = {NULL, CreateRectRgn(0,0,0,0), CreateRectRgn(-5,3,310,92),
                    CreateRectRgn(0,8,303,10), CreateRectRgn(0,0,0,0)};
    HRGN strip = CreateRectRgn(2,-9,5,130);
    CHECK(CombineRgn(clips[3], clips[3], strip, RGN_OR) == COMPLEXREGION);
    for (int x = 0; x < s->w; x += 23) {
        CHECK(SetRectRgn(strip, x, 0, x+1, s->h));
        CHECK(CombineRgn(clips[4], clips[4], strip, RGN_OR) != ERROR);
    }
    RECT selections[] = {{0}, {1,3,302,101}, {-5,-3,23,50}, {301,100,310,120},
                         {0,0,2308,137}, {19,12,3,2}, {7,3,7,4}, {2301,133,2310,145}};
    s->anchor = (POINT){150,51};
    for (size_t j = 0; j < ARRAYSIZE(clips); ++j) {
        for (size_t i = 0; i < ARRAYSIZE(selections) + 12; ++i) {
            s->pointer = (POINT){(int)i*19 % s->w, (int)i*13 % s->h};
            s->mode = 1;
            s->dragging = i >= ARRAYSIZE(selections) + 4;
            RECT r = i < ARRAYSIZE(selections) ? selections[i] : shot_selection(s);
            CHECK(PatBlt(expected.dc, 0, 0, s->w, s->h, WHITENESS));
            CHECK(PatBlt(s->frame.dc, 0, 0, s->w, s->h, WHITENESS));
            old_backdrop(s, shaded, expected.dc, clips[j], r);
            CHECK(shot_backdrop(s, clips[j], r) == clips[j]);
            CHECK(!memcmp(expected.pixels, s->frame.pixels, (size_t)s->w*s->h*4));
        }
        if (clips[j]) DeleteObject(clips[j]);
    }
    DeleteObject(strip);
    shot_release_surface(&expected);
    shot_release_surface(&shaded);
    shot_free(s);
    return 0;
}

static int check_prefill(void) {
    Screenshot *s = calloc(1, sizeof(*s));
    CHECK(s);
    s->fixed = true;
    s->w = 2361;
    s->h = 1093; // unaligned rows and a partial final band
    CHECK(shot_surface(&s->original, NULL, s->w, s->h));
    CHECK(shot_surface(&s->frame, NULL, s->w, s->h));
    s->region = (RECT){47, 91, 2217, 1060};
    for (int i = 0; i < s->w*s->h; ++i) s->original.pixels[i] = i * 2654435761u;
    shot_start_prefill(s);
    if (GetActiveProcessorCount(ALL_PROCESSOR_GROUPS) > 1) {
        CHECK(shot_finish_prefill(s, &s->region));
        for (int y = 0; y < s->h; ++y) for (int x = 0; x < s->w; ++x) {
            int i = y*s->w + x;
            uint32_t px = s->original.pixels[i];
            if (x < 47 || x >= 2217 || y < 91 || y >= 1060)
                px = ((px >> 1) & 0x007f7f7fu) + 0x00050912u;
            CHECK(s->frame.pixels[i] == px);
        }
        // A new target can arrive between ShowWindow and the first paint.
        shot_start_prefill(s);
        s->region = (RECT){0};
        CHECK(!shot_finish_prefill(s, &s->region) && !s->prefill);
        memset(s->frame.pixels, 0, (size_t)s->w*s->h*4);
        shot_backdrop(s, NULL, s->region);
        for (int i = 0; i < s->w*s->h; ++i)
            CHECK(s->frame.pixels[i] == ((s->original.pixels[i] >> 1) & 0x007f7f7fu) + 0x00050912u);
        shot_start_prefill(s); // close without ever painting
    } else CHECK(!s->prefill);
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
    int scale = shot_zoom(monitor), d = SHOT_CELLS * scale;
    RECT box = shot_loupe_bounds(s->pointer, monitor, (RECT){0}, shot_selection(s), u, layout.width, d);
    CHECK(!IsRectEmpty(&box));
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

// Exercise the real compose path, including clearing the old lens on L.
static int check_readout_toggle(HWND hwnd) {
    Screenshot *s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    CHECK(!s->hide_lens && s->help == SHOT_QUIET);
    toggle_lens(hwnd,s);
    UpdateWindow(hwnd);
    CHECK(s->hide_lens && !check_clean_frame(hwnd));
    RECT target = shot_selection(s);
    CHECK(!IsRectEmpty(&target));
    int u = s->ui.unit;
    ShotReadout layout = shot_measure_readout(s->frame.dc, s, target);
    RECT card = shot_loupe_bounds(s->pointer, shot_monitor(s), (RECT){0}, target, u, layout.width, 0);
    CHECK(card.bottom - card.top == 7*u && card.right - card.left == layout.width);
    CHECK(GetPixel(s->frame.dc, card.left + layout.width/2, card.bottom - 2) == native_color(s->ui.palette.floating));
    CHECK(GetPixel(s->frame.dc, rim.x, rim.y) != RGB(255, 255, 255));
    toggle_lens(hwnd,s);
    UpdateWindow(hwnd);
    CHECK(!s->hide_lens && GetPixel(s->frame.dc, rim.x, rim.y) == RGB(255, 255, 255));
    return 0;
}

static int test_window_selection(bool targets_only) {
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
    // Hover and click over a nested button select its top-level window only.
    CHECK(capture(0));
    HWND hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    Screenshot *s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    CHECK(!s->auto_detect && !s->probe && s->windows.count);
    RECT target;
    CHECK(GetWindowRect(button, &target));
    OffsetRect(&target, -s->x, -s->y);
    LPARAM point = MAKELPARAM(target.left + 10, target.top + 10);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, point);
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
    RECT r = shot_selection(s);
    CHECK(r.left == 100 - s->x && r.top == 110 - s->y);
    CHECK(r.right - r.left == 480 && r.bottom - r.top == 320);
    CHECK(!s->path.count && !s->probe_queued);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, point);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, point);
    CHECK(copied && shot_result.width == 480 && shot_result.height == 320);
    copied = GlobalFree(copied);
    uint64_t meta[5];
    uint8_t preview[SHOT_PREVIEW * SHOT_PREVIEW * 4];
    CHECK(shot_poll(meta, preview, sizeof(preview)) > 0);

    if (targets_only) {
        // Capture and edit uses the same selector with mode 5.
        CHECK(capture(0));
        hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
        CHECK(hwnd);
        s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        SendMessageW(hwnd, WM_MOUSEMOVE, 0, point);
        r = shot_selection(s);
        CHECK(r.right - r.left == 480);
        LPARAM desktop_point = MAKELPARAM(20 - s->x, 20 - s->y);
        SendMessageW(hwnd, WM_MOUSEMOVE, 0, desktop_point);
        RECT monitor = shot_monitor(s);
        r = shot_selection(s);
        CHECK(EqualRect(&r, &monitor) && !wcscmp(shot_label(s), L"Monitor"));
        test_lang = PP_LANG_RU;
        CHECK(!wcscmp(shot_label(s), L"Монитор"));
        test_lang = PP_LANG_EN;
        SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, desktop_point);
        SendMessageW(hwnd, WM_LBUTTONUP, 0, desktop_point);
        CHECK(copied && shot_poll(meta, preview, sizeof(preview)) > 0);
        CHECK(meta[1] == (unsigned)(monitor.right-monitor.left) && meta[2] == (unsigned)(monitor.bottom-monitor.top));
        copied = GlobalFree(copied);
        shot_mode = 5;
        CHECK(capture(0));
        hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
        CHECK(hwnd);
        s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        SendMessageW(hwnd, WM_MOUSEMOVE, 0, point);
        r = shot_selection(s);
        CHECK(r.right - r.left == 480 && r.bottom - r.top == 320 && !s->probe);
        SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, point);
        SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(target.left + 50, target.top + 30));
        r = shot_selection(s);
        CHECK(s->dragging && r.right - r.left == 40 && r.bottom - r.top == 20);
        SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
        DestroyWindow(panel);
        Screenshot left = {.x = -1920, .y = -200, .w = 4480, .h = 1640, .pointer = {30, 50}};
        left.windows.count = 1;
        left.windows.items[0].window = (HWND)1;
        left.windows.items[0].rect = (RECT){-2000, -180, -1000, 600};
        r = shot_selection(&left);
        CHECK(r.left == 0 && r.top == 20 && r.right == 920 && r.bottom == 800);
        fake_monitors = true;
        left.windows.count = 0;
        r = shot_selection(&left);
        CHECK(!r.left && !r.top && r.right == 1920 && r.bottom == 1080);
        left.pointer = (POINT){2000, 1600};
        left.mode = 5;
        r = shot_selection(&left);
        CHECK(r.left == 1920 && r.top == 200 && r.right == 4480 && r.bottom == 1640);
        left.mode = 3;
        r = shot_selection(&left);
        CHECK(IsRectEmpty(&r));
        fake_monitors = false;
        puts("Window and monitor hover, click, edit, drag and negative origins passed");
        return 0;
    }

    // Explicit opt-in enables native control and UIA targeting.
    wchar_t temp[MAX_PATH];
    CHECK(GetTempPathW(ARRAYSIZE(temp), temp) && GetTempFileNameW(temp, L"pic", 0, test_ini));
    CHECK(WritePrivateProfileStringW(L"Capture", L"AutoDetect", L"1", test_ini));
    CHECK(capture(0));
    hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    CHECK(s->auto_detect && s->probe);
    CHECK(s->help == (s->mark.buttons ? SHOT_QUIET : SHOT_HINT));
    SendMessageW(hwnd, WM_TIMER, SHOT_HINT_TIMER, 0);
    CHECK(s->help == SHOT_QUIET);
    SendMessageW(hwnd, WM_KEYDOWN, VK_F1, 0);
    SendMessageW(hwnd, WM_KEYDOWN, VK_F1, 1L << 30);
    SendMessageW(hwnd, WM_TIMER, SHOT_HINT_TIMER, 0);
    CHECK(s->help == SHOT_SHORTCUTS && !copied);
    UpdateWindow(hwnd);
    SendMessageW(hwnd, WM_KEYDOWN, VK_F1, 0);
    CHECK(s->help == SHOT_QUIET);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, point);
    CHECK(s->path.window == panel && s->path.count == 3);
    r = shot_selection(s);
    CHECK(EqualRect(&r, &target));
    UpdateWindow(hwnd);
    for (int i = 1; i <= 16; ++i) CHECK(!check_motion_frame(hwnd, point + i, false));
    CHECK(!check_readout_toggle(hwnd));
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
    CHECK(shot_poll(meta, preview, sizeof(preview)) > 0);
    CHECK(WritePrivateProfileStringW(L"Capture", L"AutoDetect", L"0", test_ini));
    CHECK(capture(0));
    hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    CHECK(!s->auto_detect && !s->probe && s->windows.count);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, point);
    r = shot_selection(s);
    CHECK(r.right - r.left == 480 && r.bottom - r.top == 320);
    CHECK(DeleteFileW(test_ini));
    test_ini[0] = 0;
    SendMessageW(hwnd, WM_KEYDOWN, VK_F1, 0);
    SendMessageW(hwnd, WM_LBUTTONDOWN, 0, point);
    CHECK(!check_motion_frame(hwnd, MAKELPARAM(target.left + 50, target.top + 30), true));
    CHECK(((Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA))->help == SHOT_QUIET);
    CHECK(!check_motion_frame(hwnd, MAKELPARAM(target.left + 520, target.top + 350), true));
    CHECK(!check_motion_frame(hwnd, MAKELPARAM(target.left + 485, target.top + 340), true));
    CHECK(!check_readout_toggle(hwnd));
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

static int test_precision(void) {
    RECT r={30,40,140,100};
    CHECK(shot_grip(r,(POINT){30,40},5)==(SHOT_LEFT|SHOT_TOP));
    CHECK(shot_grip(r,(POINT){85,82},5)==SHOT_MOVE);
    CHECK(shot_grip(r,(POINT){2,40},5)==0);
    RECT moved=shot_move(r,SHOT_MOVE,-80,90,500,150);
    CHECK(moved.left==0 && moved.top==90 && moved.right==110 && moved.bottom==150);
    RECT tiny=shot_move(r,SHOT_BOTTOM|SHOT_RIGHT,-300,-400,500,150);
    CHECK(tiny.right==31 && tiny.bottom==41);
    CHECK(capture(0));
    HWND hwnd=FindWindowW(L"PicarinaScreenshot",NULL);
    CHECK(hwnd);
    Screenshot *s=(Screenshot *)GetWindowLongPtrW(hwnd,GWLP_USERDATA);
    SendMessageW(hwnd,WM_KEYDOWN,VK_F2,0);
    CHECK(s->adjust);
    toggle_lens(hwnd,s);
    CHECK(s->hide_lens);
    SendMessageW(hwnd,WM_MOUSEMOVE,0,MAKELPARAM(80,80));
    SendMessageW(hwnd,WM_KEYDOWN,'Z',0);
    CHECK(s->zoomed && shot_point(s,(POINT){100,140}).x==82);
    CHECK(shot_point(s,(POINT){79,140}).x==79);
    CHECK(shot_point(s,(POINT){69,140}).x==78);
    UpdateWindow(hwnd);
    SendMessageW(hwnd,WM_KEYUP,'Z',0);
    CHECK(!s->zoomed);
    SendMessageW(hwnd,WM_KEYDOWN,VK_CONTROL,0);
    SendMessageW(hwnd,WM_MOUSEMOVE,MK_CONTROL,MAKELPARAM(120,100));
    CHECK(s->precise && s->pointer.x==90 && s->pointer.y==85);
    SendMessageW(hwnd,WM_KEYUP,VK_CONTROL,0);
    CHECK(!s->precise);
    SendMessageW(hwnd,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(20,40));
    SendMessageW(hwnd,WM_MOUSEMOVE,MK_LBUTTON|MK_SHIFT,MAKELPARAM(100,80));
    SendMessageW(hwnd,WM_LBUTTONUP,MK_SHIFT,MAKELPARAM(100,80));
    CHECK(s->fixed && s->region.right==60 && s->region.bottom==80 && !copied);
    SendMessageW(hwnd,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(39,60));
    SendMessageW(hwnd,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(55,70));
    SendMessageW(hwnd,WM_LBUTTONUP,0,MAKELPARAM(55,70));
    CHECK(s->fixed && s->region.left==36 && s->region.top==50 && !copied);
    SendMessageW(hwnd,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(76,90));
    SendMessageW(hwnd,WM_LBUTTONUP,0,MAKELPARAM(96,120));
    CHECK(s->fixed && s->region.right==96 && s->region.bottom==120);
    SendMessageW(hwnd,WM_KEYDOWN,VK_RETURN,0);
    CHECK(copied && !IsWindow(hwnd) && shot_result.width==60 && shot_result.height==70);
    copied=GlobalFree(copied);
    uint64_t meta[5]={0}; uint8_t preview[SHOT_PREVIEW*SHOT_PREVIEW*4];
    CHECK(shot_poll(meta,preview,sizeof(preview))>0 && pp_win_shot_card(1,0));
    CHECK(shot_cards->id==1 && shot_cards->w==60 && shot_cards->h==70);
    CHECK(capture(0));
    hwnd=FindWindowW(L"PicarinaScreenshot",NULL);
    SendMessageW(hwnd,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(8,9));
    SendMessageW(hwnd,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(18,19));
    SendMessageW(hwnd,WM_LBUTTONUP,0,MAKELPARAM(18,19));
    CHECK(copied && pp_win_shot_card(2,0) && shot_cards->next->id==1);
    CHECK((shot_cards->pixels[0]&0xffffff)==0x0b1621);
    CHECK(!pp_win_shot_card(2,4)); // Opening More actions must not launch the Studio chooser.
    CHECK(shot_poll(meta,preview,sizeof(preview))>0 && pp_win_shot_card(1,5));
    CHECK(shot_card_bytes==400 && !pp_win_shot_card(1,5) && pp_win_shot_card(2,5));
    CHECK(shot_card_bytes==0);
    copied=GlobalFree(copied);

    HANDLE input;
    CHECK(CreatePipe(&input,&shot_pipe,NULL,4096));
    shot_mode=1;
    CHECK(capture(0));
    hwnd=FindWindowW(L"PicarinaScreenshot",NULL);
    SendMessageW(hwnd,WM_MOUSEMOVE,0,MAKELPARAM(8,9));
    SendMessageW(hwnd,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(8,9));
    SendMessageW(hwnd,WM_LBUTTONUP,0,MAKELPARAM(8,9));
    CHECK(!copied && shot_sent && !IsWindow(hwnd));
    CloseHandle(shot_pipe); shot_pipe=NULL; shot_mode=0;
    int32_t fields[6]={0}; DWORD got;
    CHECK(ReadFile(input,fields,sizeof(fields),&got,NULL) && got==sizeof(fields));
    CHECK(fields[2]==1 && fields[3]==1 && fields[4]==SHOT_COLOR && (fields[5]&0xffffff)==0x0b1621);
    CloseHandle(input);
    CHECK(shot_poll(meta,NULL,0)==0 && meta[0]==PP_EV_SHOT_CANCELLED);
    return 0;
}

static int test_tool_commands(void) {
    static const ShotTool expected[] = {
        {1, 5, L"capture-edit"}, {13, 0, L"quick"}, {14, 0, L"capture-save"},
        {15, 8, L"capture-pin"}, {16, 6, L"ocr"}, {17, 7, L"qr"},
        {18, 1, L"color"}, {60, 0, L"area"}
    };
    Screenshot selector = {0};
    CHECK(!wcscmp(shot_command(&selector, true), L"area"));
    CHECK(!wcscmp(shot_command(&selector, false), L"desktop"));
    for (size_t i = 0; i < ARRAYSIZE(expected); ++i) {
        selector.tool = shot_tool(expected[i].task);
        CHECK(selector.tool && selector.tool->mode == expected[i].mode);
        CHECK(!wcscmp(shot_command(&selector, true), expected[i].command));
        selector.action = SHOT_TEXT_COLOR;
        CHECK(!wcscmp(shot_command(&selector, true), L"text-color"));
        selector.action = SHOT_NORMAL;
        CHECK(!wcscmp(shot_command(&selector, true), expected[i].command));
    }
    fake_monitors = true;
    selector.pointer = (POINT){30, 50};
    RECT monitor = shot_monitor(&selector);
    CHECK(!IsRectEmpty(&monitor));
    for (int mode = 6; mode <= 8; ++mode) {
        selector.mode = mode;
        RECT selected = shot_selection(&selector);
        CHECK(EqualRect(&selected, &monitor));
    }
    fake_monitors = false;
    selector.tool = shot_tool(16);
    selector.mode = selector.tool->mode;
    selector.ui.lang = PP_LANG_EN;
    CHECK(!wcscmp(shot_hint_title(&selector), tr_capture_overlay_recognize_text(PP_LANG_EN)));
    selector.action = SHOT_QR;
    CHECK(!wcscmp(shot_command(&selector, true), L"qr"));
    CHECK(!wcscmp(shot_hint_title(&selector), tr_capture_overlay_scan_qr_code(PP_LANG_EN)));
    selector.action = SHOT_NORMAL;
    selector.mode = 0;
    selector.tool = shot_tool(13);
    CHECK(!wcscmp(shot_hint_title(&selector), tr_tray_task_13(PP_LANG_EN)));
    unsigned quick_stamp = shot_help_stamp(&selector);
    selector.tool = shot_tool(14);
    CHECK(shot_help_stamp(&selector) != quick_stamp);
    CHECK(!wcscmp(shot_hint_title(&selector), tr_tray_task_14(PP_LANG_EN)));
    selector.action = SHOT_ANNOTATE + 1;
    CHECK(!shot_command(&selector, true));
    CHECK(!shot_tool(0) && !shot_tool(11) && !shot_tool(12) && !shot_tool(19) && !shot_tool(61));
    CHECK(!shot_tool(1045) && !shot_tool(UINT32_MAX));
    CHECK(!shot_pipe);
    shot_pipe = INVALID_HANDLE_VALUE;
    CHECK(!pp_win_capture_tool(1, NULL, 0, NULL, 0, NULL, 0));
    CHECK(shot_pipe == INVALID_HANDLE_VALUE);
    shot_pipe = NULL;
    return 0;
}

static HWND start_picker(void) {
    return pp_win_capture_tool(18, theme, ARRAYSIZE(theme), test_icon, sizeof(test_icon),
                               font_path, font_len) ? shot_active : NULL;
}

// Exercise the real WM_TIMER pump without sending movement to the selector.
// A transparent desktop can deliver every WM_MOUSEMOVE to the window below.
static bool wait_for_picker(HWND hwnd, POINT expected) {
    ULONGLONG until = GetTickCount64() + 1000;
    while (GetTickCount64() < until) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_MOUSEMOVE) continue;
            DispatchMessageW(&msg);
            if (!IsWindow(hwnd)) return false;
            Screenshot *s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
            if (s->picker.sampled.x == expected.x && s->picker.sampled.y == expected.y)
                return true;
        }
        MsgWaitForMultipleObjects(0, NULL, FALSE, 20, QS_ALLINPUT);
    }
    return false;
}

// Inspect the actual private --grab reply without launching a clipboard worker.
static int picker_reply(HWND hwnd, WPARAM keys, LPARAM point, int x, int y, int w, int h, int action, int rgb) {
    HANDLE reader;
    CHECK(CreatePipe(&reader, &shot_pipe, NULL, 4096));
    shot_sent = false;
    SendMessageW(hwnd, WM_LBUTTONUP, keys, point);
    CloseHandle(shot_pipe);
    shot_pipe = NULL;
    CHECK(!shot_active && !IsWindow(hwnd) && !GetCapture() && shot_sent && !copied);
    int32_t data[512] = {0};
    DWORD n;
    CHECK(ReadFile(reader, data, sizeof(data), &n, NULL) && n == (5+w*h)*4u);
    CloseHandle(reader);
    CHECK(data[0] == x && data[1] == y && data[2] == w && data[3] == h && data[4] == action);
    CHECK((data[5]&0xffffff) == rgb);
    MSG quit;
    PeekMessageW(&quit, NULL, WM_QUIT, WM_QUIT, PM_REMOVE);
    uint64_t meta[5];
    CHECK(!shot_poll(meta, NULL, 0) && meta[0] == PP_EV_SHOT_CANCELLED);
    return 0;
}

static int test_screen_picker(void) {
    for (int side = 3*PICKER_CELLS; side <= 16*PICKER_CELLS; ++side) {
        for (int k = 0; k < side; ++k) {
            int cell = picker_index(k, side);
            CHECK(cell >= 0 && cell < PICKER_CELLS);
            CHECK(k >= picker_edge(cell, side) && k < picker_edge(cell+1, side));
        }
    }
    RECT monitor = {0,200,1920,1280}, clipped;
    POINT corners[] = {{0,200},{1919,200},{0,1279},{1919,1279}};
    for (int u = 6; u <= 19; ++u) for (int i = 0; i < 4; ++i) {
        RECT box = picker_card_bounds(corners[i], monitor, u);
        CHECK(IntersectRect(&clipped, &box, &monitor) && EqualRect(&clipped, &box));
        CHECK(!PtInRect(&box, corners[i]));
    }
    sample_color = RGB(125, 44, 12);
    live_reads = frozen_reads = 0;
    HWND hwnd = start_picker();
    CHECK(hwnd && !GetCapture() && (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED));
    Screenshot *s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    int ox = s->x, oy = s->y;
    CHECK(s->mode == 1 && !s->probe && !s->prefill && !s->lens_pixels && s->help == SHOT_QUIET);
    CHECK(s->picker.input.installed);
    CHECK(live_reads == 1 && !frozen_reads);
    physical_pointer_ready = true;
    POINT path[] = {{641, 180}, {184, 298}, {512, 88}, {320, 310}};
    for (unsigned i = 0; i < ARRAYSIZE(path); ++i) {
        physical_pointer = (POINT){ox+path[i].x, oy+path[i].y};
        CHECK(wait_for_picker(hwnd, path[i]));
        CHECK(!s->frame.pixels[(size_t)path[i].y*s->w+path[i].x]);
        CHECK(s->picker.card.stamp == 0x7d2c0c+1);
    }
    physical_pointer_ready = false;
    LPARAM at = MAKELPARAM(320, 310);
    int u = s->ui.unit;
    RECT card = picker_card_bounds(s->pointer, shot_monitor(s), u);
    size_t chip = (size_t)(card.top+3*u)*s->w + card.left+3*u;
    CHECK(s->frame.pixels[chip] == 0xff7d2c0c && !s->frame.pixels[310*s->w+320]);
    sample_color = RGB(1, 202, 255);
    SendMessageW(hwnd, WM_TIMER, PICKER_TIMER, 0);
    CHECK(s->frame.pixels[chip] == 0xff01caff && !frozen_reads);
    CHECK(picker_route_mouse(&s->picker.input, WM_LBUTTONDOWN, physical_pointer, 0, 0));
    MSG press;
    CHECK(PeekMessageW(&press, hwnd, WM_LBUTTONDOWN, WM_LBUTTONDOWN, PM_REMOVE));
    CHECK(press.lParam == at && press.wParam == MK_LBUTTON);
    DispatchMessageW(&press);
    sample_color = RGB(255, 0, 0);
    SendMessageW(hwnd, WM_TIMER, PICKER_TIMER, 0);
    CHECK(!picker_reply(hwnd, 0, at, ox+320, oy+310, 1, 1, SHOT_COLOR, 0x01caff));

    hwnd = start_picker();
    CHECK(hwnd);
    s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    ShotPicker *p = &s->picker;
    POINT wheel_at = {ox+8, oy+9};
    CHECK(!picker_route_mouse(&p->input, WM_MOUSEMOVE, wheel_at, 0, 0));
    CHECK(!picker_route_mouse(&p->input, WM_LBUTTONUP, wheel_at, 0, 0));
    CHECK(picker_route_mouse(&p->input, WM_MOUSEWHEEL, wheel_at, 60u<<16, 0));
    MSG wheel;
    CHECK(PeekMessageW(&wheel, hwnd, WM_MOUSEWHEEL, WM_MOUSEWHEEL, PM_REMOVE));
    DispatchMessageW(&wheel);
    CHECK(!p->level && !frozen_reads);
    LPARAM focus = MAKELPARAM(wheel_at.x, wheel_at.y);
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, 60), focus);
    CHECK(p->level == 1 && picker_pixel(s).x == 8 && picker_pixel(s).y == 9);
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, 3*WHEEL_DELTA), focus);
    p->zoom_start -= PICKER_ZOOM_MS;
    SendMessageW(hwnd, WM_TIMER, PICKER_TIMER, 0);
    CHECK(p->level == PICKER_LEVELS && frozen_reads == 1 && p->card.stamp == 0x0b1621+1);
    RECT grid = p->grid;
    int cell = p->target_side/PICKER_CELLS;
    CHECK(grid.right-grid.left == p->target_side);
    int x = grid.left + (10-p->origin.x)*cell, y = grid.top + (10-p->origin.y)*cell;
    at = MAKELPARAM(x+cell-1, y+cell-1);
    physical_pointer = (POINT){ox+x+cell-1, oy+y+cell-1};
    physical_pointer_ready = true;
    CHECK(wait_for_picker(hwnd, (POINT){x+cell-1,y+cell-1}));
    physical_pointer_ready = false;
    CHECK(EqualRect(&p->grid, &grid) && picker_pixel(s).x == 10 && picker_pixel(s).y == 10);
    CHECK(p->card.stamp == 0x2c3742+1 && s->frame.pixels[(y+1)*s->w+x+1] == 0xff2c3742);
    CHECK(s->frame.pixels[y*s->w+x] == 0xffffffff && frozen_reads == 1);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, at);
    CHECK(!picker_reply(hwnd, 0, at, ox+10, oy+10, 1, 1, SHOT_COLOR, 0x2c3742));

    hwnd = start_picker();
    CHECK(hwnd);
    s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    at = MAKELPARAM(8, 9);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, at);
    SendMessageW(hwnd, WM_KEYDOWN, 'Z', 0);
    CHECK(s->picker.level && s->picker.temporary);
    SendMessageW(hwnd, WM_KEYUP, 'Z', 0);
    CHECK(!s->picker.level && s->picker.card.stamp == 0xff0000+1);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, at);
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(11, 11));
    SendMessageW(hwnd, WM_TIMER, PICKER_TIMER, 0);
    CHECK(s->dragging && s->picker.card.stamp == 0x090c10+1);
    CHECK(!picker_reply(hwnd, 0, MAKELPARAM(11, 11), ox+8, oy+9, 3, 2, SHOT_COLOR, 0x0b1621));

    hwnd = start_picker();
    CHECK(hwnd);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON | MK_SHIFT, at);
    CHECK(!picker_reply(hwnd, MK_SHIFT, at, ox, oy+1, 17, 17, SHOT_TEXT_COLOR, 0));
    sample_color = CLR_INVALID;
    shot_sent = false;
    hwnd = start_picker();
    CHECK(hwnd);
    s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    CHECK(picker_route_mouse(&s->picker.input, WM_RBUTTONDOWN, physical_pointer, 0, 0));
    CHECK(picker_route_mouse(&s->picker.input, WM_RBUTTONUP, physical_pointer, 0, 0));
    MSG cancel;
    CHECK(PeekMessageW(&cancel, hwnd, WM_CANCELMODE, WM_CANCELMODE, PM_REMOVE));
    DispatchMessageW(&cancel);
    CHECK(!shot_active && !GetCapture() && !copied);
    uint64_t meta[5];
    CHECK(!shot_poll(meta, NULL, 0) && meta[0] == PP_EV_SHOT_CANCELLED);
    return 0;
}

static int test_resident_capture(void) {
    CHECK(!shot_active && !shot_anchor && !shot_style.unit);
    pp_win_prepare_capture(theme, ARRAYSIZE(theme), test_icon, sizeof(test_icon), font_path, font_len);
    CHECK(shot_anchor && !IsWindowVisible(shot_anchor) && !shot_active);
    CHECK(shot_style.unit && (shot_style.toolbar.image.dc || shot_style.hint.image.dc)
          && !shot_style.shortcuts.image.dc);
    CHECK(!shot_result.kind && !copied);
    HWND anchor = shot_anchor;
    uint64_t meta[5] = {0};
    const unsigned tasks[] = {0, 0, 1, 13, 14, 15, 16, 17, 18, 60};
    HFONT first_title = NULL;
    for (size_t i = 0; i < ARRAYSIZE(tasks); ++i) {
        unsigned task = tasks[i];
        CHECK(task ? pp_win_capture_tool(task, theme, ARRAYSIZE(theme), test_icon,
            sizeof(test_icon), font_path, font_len) : capture(0));
        HWND hwnd = shot_active;
        CHECK(hwnd && IsWindowVisible(hwnd) && shot_anchor == anchor && !shot_style.unit);
        CHECK(!capture(0) && !capture(1) && shot_active == hwnd);
        Screenshot *s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        CHECK(s && s->style_ready && s->tool == shot_tool(task));
        CHECK(s->mode == (task ? s->tool->mode : 0));
        if (!i) first_title = s->ui.title;
        else CHECK(s->ui.title == first_title);
        if (i == 1) {
            SendMessageW(hwnd, WM_KEYDOWN, VK_F1, 0);
            UpdateWindow(hwnd);
            CHECK(s->help == SHOT_SHORTCUTS && s->ui.shortcuts.image.dc);
            if (s->mark.buttons) {
                SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
                CHECK(s->help == SHOT_QUIET && IsWindow(hwnd));
            }
        }
        if (i == 2) DestroyWindow(hwnd);
        else if (i == 3) {
            cancel_in_paint = true;
            InvalidateRect(hwnd, NULL, FALSE);
            UpdateWindow(hwnd);
            CHECK(!cancel_in_paint);
        }
        else SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
        CHECK(!shot_active && !copied && !IsWindow(hwnd) && shot_style.unit);
        CHECK(!shot_style.shortcuts.image.dc && shot_style.title == first_title);
        CHECK(!shot_poll(meta, NULL, 0) && meta[0] == PP_EV_SHOT_CANCELLED);
    }
    test_lang = PP_LANG_RU;
    CHECK(capture(0));
    Screenshot *s = (Screenshot *)GetWindowLongPtrW(shot_active, GWLP_USERDATA);
    CHECK(s && s->ui.lang == PP_LANG_RU && s->ui.hint.w == s->ui.unit * 58);
    pp_win_release_capture();
    CHECK(!shot_anchor && !shot_active && !IsWindow(anchor) && !shot_style.unit);
    CHECK(!shot_poll(meta, NULL, 0) && meta[0] == PP_EV_SHOT_CANCELLED);
    test_lang = PP_LANG_EN;
    return 0;
}

#include "MarkupTests.h"

int main(int argc, char **argv) {
    CHECK(!test_tool_commands());
    CHECK(!check_backdrop());
    CHECK(!check_prefill());
    if (argc == 2 && !strcmp(argv[1], "--backdrop-only")) return 0;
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
    if (argc == 2 && !strcmp(argv[1], "--targets-only")) {
        memset(test_icon, 255, sizeof(test_icon));
        return test_window_selection(true);
    }
    CHECK(!test_style());
    if (argc == 2 && !strcmp(argv[1], "--markup-only")) return test_markup();
    test_lang = PP_LANG_RU;
    CHECK(!test_style());
    test_lang = PP_LANG_EN;
    CHECK(!test_loupe());
    CHECK(!test_screen_picker());
    if (argc == 2 && !strcmp(argv[1], "--picker-only")) return 0;
    CHECK(!test_resident_capture());
    CHECK(!test_window_selection(false));
    CHECK(!test_precision());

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
    CHECK(copied && shot_poll(meta, preview, sizeof(preview)) > 0);
    copied = GlobalFree(copied);
    CHECK(capture(0));
    hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(!IsWindow(hwnd) && !copied && shot_poll(meta, NULL, 0) == 0 && meta[0] == PP_EV_SHOT_CANCELLED);

    CHECK(capture(0));
    hwnd = FindWindowW(L"PicarinaScreenshot", NULL);
    CHECK(hwnd);
    Screenshot *selector = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    RECT monitor = shot_monitor(selector);
    SendMessageW(hwnd, WM_KEYDOWN, selector->mark.buttons ? VK_OEM_3 : VK_SPACE, 0);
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
    selector = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    SendMessageW(hwnd, WM_KEYDOWN, selector->mark.buttons ? VK_SPACE : VK_RETURN, 0);
    CHECK(copied && shot_poll(meta, preview, sizeof(preview)) > 0 && meta[0] == PP_EV_SCREENSHOT);
    CHECK(meta[1] == (unsigned)GetSystemMetrics(SM_CXVIRTUALSCREEN) && meta[2] == (unsigned)GetSystemMetrics(SM_CYVIRTUALSCREEN));
    copied = GlobalFree(copied);
    busy = true;
    CHECK(capture(1) && !copied && shot_poll(meta, NULL, 0) == 0 && meta[0] == PP_EV_SHOT_FAILED);
    puts("Screenshot loupe, guides, window targeting, DIB, thumbnail, cancel and clipboard tests passed");
    return 0;
}
