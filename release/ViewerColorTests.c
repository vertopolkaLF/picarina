// No visible windows or clipboard writes. Use a private HKCU subkey for preference tests.
#include "../native/viewer.c"
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "Viewer test failed at line %d\n", __LINE__); return 1; } } while (0)
#include <stdio.h>

// Inspect the very first composition, before the message pump, tooltip
// creation or folder worker can make a second paint hide a regression.
static int test_first_frame(void) {
    HWND hwnd = CreateWindowExW(0, L"STATIC", NULL, WS_POPUP, 0, 0, 960, 640,
                                NULL, NULL, GetModuleHandleW(NULL), NULL);
    CHECK(hwnd && !IsWindowVisible(hwnd));
    Picture pic = {.w = 294, .h = 188, .fullscreen = true, .title = L"sample.jpeg", .bar.dpi = 96};
    pic.pixels = malloc(4 * pic.w * pic.h);
    CHECK(pic.pixels);
    memset(pic.pixels, 0x95, 4 * pic.w * pic.h);
    prepare_first_frame(hwnd, &pic, pic.title);
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bitmap = CreateBitmap(960, 640, 1, 32, NULL);
    CHECK(dc && bitmap);
    HGDIOBJ old = SelectObject(dc, bitmap);
    int saved = SaveDC(dc);
    CHECK(!pic.painted && !gallery.total && paint(hwnd, dc, &pic));
    RestoreDC(dc, saved);
    int ink = 0;
    for (int y = 10; y < 36; ++y)
        for (int x = 10; x < 140; ++x)
            if (GetRValue(GetPixel(dc, x, y)) > 120) ++ink;
    CHECK(ink > 50);
    CHECK(GetPixel(dc, 17, 623) == RGB(39, 55, 82));
    CHECK(GetPixel(dc, 480, 565) == RGB(149, 149, 149));
    CHECK(GetPixel(dc, 20, 200) == CANVAS);
    // A full paint draws the filmstrip, a drag only draws the viewport.
    // The canvas brush must be identical on both paths.
    RECT area = image_area(hwnd, &pic);
    saved = SaveDC(dc);
    IntersectClipRect(dc, 0, area.top, area.right, area.bottom);
    pic.dx = 15;
    CHECK(paint(hwnd, dc, &pic));
    RestoreDC(dc, saved);
    CHECK(GetPixel(dc, 20, 200) == CANVAS);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    DeleteObject(pic.bar.font);
    free(pic.pixels);
    free(gallery.preview.pixels);
    gallery.preview = (Thumbnail){0};
    DestroyWindow(hwnd);
    return 0;
}

// Exercise the real window procedure with a queued wheel, drag and toolbar
// click. The popup never becomes visible and we deliberately dispatch no
// WM_PAINT or WM_PRINT messages. Each change must reach UpdateLayeredWindow.
static bool dispatch_frame(HWND hwnd) {
    MSG msg;
    if (!PeekMessageW(&msg, hwnd, WM_VIEWER_FRAME, WM_VIEWER_FRAME, PM_REMOVE)) return false;
    DispatchMessageW(&msg);
    return true;
}

static int test_overlay_input(void) {
    wchar_t name[64];
    swprintf(name, ARRAYSIZE(name), L"PicarinaOverlayTest-%lu", GetCurrentProcessId());
    HDESK previous = GetThreadDesktop(GetCurrentThreadId());
    HDESK isolated = CreateDesktopW(name, NULL, NULL, 0, GENERIC_ALL, NULL);
    CHECK(isolated && SetThreadDesktop(isolated));
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSW cls = {.lpfnWndProc = viewer_proc, .hInstance = instance,
                     .lpszClassName = L"PicarinaOverlayTest"};
    CHECK(RegisterClassW(&cls));
    Picture pic = {.w = 200, .h = 150, .fullscreen = true, .title = L"test.png", .bar.dpi = 96};
    pic.pixels = malloc(4 * pic.w * pic.h);
    CHECK(pic.pixels);
    memset(pic.pixels, 0x95, 4 * pic.w * pic.h);
    HWND hwnd = CreateWindowExW(WS_EX_LAYERED, cls.lpszClassName, NULL, WS_POPUP,
        0, 0, 960, 640, NULL, NULL, instance, &pic);
    CHECK(hwnd && !IsWindowVisible(hwnd));
    prepare_first_frame(hwnd, &pic, pic.title);
    viewer_redraw(hwnd, &pic, NULL);
    CHECK(dispatch_frame(hwnd) && pic.painted);
    RECT area = image_area(hwnd, &pic);
    int cx = area.right / 2, cy = (area.top + area.bottom) / 2;
    DWORD *row = pic.overlay.bits + cy * pic.overlay.w;
    CHECK(row[cx - 110] == 0xD0000000u && row[cx] == 0xFF959595u);
    // These sentinels would disappear even on a pixel-identical repaint.
    DWORD *tile = pic.overlay.bits + 565 * pic.overlay.w + 480;
    DWORD *metadata = pic.overlay.bits + 623 * pic.overlay.w + 17;
    *tile = *metadata = 0xFF010203u;
    POINT point = {cx, cy};
    ClientToScreen(hwnd, &point);
    CHECK(PostMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(point.x, point.y)));
    MSG msg;
    CHECK(PeekMessageW(&msg, hwnd, WM_MOUSEWHEEL, WM_MOUSEWHEEL, PM_REMOVE));
    DispatchMessageW(&msg);
    CHECK(dispatch_frame(hwnd) && row[cx - 110] == 0xFF959595u);
    CHECK(*tile == 0xFF010203u && *metadata == 0xFF010203u);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(cx, cy));
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(cx + 80, cy));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(cx + 80, cy));
    CHECK(dispatch_frame(hwnd) && row[cx - 110] == 0xD0000000u && row[cx + 185] == 0xFF959595u);
    CHECK(*tile == 0xFF010203u && *metadata == 0xFF010203u);
    RECT button = pic.tools.bounds[TOOL_ACTUAL];
    LPARAM pos = MAKELPARAM(button.left + 3, button.top + 3);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, pos);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, pos);
    CHECK(dispatch_frame(hwnd) && pic.scale == 1 && row[cx + 185] == 0xD0000000u);
    CHECK(*tile == 0xFF010203u && *metadata == 0xFF010203u);
    CHECK(!IsWindowVisible(hwnd));
    DestroyWindow(hwnd);
    UnregisterClassW(cls.lpszClassName, instance);
    CHECK(SetThreadDesktop(previous));
    CloseDesktop(isolated);
    free(gallery.preview.pixels);
    free(pic.pixels);
    return 0;
}

int main(void) {
    CHECK(test_first_frame() == 0);
    wchar_t value[64];
    const wchar_t *expected[] = {
        L"#FF0080", L"#FF008080", L"rgb(255, 0, 128)",
        L"rgba(255, 0, 128, 0.502)", L"hsl(330, 100%, 50%)"
    };
    for (unsigned i = 0; i < COLOR_COUNT; ++i) {
        color_text(0x80FF0080, i, value);
        CHECK(!wcscmp(value, expected[i]));
    }
    color_text(0xff808080, COLOR_HSL, value);
    CHECK(!wcscmp(value, L"hsl(0, 0%, 50%)"));

    BYTE rgba[] = {255, 0, 128, 128, 0, 255, 0, 255};
    Picture pic = {.w = 2, .h = 1, .pixels = rgba, .scale = 10};
    prepare_pixels(&pic, true);
    CHECK(pic.source && pic.pixels[2] != 255);
    RECT area = {0, 40, 100, 140};
    DWORD pixel;
    CHECK(!sample_pixel(&pic, area, (POINT){39, 90}, &pixel));
    CHECK(sample_pixel(&pic, area, (POINT){49, 90}, &pixel) && pixel == 0x80FF0080);
    CHECK(sample_pixel(&pic, area, (POINT){50, 90}, &pixel) && pixel == 0xFF00FF00);
    CHECK(!sample_pixel(&pic, area, (POINT){60, 90}, &pixel));
    free(pic.source);

    wchar_t key[100];
    swprintf(key, ARRAYSIZE(key), L"Software\\PicarinaViewerTest-%lu", GetCurrentProcessId());
    HKEY root;
    DWORD created;
    CHECK(!RegCreateKeyExW(HKEY_CURRENT_USER, key, 0, NULL, REG_OPTION_NON_VOLATILE,
                            KEY_ALL_ACCESS, NULL, &root, &created));
    CHECK(created == REG_CREATED_NEW_KEY);
    CHECK(read_color_format(root) == COLOR_HEX);
    CHECK(save_color_format(root, COLOR_HSL) && read_color_format(root) == COLOR_HSL);
    CHECK(save_color_format(root, 200) && read_color_format(root) == COLOR_HEX);
    RegCloseKey(root);
    CHECK(!RegDeleteTreeW(HKEY_CURRENT_USER, key));
    CHECK(test_overlay_input() == 0);
    puts("Viewer colors, first frame and layered input without WM_PAINT passed");
    return 0;
}

