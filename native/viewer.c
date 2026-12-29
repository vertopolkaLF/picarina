// One viewer window per process, independent of the tray and converter.
#define COBJMACROS
#include "pp_win.h"
#include "localized.h"
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <wincodec.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <shlguid.h>
#include <exdisp.h>
#include <shellapi.h>
#include <propsys.h>
#include <dwmapi.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "ui_theme.h"
#include "studio_launch.h"
#include "blood_paint.h"

#define CANVAS RGB(20, 20, 23)
#define MAX_PIXELS (64u * 1024u * 1024u)

// Matches apply_viewer_options. Set once, before either viewer thread starts.
typedef enum { SORT_MODIFIED, SORT_TAKEN, SORT_CREATED, SORT_NAME, SORT_SIZE } ViewerSort;
static struct {
    ViewerSort sort_by;
    bool descending, wrap, wheel_browse, fullscreen, actual_size, keep_zoom;
    bool explorer_order, watch_folder, preload, hide_controls;
} viewer_options = {.fullscreen = true, .watch_folder = true, .preload = true};

void pp_win_viewer_options(int32_t sort_by, int32_t descending, int32_t wrap, int32_t wheel_browse,
                           int32_t fullscreen, int32_t actual_size, int32_t keep_zoom, int32_t explorer_order,
                           int32_t watch_folder, int32_t preload, int32_t hide_controls) {
    viewer_options.sort_by = (ViewerSort)sort_by;
    viewer_options.descending = descending;
    viewer_options.wrap = wrap;
    viewer_options.wheel_browse = wheel_browse;
    viewer_options.fullscreen = fullscreen;
    viewer_options.actual_size = actual_size;
    viewer_options.keep_zoom = keep_zoom;
    viewer_options.explorer_order = explorer_order;
    viewer_options.watch_folder = watch_folder;
    viewer_options.preload = preload;
    viewer_options.hide_controls = hide_controls;
}

static NativePalette viewer_theme;
static NativeFonts viewer_fonts;
static bool viewer_fonts_pending;

void pp_win_viewer_theme(const uint32_t *theme, size_t count, const uint8_t *fonts, size_t fonts_len) {
    if (!theme || count != sizeof(viewer_theme)/sizeof(*theme)) return;
    memcpy(&viewer_theme, theme, sizeof(viewer_theme));
    // Copy the paths before the Blood buffers expire. GDI needs only the
    // medium and semibold faces, and can load them during the first decode.
    native_font_files(&viewer_fonts, fonts, fonts_len, 2);
    viewer_fonts_pending = true;
}

static void register_viewer_fonts(void) {
    if (!viewer_fonts_pending) return;
    native_register_fonts(&viewer_fonts);
    viewer_fonts_pending = false;
}

typedef struct {
    wchar_t format[20], dimensions[40], size[32], ratio[24];
    uint64_t file_id;
    const wchar_t *ocr, *playback;
    bool transparent;
    UINT dpi;
    HFONT font, strong;
} StatusBar;

typedef enum {
    TOOL_NONE, TOOL_OUT, TOOL_ACTUAL, TOOL_IN, TOOL_FIT, TOOL_ROTATE, TOOL_PIN, TOOL_RULER, TOOL_QR, TOOL_EDIT,
    TOOL_COPY, TOOL_DETAILS, TOOL_MORE, TOOL_PICK, TOOL_SAMPLE, TOOL_FORMAT, TOOL_SCREEN, TOOL_CLOSE, TOOL_COUNT
} Tool;

typedef enum { BROWSE, PICK_PIXEL, PICK_TEXT, PICK_MEAN, CONTRAST, RULER, SCAN_QR } InspectMode;

typedef struct {
    InspectMode mode;
    bool locked, measuring, valid;
    bool show_sensitivity;
    int wheel_remainder;
    POINT start, cursor;
    RECT span; // Half-open bounds in source pixels.
    DWORD reference;
    wchar_t result[128];
} Inspector;

typedef struct {
    bool active, fullscreen, maximized;
    RECT window;
    double scale, dx, dy;
    int opacity;
} Pin;

typedef struct {
    HWND window;
    Tool target;
    ULONGLONG due;
    bool visible;
    RECT detail_box;
    const wchar_t *detail;
} ViewerTip;

typedef struct {
    RECT bounds[TOOL_COUNT];
    Tool hot, pressed;
    float hover_phase[TOOL_COUNT], press_phase[TOOL_COUNT];
    double motion_time;
    ViewerTip tip;
    DWORD format;
    int sample_indent;
    bool sampled, tracking, compact_color;
    DWORD bgra;
    const wchar_t *notice;
} Toolbar;

typedef struct {
    HDC dc;
    HBITMAP bitmap;
    HGDIOBJ old;
    DWORD *bits;
    int w, h;
    RECT image; // Last submitted image bounds, clipped to the canvas.
    bool entire_image;
} Overlay;

typedef struct {
    UINT w, h;
    BYTE *pixels;
    BYTE *source; // Original BGRA blocks for pixels changed by compositing.
    UINT *blocks; // Optional offsets within source, owned by the same allocation.
    struct Gif *gif;
    bool painted;
    bool owned, fullscreen, background_press;
    bool frame_queued, zoom_dirty, pan_only;
    RECT dirty;
    const wchar_t *title, *path; // Owned by view() or the gallery until the window closes.
    bool details_open, hidden;
    Overlay overlay;
    double scale; // Zero tracks fit-to-window until the user zooms.
    double dx, dy; // Image centre relative to the client centre, in pixels.
    bool dragging;
    POINT last;
    StatusBar bar;
    Toolbar tools;
    Inspector inspect;
    int ruler_level;
    Pin pin;
} Picture;

#define WM_VIEWER_FRAME (WM_APP + 203)

// A per-pixel layered window owns its surface. WM_PAINT may be delayed or
// have an empty update region, so queue presentations directly on input.
// Keep at most one frame queued and merge damage from the same input event.
static void viewer_redraw(HWND hwnd, Picture *pic, const RECT *area) {
    pic->pan_only = false;
    if (!pic->fullscreen) {
        InvalidateRect(hwnd, area, FALSE);
        return;
    }
    if (area) UnionRect(&pic->dirty, &pic->dirty, area);
    else GetClientRect(hwnd, &pic->dirty);
    if (!pic->frame_queued && !IsRectEmpty(&pic->dirty))
        pic->frame_queued = PostMessageW(hwnd, WM_VIEWER_FRAME, 0, 0) != FALSE;
}

// A short-lived attribute handle lets a refresh follow renames without
// retaining a lock on the photo or mistaking a copy for the original.
static uint64_t image_file_id(const wchar_t *path) {
    HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    BY_HANDLE_FILE_INFORMATION info;
    uint64_t id = GetFileInformationByHandle(h, &info) && !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        ? ((uint64_t)info.nFileIndexHigh << 32) | info.nFileIndexLow : 0;
    CloseHandle(h);
    return id;
}

static void read_stats(Picture *pic, const wchar_t *path, const wchar_t *title) {
    StatusBar *bar = &pic->bar;
    bar->file_id = path ? image_file_id(path) : 0;
    // Some optional Windows decoders share a container ID (HEIC, AVIF).
    const wchar_t *dot = wcsrchr(title, L'.');
    if (!*bar->format && dot && dot[1] && wcslen(dot + 1) < ARRAYSIZE(bar->format)) {
        wcscpy_s(bar->format, ARRAYSIZE(bar->format), dot + 1);
        CharUpperBuffW(bar->format, (DWORD)wcslen(bar->format));
    }
    const PpLang lang = pp_ui_lang();
    wchar_t w_buf[16], h_buf[16];
    swprintf(w_buf, ARRAYSIZE(w_buf), L"%u", pic->w);
    swprintf(h_buf, ARRAYSIZE(h_buf), L"%u", pic->h);
    tr_viewer_status_dimensions_px(lang, h_buf, w_buf, bar->dimensions, ARRAYSIZE(bar->dimensions));
    UINT a = pic->w, b = pic->h;
    while (b) {
        UINT remainder = a % b;
        a = b;
        b = remainder;
    }
    // Skip unwieldy ratios on arbitrary crops and screenshots.
    if (pic->w / a < 100 && pic->h / a < 100)
        swprintf(bar->ratio, ARRAYSIZE(bar->ratio), L"%u:%u", pic->w / a, pic->h / a);

    WIN32_FILE_ATTRIBUTE_DATA data;
    if (path && GetFileAttributesExW(path, GetFileExInfoStandard, &data)) {
        uint64_t bytes = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
        wchar_t val[24];
        if (bytes < 1024) {
            swprintf(val, ARRAYSIZE(val), L"%u", (UINT)bytes);
            tr_viewer_status_size_b(lang, val, bar->size, ARRAYSIZE(bar->size));
        } else {
            double value = (double)bytes / 1024;
            unsigned i = 0;
            while (value >= 1024 && i < 2) { value /= 1024; ++i; }
            swprintf(val, ARRAYSIZE(val), L"%.1f", value);
            if (i == 0) tr_viewer_status_size_kb(lang, val, bar->size, ARRAYSIZE(bar->size));
            else if (i == 1) tr_viewer_status_size_mb(lang, val, bar->size, ARRAYSIZE(bar->size));
            else tr_viewer_status_size_gb(lang, val, bar->size, ARRAYSIZE(bar->size));
        }
    }
}

static void release_status_fonts(StatusBar *bar) {
    if (bar->font) DeleteObject(bar->font);
    if (bar->strong) DeleteObject(bar->strong);
    bar->font = bar->strong = NULL;
}

static int viewer_font_px(UINT dpi, bool bold) {
    UINT d = dpi ? dpi : 96;
    int u = MulDiv(8, d, 96);
    return MulDiv(bold ? 27 : 25, u, 16);
}

static void status_dpi(StatusBar *bar, UINT dpi) {
    register_viewer_fonts();
    release_status_fonts(bar);
    bar->dpi = dpi;
    int u = MulDiv(8, dpi, 96);
    bar->font = native_font(u, 25, FW_MEDIUM, viewer_fonts.files[0][0] ? L"Google Sans Medium" : L"Segoe UI");
    bar->strong = native_font(u, 27, FW_SEMIBOLD, viewer_fonts.files[1][0] ? L"Google Sans SemiBold" : L"Segoe UI");
}

// Paint and input must use the same origin and bounds at every DPI.
static RECT viewer_canvas(HWND hwnd, const Picture *pic) {
    RECT r;
    GetClientRect(hwnd, &r);
    if (pic->pixels && !pic->pin.active && !pic->hidden) {
        r.top = MulDiv(46, pic->bar.dpi, 96);
        r.bottom -= MulDiv(34, pic->bar.dpi, 96) + MulDiv(82, pic->bar.dpi, 96);
        if (r.bottom < r.top) r.bottom = r.top;
    }
    return r;
}

static RECT image_area(HWND hwnd, const Picture *pic) {
    RECT area = viewer_canvas(hwnd, pic);
    if (pic->details_open && !pic->pin.active && pic->pixels) {
        int width = MulDiv(area.right, 2, 5);
        int narrow = MulDiv(224, pic->bar.dpi, 96), wide = MulDiv(300, pic->bar.dpi, 96);
        width = width < narrow ? narrow : width > wide ? wide : width;
        int minimum = MulDiv(96, pic->bar.dpi, 96);
        if (area.right > minimum) area.right = area.right - width > minimum ? area.right - width : minimum;
    }
    return area;
}

static double fit_scale(const Picture *pic, RECT client) {
    return fmin(1.0, fmin((double)client.right / pic->w, (double)(client.bottom - client.top) / pic->h));
}

static double view_scale(const Picture *pic, RECT client) {
    return pic->scale > 0 ? pic->scale : fit_scale(pic, client);
}

static int text_width(HDC dc, const wchar_t *text) {
    SIZE extent = {0};
    GetTextExtentPoint32W(dc, text, (int)wcslen(text), &extent);
    return extent.cx;
}

static int measure_text(HDC dc, HFONT font, const wchar_t *text) {
    HDC scratch = dc ? NULL : CreateCompatibleDC(NULL);
    HDC use = dc ? dc : scratch;
    if (!use) return 0;
    HGDIOBJ old = SelectObject(use, font ? font : GetStockObject(DEFAULT_GUI_FONT));
    int width = text_width(use, text);
    SelectObject(use, old);
    if (scratch) DeleteDC(scratch);
    return width;
}

// Keep a fixed slot for the percentage. Changing its digit count must not
// shift the metadata or invalidate the filmstrip between it and the image.
static RECT zoom_slot(RECT row, const StatusBar *bar) {
    row.left = row.right - MulDiv(72, bar->dpi, 96);
    if (row.left < 0) row.left = 0;
    row.top++;
    return row;
}

static void redraw_transform(HWND hwnd, Picture *pic) {
    RECT area = image_area(hwnd, pic);
    if (pic->hidden) { viewer_redraw(hwnd, pic, &area); return; }
    if (pic->fullscreen) {
        // A bounding-box union with the percentage would include the strip.
        pic->zoom_dirty = true;
    } else {
        RECT row;
        GetClientRect(hwnd, &row);
        row.top = row.bottom - MulDiv(34, pic->bar.dpi, 96);
        RECT slot = zoom_slot(row, &pic->bar);
        InvalidateRect(hwnd, &slot, FALSE);
    }
    viewer_redraw(hwnd, pic, &area);
}

static void paint_status(HDC dc, RECT row, const StatusBar *bar, double scale) {
    if (!RectVisible(dc, &row)) return;
    COLORREF base = native_color(viewer_theme.card);
    COLORREF rim = native_color(viewer_theme.rim);
    COLORREF tint = native_color(viewer_theme.tint);
    int pad = MulDiv(12, bar->dpi, 96);
    int gap = MulDiv(10, bar->dpi, 96);
    int mid = (row.top + row.bottom) / 2;
    int tick = MulDiv(6, bar->dpi, 96);
    int font_px = viewer_font_px(bar->dpi, false);
    RECT slot = zoom_slot(row, bar);
    RECT top_line = {row.left, row.top, row.right, row.top + 1};
    RECT area = {row.left, row.top + 1, slot.left, row.bottom};
    bool draw_slot = RectVisible(dc, &slot);
    bool draw_line = RectVisible(dc, &top_line);
    bool draw_left = RectVisible(dc, &area);
    if (!draw_slot && !draw_line && !draw_left) return;
    BloodPaint ui = {0};
    if (draw_left || draw_line) bp_begin(&ui, row, base);
    if (draw_line) bp_rect(&ui, top_line, native_color(viewer_theme.divider), 0);
    if (draw_left) {
        area.left += pad;
        int dimensions = measure_text(dc, bar->font, bar->dimensions);
        int badge = measure_text(dc, bar->font, bar->format) + MulDiv(16, bar->dpi, 96);
        if (*bar->format && area.right - area.left >= badge + gap + dimensions) {
            int h = MulDiv(10, bar->dpi, 96);
            RECT pill = {area.left, mid - h, area.left + badge, mid + h};
            native_panel(&ui, pill, viewer_theme.tile_top, viewer_theme.tile_bottom, viewer_theme.tile_rim, h);
            bp_label(&ui, pill, bar->format, tint, MulDiv(11, bar->dpi, 96), BP_CAP | BP_SEMIBOLD | DT_CENTER);
            area.left += badge + gap;
        }
        bp_text(&ui, area, bar->dimensions, native_color(viewer_theme.text), font_px, false, DT_LEFT);
        area.left += dimensions;
        COLORREF secondary = native_color(viewer_theme.secondary);
        const wchar_t *fields[] = {bar->playback ? bar->playback : L"", bar->size, bar->ratio,
                                    bar->transparent ? tr_viewer_status_transparency(pp_ui_lang()) : L"",
                                    bar->ocr ? bar->ocr : L""};
        for (unsigned i = 0; i < ARRAYSIZE(fields); ++i) {
            if (!*fields[i]) continue;
            int width = measure_text(dc, bar->font, fields[i]);
            if (area.left + gap * 2 + width > area.right) break;
            RECT separator = {area.left + gap, mid - tick, area.left + gap + 1, mid + tick};
            bp_rect(&ui, separator, rim, 0);
            area.left += gap * 2;
            bp_text(&ui, area, fields[i], secondary, font_px, false, DT_LEFT);
            area.left += width;
        }
    }
    if (draw_left || draw_line) bp_finish(&ui, dc);
    // Use identical text coordinates for a full repaint and a zoom-only
    // update. Fractional glyph positioning otherwise changes after a pan.
    if (draw_slot) {
        BloodPaint zoom_ui;
        bp_begin(&zoom_ui, slot, base);
        wchar_t zoom[32];
        double percent = scale * 100;
        if (percent < 0.1) wcscpy_s(zoom, ARRAYSIZE(zoom), L"<0.1%");
        else swprintf(zoom, ARRAYSIZE(zoom), percent < 10 ? L"%.1f%%" : L"%.0f%%", percent);
        RECT zoom_box = {slot.left, slot.top, slot.right - pad, slot.bottom};
        if (zoom_box.right < zoom_box.left) zoom_box.right = zoom_box.left;
        bp_text(&zoom_ui, zoom_box, zoom, tint, font_px, true, DT_RIGHT);
        bp_finish(&zoom_ui, dc);
    }
}

// Keep a grab area visible, including when the picture is smaller than the window.
static double limit_pan(double offset, double length, int viewport) {
    double margin = fmin(32, fmin(length, viewport) / 2);
    double limit = (viewport + length) / 2 - margin;
    return fmax(-limit, fmin(limit, offset));
}

static void clamp_pan(Picture *pic, RECT client) {
    double scale = view_scale(pic, client);
    pic->dx = limit_pan(pic->dx, pic->w * scale, client.right);
    pic->dy = limit_pan(pic->dy, pic->h * scale, client.bottom - client.top);
}

static void zoom_at(Picture *pic, RECT client, POINT cursor, int delta) {
    if (client.right <= 0 || client.bottom <= client.top || !delta) return;
    double previous = view_scale(pic, client);
    double next = previous * pow(1.2, (double)delta / WHEEL_DELTA);
    pic->scale = fmax(fit_scale(pic, client) / 8, fmin(32, next));
    // Preserve the source pixel under the pointer across the scale change.
    double ratio = pic->scale / previous;
    pic->dx += (cursor.x - client.right * 0.5 - pic->dx) * (1 - ratio);
    pic->dy += (cursor.y - (client.top + client.bottom) * 0.5 - pic->dy) * (1 - ratio);
    clamp_pan(pic, client);
}

// Only stretch visible source pixels. At high zoom, stretching the whole
// image would ask GDI for a destination many times the size of the screen.
typedef struct { int first, count, pos, length; } Span;

static Span visible_span(UINT pixels, int viewport, double offset, double scale) {
    double origin = (viewport - pixels * scale) * 0.5 + offset;
    int first = (int)fmax(0, floor(-origin / scale));
    int end = (int)fmin(pixels, ceil((viewport - origin) / scale));
    int pos = (int)round(origin + first * scale);
    int length = (int)round(origin + end * scale) - pos;
    return (Span){first, end - first, pos, length > 0 ? length : 1};
}

// Sampling and drawing share clipping and rounding, including fractional zoom.
static void image_spans(const Picture *pic, RECT client, Span *x, Span *y) {
    if (pic->pin.active) {
        *x = (Span){0, (int)pic->w, 0, client.right};
        *y = (Span){0, (int)pic->h, 0, client.bottom};
        return;
    }
    double scale = view_scale(pic, client);
    *x = visible_span(pic->w, client.right, pic->dx, scale);
    *y = visible_span(pic->h, client.bottom - client.top, pic->dy, scale);
    y->pos += client.top;
}

static void toggle_screen(HWND hwnd, Picture *pic);
static IWICImagingFactory *open_imaging(void) {
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED))) return NULL;
    IWICImagingFactory *factory = NULL;
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWICImagingFactory, (void **)&factory))) {
        CoUninitialize();
        return NULL;
    }
    return factory;
}

static void close_imaging(IWICImagingFactory *factory) {
    if (!factory) return;
    IWICImagingFactory_Release(factory);
    CoUninitialize();
}

static int decode_wic(IWICImagingFactory *factory, const wchar_t *path, Picture *pic, bool thumbnail, uint64_t preload_limit);
#include "viewer_pixels.h"
#include "viewer_scale.h"
static void rotate_ocr(HWND hwnd, Picture *pic);
static bool gif_playing(const Picture *pic);
static void rotate_gif(Picture *pic);
static void inspect_mode(HWND hwnd, Picture *pic, InspectMode mode);
static void toggle_pin(HWND hwnd, Picture *pic);
static void inspect_hover(HWND hwnd, Picture *pic, POINT point);
#include "viewer_color.h"
#include "viewer_motion.h"
static void toggle_details(HWND hwnd, Picture *pic);
static void dismiss_tip(HWND hwnd, ViewerTip *tip);
#include "viewer_toolbar.h"
#include "viewer_details.h"
#include "viewer_ocr.h"
#include "viewer_gif.h"
#include "viewer_gallery.h"
#include "viewer_inspect.h"
#include "viewer_commands.h"

static bool scale_overlay_image(HDC dc, const Picture *pic, Span x, Span y) {
#if defined(__x86_64__) || defined(_M_X64)
    const Overlay *o = &pic->overlay;
    if (dc != o->dc || !o->bits) return false;
    bool shrink = x.count > x.length && y.count > y.length;
    if (!shrink && (x.count > x.length || y.count > y.length)) return false;
    RECT clip, dest = {x.pos, y.pos, x.pos + x.length, y.pos + y.length};
    if (GetClipBox(dc, &clip) != SIMPLEREGION || !IntersectRect(&clip, &clip, &dest)) return false;
    if (clip.left < 0 || clip.top < 0 || clip.right > o->w || clip.bottom > o->h) return false;
    DWORD *out = o->bits + (size_t)clip.top * o->w + clip.left;
    const BYTE *src = pic->pixels + 4 * ((size_t)y.first * pic->w + x.first);
    OffsetRect(&clip, -x.pos, -y.pos);
    // Finish any batched GDI writes before accessing the same DIB directly.
    if (!GdiFlush()) return false;
    if (x.count == x.length && y.count == y.length) {
        // At actual size the source is already composited. Copy just the
        // visible rows and set layered-window alpha in the same pass.
        for (int j = clip.top; j < clip.bottom; ++j) {
            const BYTE *row = src + 4 * ((size_t)j * pic->w + clip.left);
            DWORD *dst = out + (size_t)(j - clip.top) * o->w;
            for (int i = 0; i < clip.right - clip.left; ++i)
                dst[i] = read_bgra(row + 4 * i) | 0xff000000u;
        }
        return true;
    }
    if (!shrink)
        return scale_nearest(src, pic->w, x.count, y.count, out, o->w, x.length, y.length, clip);
    return scale_preview(src, pic->w, x.count, y.count, out, o->w, x.length, y.length, clip);
#else
    (void)dc; (void)pic; (void)x; (void)y;
    return false;
#endif
}

static bool paint_frame(HWND hwnd, HDC dc, const Picture *pic, bool *opaque_image) {
    RECT client = image_area(hwnd, pic);
    if (!client.right || !client.bottom) return false;
    HBRUSH bg = GetStockObject(DC_BRUSH);
    if (!pic->pixels) {
        BloodPaint ui = {0};
        bp_begin(&ui, client, native_color(viewer_theme.shell));
        bp_text(&ui, client, tr_viewer_error_open_image(pp_ui_lang()), native_color(viewer_theme.text),
                viewer_font_px(pic->bar.dpi, true), true, DT_CENTER);
        (void)bp_finish(&ui, dc);
        return false;
    }
    double scale = view_scale(pic, client);
    RECT top = {0, 0, viewer_canvas(hwnd, pic).right, client.top};
    if (!pic->pin.active && !pic->hidden) {
        if (RectVisible(dc, &top)) paint_toolbar(dc, top, pic);
        RECT row;
        GetClientRect(hwnd, &row);
        row.top = row.bottom - dp(pic, 34);
        RECT strip = {0, client.bottom, row.right, row.top};
        if (RectVisible(dc, &strip)) {
            if (pic->inspect.mode) paint_inspector(dc, strip, pic);
            else paint_gallery(dc, strip, pic);
        }
        paint_status(dc, row, &pic->bar, scale);
        if (pic->details_open) paint_details(hwnd, dc, pic);
    }
    if (IntersectClipRect(dc, 0, client.top, client.right, client.bottom) == NULLREGION) return false;
    Span x, y;
    image_spans(pic, client, &x, &y);
    if (x.count <= 0 || y.count <= 0) return false;
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = pic->w;
    info.bmiHeader.biHeight = -y.count;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    SetStretchBltMode(dc, scale > 1 ? COLORONCOLOR : HALFTONE);
    SetBrushOrgEx(dc, 0, 0, NULL);
    bool drawn = scale_overlay_image(dc, pic, x, y);
    if (opaque_image)
        *opaque_image = drawn && (pic->pin.active || (ocr.anchor.word < 0 && !pic->inspect.mode && !pic->inspect.measuring));
    if (!drawn) {
        drawn = StretchDIBits(dc, x.pos, y.pos, x.length, y.length, x.first, 0, x.count, y.count,
                              pic->pixels + 4 * pic->w * y.first, &info, DIB_RGB_COLORS, SRCCOPY) > 0;
    }
    if (!pic->pin.active) {
        paint_selection(dc, pic, x, y);
        paint_measure(dc, pic, client, x, y);
    }
    // The layered surface writes premultiplied margins directly after GDI.
    if (dc == pic->overlay.dc) return drawn;
    // Paint only the margins. Never clear the image to black during resize.
    ExcludeClipRect(dc, x.pos, y.pos, x.pos + x.length, y.pos + y.length);
    SetDCBrushColor(dc, CANVAS);
    FillRect(dc, &client, bg);
    return drawn;
}

static bool paint(HWND hwnd, HDC dc, const Picture *pic) {
    return paint_frame(hwnd, dc, pic, NULL);
}

#include "viewer_overlay.h"
#include "viewer_tooltip.h"
#include "viewer_pin.h"

static void first_paint(HWND hwnd, Picture *pic, bool drawn) {
    if (drawn && !pic->painted && GdiFlush()) {
        pic->painted = true;
        SetPropW(hwnd, L"Picarina.FirstPaint", (HANDLE)1);
    }
}

static void present_frame(HWND hwnd, Picture *pic) {
    RECT dirty = pic->dirty;
    bool zoom_dirty = pic->zoom_dirty;
    bool pan_only = pic->pan_only;
    pic->pan_only = false;
    pic->zoom_dirty = false;
    SetRectEmpty(&pic->dirty);
    if (!pic->fullscreen || IsRectEmpty(&dirty)) return;
    first_paint(hwnd, pic, paint_overlay(hwnd, pic, dirty, zoom_dirty, pan_only));
}

static LRESULT CALLBACK viewer_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Picture *pic = (Picture *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!pic && msg != WM_NCCREATE) return DefWindowProcW(hwnd, msg, wp, lp);
    if (pic && pic->tools.tip.target) {
        switch (msg) {
        case WM_MOUSELEAVE: case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_MBUTTONDOWN:
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: case WM_KEYDOWN: case WM_SYSKEYDOWN:
        case WM_ENTERMENULOOP: case WM_KILLFOCUS: case WM_CANCELMODE: case WM_CAPTURECHANGED:
        case WM_MOVE: case WM_SIZE: case WM_SHOWWINDOW: case WM_DISPLAYCHANGE: case WM_DPICHANGED:
            dismiss_tip(hwnd, &pic->tools.tip);
            break;
        }
    }
    if (pic && pic->pin.active && pin_input(hwnd, pic, msg, wp, lp)) return TRUE;
    POINT point = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    RECT client;
    switch (msg) {
    case WM_NCCREATE:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams);
        break;
    case WM_ERASEBKGND: return 1;
    case WM_DETAILS_READY:
        finish_details(hwnd, pic);
        return 0;
    case WM_QR_READY:
        finish_qr(hwnd, pic);
        return 0;
    case WM_DROPFILES: {
        HDROP drop = (HDROP)wp;
        wchar_t *path = drop_path(drop);
        DragFinish(drop);
        if (path) queue_scan(OPEN_PATH, path, false);
        free(path);
        return 0;
    }
    case WM_RBUTTONUP:
        if (GetCapture() == hwnd) return 0;
        if (tool_at(&pic->tools, point) == TOOL_PICK) choose_color_format(hwnd, pic);
        else if (pic->pixels) {
            client = image_area(hwnd, pic);
            if (PtInRect(&client, point)) image_menu(hwnd, pic, point);
        }
        return 0;
    case WM_OCR_READY:
        finish_ocr(hwnd, pic);
        return 0;
    case WM_VIEWER_FRAME:
        pic->frame_queued = false;
        present_frame(hwnd, pic);
        return 0;
    case WM_FOLDER_READY:
        accept_folder(hwnd, pic, InterlockedExchangePointer(&gallery.scanned, NULL));
        return 0;
    case WM_IMAGE_READY: {
        Picture *ready = InterlockedExchangePointer(&gallery.delivery, NULL);
        if (ready) gallery_result(hwnd, pic, gallery.job, ready);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *limits = (MINMAXINFO *)lp;
        limits->ptMinTrackSize.x = dp(pic, 370);
        limits->ptMinTrackSize.y = dp(pic, 260);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && pic->pixels) {
            GetCursorPos(&point);
            ScreenToClient(hwnd, &point);
            client = image_area(hwnd, pic);
            RECT strip = strip_rect(hwnd, pic);
            if (details_hit(hwnd, pic, point) != DETAILS_NONE ||
                (qr.value && PtInRect(&strip, point)) ||
                tool_at(&pic->tools, point) || tile_at(strip_rect(hwnd, pic), pic, point) != -1) {
                SetCursor(LoadCursorW(NULL, IDC_HAND));
                return TRUE;
            }
            if (pic->inspect.mode && PtInRect(&client, point)) {
                SetCursor(LoadCursorW(NULL, IDC_CROSS));
                return TRUE;
            }
            if (word_at(pic, client, point, false) >= 0) {
                SetCursor(LoadCursorW(NULL, IDC_IBEAM));
                return TRUE;
            }
        }
        break;
    case WM_DPICHANGED: {
        status_dpi(&pic->bar, HIWORD(wp));
        if (pic->fullscreen) {
            position_viewer(hwnd, pic);
            toolbar_layout(hwnd, pic);
            return 0;
        }
        const RECT *r = (const RECT *)lp;
        SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        toolbar_layout(hwnd, pic);
        viewer_redraw(hwnd, pic, NULL);
        return 0;
    }
    case WM_DISPLAYCHANGE:
        if (pic->fullscreen) position_viewer(hwnd, pic);
        return 0;
    case WM_SIZE:
        if (pic->pixels && wp != SIZE_MINIMIZED) {
            if (pic->pin.active) return 0;
            clamp_pan(pic, image_area(hwnd, pic));
            if (pic->details_open) scroll_details(hwnd, pic, 0);
            toolbar_layout(hwnd, pic);
            if (pic->fullscreen) viewer_redraw(hwnd, pic, NULL);
            if (gallery.total) refresh_strip(hwnd, pic);
            POINT cursor;
            if (pic->painted && GetCursorPos(&cursor) && ScreenToClient(hwnd, &cursor)) {
                if (pic->details_open) details_hover(hwnd, pic, cursor);
                sample_at(hwnd, pic, cursor);
                inspect_hover(hwnd, pic, cursor);
            }
        }
        return 0;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
        if (pic->pixels) {
            POINT cursor = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &cursor);
            client = image_area(hwnd, pic);
            if (pic->details_open && cursor.x >= client.right &&
                cursor.y >= client.top && cursor.y < client.bottom) {
                if (msg == WM_MOUSEWHEEL) {
                    scroll_details(hwnd, pic, GET_WHEEL_DELTA_WPARAM(wp));
                    details_hover(hwnd, pic, cursor);
                }
                return 0;
            }
            if (msg == WM_MOUSEWHEEL && (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) &&
                pic->inspect.mode == RULER) {
                adjust_ruler(hwnd, pic, cursor, GET_WHEEL_DELTA_WPARAM(wp));
                return 0;
            }
            RECT strip = strip_rect(hwnd, pic);
            if (PtInRect(&strip, cursor)) {
                if (pic->inspect.mode) return 0;
                gallery.pointer = cursor;
                scroll_gallery(hwnd, pic, GET_WHEEL_DELTA_WPARAM(wp) * (msg == WM_MOUSEWHEEL ? -1 : 1));
                gallery.hover = tile_at(strip, pic, cursor);
                return 0;
            }
            if (msg == WM_MOUSEHWHEEL) return 0;
            if (!PtInRect(&client, cursor)) return 0;
            if (viewer_options.wheel_browse && !pic->inspect.mode && !pic->pin.active &&
                !(GET_KEYSTATE_WPARAM(wp) & MK_CONTROL)) {
                scroll_gallery(hwnd, pic, -GET_WHEEL_DELTA_WPARAM(wp));
                return 0;
            }
            zoom_at(pic, client, cursor, GET_WHEEL_DELTA_WPARAM(wp));
            sample_at(hwnd, pic, cursor);
            inspect_hover(hwnd, pic, cursor);
            redraw_transform(hwnd, pic);
        }
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        if (!pic->pixels) return 0;
        client = image_area(hwnd, pic);
        if (pic->details_open && point.x >= client.right &&
            point.y >= client.top && point.y < client.bottom) {
            int hit = details_hit(hwnd, pic, point);
            if (hit == DETAILS_CLOSE) toggle_details(hwnd, pic);
            else if (hit >= 0) copy_text(hwnd, pic, details.rows[hit].value);
            return 0;
        }
        if (pic->inspect.mode == SCAN_QR && point.y >= client.bottom && point.y < client.bottom + dp(pic,82)) {
            copy_inspection(hwnd, pic);
            return 0;
        }
        gallery.pressed = tile_at(strip_rect(hwnd, pic), pic, point);
        if (gallery.pressed >= 0) {
            gallery.press_point = gallery.pointer = point;
            SetCapture(hwnd);
            return 0;
        }
        Tool pressed = tool_at(&pic->tools, point);
        if (pressed) {
            SetCapture(hwnd);
            tool_feedback(hwnd, pic, pressed, pressed);
        } else if (PtInRect(&client, point)) {
            DWORD color;
            if (!pic->inspect.mode) {
                OcrPosition at = letter_at(pic, client, point, false);
                if (at.word >= 0 && msg == WM_LBUTTONDBLCLK) select_text(hwnd, pic, at, at, true);
                else clear_selection(hwnd, pic);
                if (at.word >= 0) {
                    ocr.pressed = at;
                    pic->last = point;
                    SetCapture(hwnd);
                    SetCursor(LoadCursorW(NULL, IDC_IBEAM));
                    return 0;
                }
            }
            if (!pic->inspect.mode && pic->fullscreen && !sample_pixel(pic, client, point, &color)) {
                pic->background_press = true;
                pic->last = point;
                SetCapture(hwnd);
                return 0;
            }
            if (pic->inspect.mode) {
                inspect_click(hwnd, pic, point);
                return 0;
            }
            if (msg == WM_LBUTTONDBLCLK) {
                use_tool(hwnd, pic, TOOL_FIT);
                return 0;
            }
            pic->dragging = true;
            pic->last = point;
            SetCapture(hwnd);
            SetCursor(LoadCursorW(NULL, IDC_SIZEALL));
        }
        return 0;
    case WM_MOUSEMOVE:
        if (!pic->pixels) return 0;
        if (ocr.pressed.word >= 0) {
            extend_selection(hwnd, pic, point);
            return 0;
        }
        if (pic->background_press && (abs(point.x - pic->last.x) > dp(pic, 4) ||
                                      abs(point.y - pic->last.y) > dp(pic, 4))) {
            pic->background_press = false;
            pic->dragging = true;
        }
        if (pic->dragging) {
            pic->dx += point.x - pic->last.x;
            pic->dy += point.y - pic->last.y;
            pic->last = point;
            client = image_area(hwnd, pic);
            clamp_pan(pic, client);
            bool pan_only = pic->fullscreen && (pic->pan_only || IsRectEmpty(&pic->dirty)) &&
                            !pic->gif && !pic->inspect.mode && ocr.anchor.word < 0;
            viewer_redraw(hwnd, pic, &client);
            pic->pan_only = pan_only;
        }
        if (!pic->tools.tracking) {
            TRACKMOUSEEVENT tm = {sizeof(tm), TME_LEAVE, hwnd, 0};
            pic->tools.tracking = TrackMouseEvent(&tm);
        }
        Tool hot = tool_at(&pic->tools, point);
        if (pic->details_open) details_hover(hwnd, pic, point);
        hover_tip(hwnd, pic, hot, point);
        RECT strip = strip_rect(hwnd, pic);
        gallery.pointer = point;
        int tile = tile_at(strip, pic, point);
        gallery_hover(hwnd, pic, strip, tile);
        if (pic->tools.hot != hot) tool_feedback(hwnd, pic, hot, pic->tools.pressed);
        if (pic->inspect.mode != PICK_MEAN) sample_at(hwnd, pic, point);
        inspect_hover(hwnd, pic, point);
        return 0;
    case WM_MOUSELEAVE:
        gallery.pointer = (POINT){-1, -1};
        if (pic->details_open) details_hover(hwnd, pic, (POINT){-1, -1});
        gallery_hover(hwnd, pic, strip_rect(hwnd, pic), -1);
        pic->tools.tracking = false;
        if (pic->tools.hot != TOOL_NONE) tool_feedback(hwnd, pic, TOOL_NONE, pic->tools.pressed);
        return 0;
    case WM_LBUTTONUP: {
        if (pic->inspect.measuring) { end_average(hwnd, pic, point); return 0; }
        if (ocr.pressed.word >= 0) extend_selection(hwnd, pic, point);
        Tool tool = pic->tools.pressed;
        int item = gallery.pressed;
        bool background = pic->background_press;
        if (GetCapture() == hwnd) ReleaseCapture();
        if (item >= 0) {
            // A moving strip may have put the next tile under a stationary
            // pointer by mouse-up. The click belongs to the pressed photo.
            RECT strip = strip_rect(hwnd, pic);
            bool stayed = abs(point.x - gallery.press_point.x) <= dp(pic, 4) &&
                          abs(point.y - gallery.press_point.y) <= dp(pic, 4);
            if (PtInRect(&strip, point) && (stayed || item == tile_at(strip, pic, point)))
                select_file(hwnd, pic, item);
        } else if (background) {
            client = image_area(hwnd, pic);
            DWORD color;
            if (PtInRect(&client, point) && !sample_pixel(pic, client, point, &color)) toggle_screen(hwnd, pic);
        } else if (tool && tool == tool_at(&pic->tools, point)) use_tool(hwnd, pic, tool);
        return 0;
    }
    case WM_CANCELMODE:
        if (GetCapture() == hwnd) ReleaseCapture();
        break;
    case WM_CAPTURECHANGED:
        if (pic->inspect.measuring) {
            pic->inspect.measuring = pic->inspect.valid = false;
            viewer_redraw(hwnd, pic, NULL);
        }
        ocr.pressed.word = -1;
        gallery.pressed = -1;
        pic->background_press = false;
        pic->dragging = false;
        if (pic->tools.pressed) tool_feedback(hwnd, pic, pic->tools.hot, TOOL_NONE);
        SendMessageW(hwnd, WM_SETCURSOR, (WPARAM)hwnd, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
        return 0;
    case WM_TIMER:
        if (wp == tip_timer) { tick_tip(hwnd, pic); return 0; }
        if (wp == feedback_timer) { animate_tools(hwnd, pic); return 0; }
        if (wp == strip_timer) { animate_strip(hwnd, pic); return 0; }
        if (wp == watch_timer || wp == refresh_timer) {
            folder_tick(hwnd, pic, wp);
            return 0;
        }
        if (wp == ruler_timer) {
            KillTimer(hwnd, ruler_timer);
            if (pic->inspect.show_sensitivity) {
                pic->inspect.show_sensitivity = false;
                client = image_area(hwnd, pic);
                viewer_redraw(hwnd, pic, &client);
            }
            return 0;
        }
        if (wp == gif_timer) { advance_gif(hwnd, pic); return 0; }
        if (wp == ocr_timer) { start_ocr(hwnd, pic); return 0; }
        if (wp == ocr_progress_timer) {
            KillTimer(hwnd, ocr_progress_timer);
            if (ocr.busy) ocr_status(hwnd, pic, tr_viewer_ocr_reading(pp_ui_lang()));
            return 0;
        }
        if (wp != notice_timer) break;
        KillTimer(hwnd, notice_timer);
        pic->tools.notice = NULL;
        redraw_toolbar(hwnd, pic);
        return 0;
    case WM_PRINTCLIENT:
        if (pic->fullscreen && pic->overlay.dc) {
            BitBlt((HDC)wp, 0, 0, pic->overlay.w, pic->overlay.h, pic->overlay.dc, 0, 0, SRCCOPY);
            return 0;
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        bool drawn = !pic->fullscreen && dc && paint(hwnd, dc, pic);
        EndPaint(hwnd, &ps);
        // Windows retains the last submitted layered surface on exposure.
        if (!pic->fullscreen) first_paint(hwnd, pic, drawn);
        return 0;
    }
    case WM_KEYDOWN:
        if (pic->pixels && !(lp & (1L << 30))) {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            if (wp == VK_APPS || (shift && wp == VK_F10)) {
                client = image_area(hwnd, pic);
                if (!GetCursorPos(&point) || !ScreenToClient(hwnd, &point) || !PtInRect(&client, point))
                    point = (POINT){(client.left + client.right)/2, (client.top + client.bottom)/2};
                image_menu(hwnd, pic, point);
                return 0;
            }
            if (ctrl && wp == 'V') { viewer_command(hwnd, pic, CMD_PASTE); return 0; }
            if (ctrl && wp == 'L') { viewer_command(hwnd, pic, CMD_REVEAL); return 0; }
            if (ctrl && shift && wp == 'P') { viewer_command(hwnd, pic, CMD_PATH); return 0; }
            if (ctrl && shift && wp == 'F') { viewer_command(hwnd, pic, CMD_FILE); return 0; }
            if (!ctrl && wp == VK_F2) { viewer_command(hwnd, pic, CMD_RENAME); return 0; }
            if (!ctrl && wp == VK_F5) { viewer_command(hwnd, pic, CMD_REFRESH); return 0; }
            if (!ctrl && !shift && wp == VK_DELETE) { viewer_command(hwnd, pic, CMD_RECYCLE); return 0; }
            if (!ctrl && wp == 'H') { toggle_controls(hwnd, pic); return 0; }
            if (pic->hidden && !ctrl && (wp == 'M' || wp == 'I' || wp == 'L' ||
                wp == 'Q' || wp == 'T' || wp == 'A' || wp == 'C')) toggle_controls(hwnd, pic);
        }
        if (wp == VK_SPACE && pic->gif) {
            if (!(lp & (1L << 30))) viewer_command(hwnd, pic, CMD_PLAYBACK);
            return 0;
        }
        if (wp == VK_F11) {
            if (!(lp & (1L << 30))) toggle_screen(hwnd, pic);
            return 0;
        }
        if (wp == VK_LEFT || wp == VK_RIGHT) {
            viewer_command(hwnd, pic, wp == VK_LEFT ? CMD_PREVIOUS : CMD_NEXT);
            return 0;
        }
        if (wp == VK_ESCAPE && pic->details_open && !pic->inspect.mode && ocr.anchor.word < 0) {
            toggle_details(hwnd, pic);
            return 0;
        }
        if (wp == VK_ESCAPE && !pic->inspect.mode) {
            if (ocr.anchor.word >= 0 || ocr.pressed.word >= 0) {
                viewer_command(hwnd, pic, CMD_CLEAR_TEXT);
            } else if (pic->hidden) toggle_controls(hwnd, pic);
            else DestroyWindow(hwnd);
            return 0;
        }
        if (wp == VK_ESCAPE) {
            inspect_mode(hwnd, pic, BROWSE);
            return 0;
        }
        if (!(GetKeyState(VK_CONTROL) & 0x8000) && !(lp & (1L << 30))) {
            switch (wp) {
            case 'M': use_tool(hwnd, pic, TOOL_DETAILS); return 0;
            case 'E': use_tool(hwnd, pic, TOOL_EDIT); return 0;
            case VK_TAB:
                if (GetCursorPos(&point) && ScreenToClient(hwnd, &point))
                    copy_probe(hwnd, pic, viewer_probe(pic, image_area(hwnd, pic), point),
                               (GetKeyState(VK_SHIFT) & 0x8000) != 0);
                return 0;
            case 'P': use_tool(hwnd, pic, TOOL_PIN); return 0;
            case 'L': use_tool(hwnd, pic, TOOL_RULER); return 0;
            case 'Q': use_tool(hwnd, pic, TOOL_QR); return 0;
            case 'I': inspect_mode(hwnd, pic, PICK_PIXEL); return 0;
            case 'T': inspect_mode(hwnd, pic, PICK_TEXT); return 0;
            case 'A': inspect_mode(hwnd, pic, PICK_MEAN); return 0;
            case 'C': inspect_mode(hwnd, pic, CONTRAST); return 0;
            }
        }
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            if (wp == 'A' && ocr.result && ocr.result->count && !pic->inspect.mode) {
                viewer_command(hwnd, pic, CMD_SELECT_TEXT);
                return 0;
            }
            if (wp == 'C') {
                if (GetKeyState(VK_SHIFT) & 0x8000) {
                    if (!(lp & (1L << 30))) use_tool(hwnd, pic, TOOL_COPY);
                } else viewer_command(hwnd, pic, CMD_COPY_RESULT);
                return 0;
            }
        }
        if (wp == 'R') { use_tool(hwnd, pic, TOOL_ROTATE); return 0; }
        if (wp == '1') { use_tool(hwnd, pic, TOOL_ACTUAL); return 0; }
        if (wp == '0') { use_tool(hwnd, pic, TOOL_FIT); return 0; }
        if (wp == VK_OEM_PLUS || wp == VK_ADD) { use_tool(hwnd, pic, TOOL_IN); return 0; }
        if (wp == VK_OEM_MINUS || wp == VK_SUBTRACT) { use_tool(hwnd, pic, TOOL_OUT); return 0; }
        break;
    case WM_DESTROY:
        dismiss_tip(hwnd, &pic->tools.tip);
        if (pic->tools.tip.window) DestroyWindow(pic->tools.tip.window);
        stop_strip(hwnd);
        stop_feedback(hwnd, &pic->tools);
        free(qr.result);
        qr.result = NULL;
        KillTimer(hwnd, gif_timer);
        KillTimer(hwnd, ocr_timer);
        KillTimer(hwnd, ocr_progress_timer);
        free_ocr(ocr.result);
        ocr.result = NULL;
        ocr.anchor.word = -1;
        if (gallery.wake) pp_win_gallery_stop();
        release_overlay(&pic->overlay);
        release_status_fonts(&pic->bar);
        native_unload_fonts(&viewer_fonts);
        RemovePropW(hwnd, L"Picarina.FirstPaint");
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void prepare_first_frame(HWND hwnd, Picture *pic, const wchar_t *path) {
    read_stats(pic, path, pic->title);
    status_dpi(&pic->bar, pic->bar.dpi);
    pic->tools.format = read_color_format(HKEY_CURRENT_USER);
    pic->ruler_level = 5;
    toolbar_layout(hwnd, pic);
    gallery.preview = current_thumbnail(pic);
}

static int show_picture(const wchar_t *path, Picture *pic, const MONITORINFO *monitor) {
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSW cls = {
        .style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS, .lpfnWndProc = viewer_proc,
        .hInstance = instance, .hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1)),
        .hCursor = LoadCursorW(NULL, IDC_ARROW), .lpszClassName = L"PicarinaViewer"
    };
    if (!RegisterClassW(&cls)) return -1;
    const wchar_t *title = path;
    for (const wchar_t *p = path; *p; ++p)
        if (*p == L'\\' || *p == L'/') title = p + 1;
    pic->title = title;
    pic->path = path;
    // Start directly on the target monitor. Creating an overlapped window
    // first would immediately discard its frame and redo layout at full size.
    pic->hidden = viewer_options.hide_controls;
    pic->fullscreen = viewer_options.fullscreen && pic->pixels && !IsRectEmpty(&monitor->rcMonitor);
    RECT r = pic->fullscreen ? monitor->rcMonitor : monitor->rcWork;
    HWND hwnd = CreateWindowExW(pic->fullscreen ? WS_EX_LAYERED : 0, cls.lpszClassName, title,
        pic->fullscreen ? WS_POPUP : WS_OVERLAPPEDWINDOW, r.left, r.top,
        pic->fullscreen ? r.right - r.left : 320, pic->fullscreen ? r.bottom - r.top : 200,
        NULL, NULL, instance, pic);
    if (!hwnd) return -1;
    // ShowWindow can synchronously publish a layered frame. The image,
    // controls, metadata and selected thumbnail must all be ready by then.
    pic->bar.dpi = GetDpiForWindow(hwnd);
    if (pic->pixels) {
        if (!pic->fullscreen) position_viewer(hwnd, pic);
        pic->scale = viewer_options.actual_size ? 1 : 0;
        prepare_first_frame(hwnd, pic, path);
        POINT point;
        if (GetCursorPos(&point) && ScreenToClient(hwnd, &point)) sample_at(hwnd, pic, point);
    } else position_viewer(hwnd, pic);
    BOOL on = TRUE;
    DwmSetWindowAttribute(hwnd, 20 /* immersive dark mode */, &on, sizeof(on));
    // Windows 11 can carry the toolbar surface up to the native caption.
    COLORREF caption = native_color(viewer_theme.card), border = native_color(viewer_theme.rim);
    DwmSetWindowAttribute(hwnd, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof(caption));
    DwmSetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof(border));
    DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &on, sizeof(on));
    gallery.origin = GetForegroundWindow();
    DragAcceptFiles(hwnd, TRUE);
    ShowWindow(hwnd, SW_SHOWNORMAL);
    viewer_redraw(hwnd, pic, NULL);
    if (pic->fullscreen) present_frame(hwnd, pic);
    else UpdateWindow(hwnd);
    if (pic->pixels && IsWindow(hwnd)) {
        start_gif(hwnd, pic);
        schedule_ocr(hwnd, pic);
        gallery.current_id = pic->bar.file_id;
        start_gallery(hwnd, path);
    }
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    free_thumbnail(&gallery.preview);
    return pic->pixels ? 1 : -1;
}

static WICBitmapTransformOptions jpeg_orientation(IWICBitmapFrameDecode *frame) {
    static const WICBitmapTransformOptions transforms[] = {
        0, 0, WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180,
        WICBitmapTransformFlipVertical, WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal,
        WICBitmapTransformRotate90, WICBitmapTransformRotate90 | WICBitmapTransformFlipVertical,
        WICBitmapTransformRotate270
    };
    IWICMetadataQueryReader *reader = NULL;
    UINT orientation = 0;
    if (SUCCEEDED(IWICBitmapFrameDecode_GetMetadataQueryReader(frame, &reader))) {
        PROPVARIANT value = {0};
        if (SUCCEEDED(IWICMetadataQueryReader_GetMetadataByName(reader, L"/app1/ifd/{ushort=274}", &value))
            && value.vt == VT_UI2 && value.uiVal < ARRAYSIZE(transforms)) orientation = value.uiVal;
        PropVariantClear(&value);
        IWICMetadataQueryReader_Release(reader);
    }
    return transforms[orientation];
}

// Decode straight into a top-down DIB. Release the decoder (and its file
// handle) before showing the window so the original can be moved or deleted.
static int decode_wic(IWICImagingFactory *factory, const wchar_t *path, Picture *pic, bool thumbnail, uint64_t preload_limit) {
    if (!factory) return 0;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapScaler *scaler = NULL;
    IWICBitmapFlipRotator *rotator = NULL;
    IWICFormatConverter *converter = NULL;
    GUID container;
    int status = 0;
#define TRY_WIC(expr) do { if (FAILED(expr)) goto done; } while (0)
    TRY_WIC(IWICImagingFactory_CreateDecoderFromFilename(factory, path, NULL, GENERIC_READ,
                            WICDecodeMetadataCacheOnDemand, &decoder));
    TRY_WIC(IWICBitmapDecoder_GetContainerFormat(decoder, &container));
    if (preload_limit && IsEqualGUID(&container, &GUID_ContainerFormatGif)) goto done;
    if (!thumbnail && IsEqualGUID(&container, &GUID_ContainerFormatGif) &&
        load_gif(path, decoder, pic)) {
        status = 2; // Already composited for the display.
        goto done;
    }
    TRY_WIC(IWICBitmapDecoder_GetFrame(decoder, 0, &frame));
    IWICBitmapSource *source = (IWICBitmapSource *)frame;
    UINT w, h;
    TRY_WIC(IWICBitmapSource_GetSize(source, &w, &h));
    if (!w || !h || (uint64_t)w * h > MAX_PIXELS) { status = -1; goto done; }
    if (preload_limit && (uint64_t)w * h > preload_limit) goto done;
    bool jpeg = IsEqualGUID(&container, &GUID_ContainerFormatJpeg);
    if (thumbnail && (w > 144 || h > 144)) {
        UINT longest = w > h ? w : h;
        UINT tw = MulDiv(w, 144, longest), th = MulDiv(h, 144, longest);
        TRY_WIC(IWICImagingFactory_CreateBitmapScaler(factory, &scaler));
        TRY_WIC(IWICBitmapScaler_Initialize(scaler, source, tw ? tw : 1, th ? th : 1,
                                           WICBitmapInterpolationModeLinear));
        source = (IWICBitmapSource *)scaler;
    }
    if (jpeg) {
        WICBitmapTransformOptions transform = jpeg_orientation(frame);
        if (transform) {
            TRY_WIC(IWICImagingFactory_CreateBitmapFlipRotator(factory, &rotator));
            TRY_WIC(IWICBitmapFlipRotator_Initialize(rotator, source, transform));
            source = (IWICBitmapSource *)rotator;
        }
    }
    TRY_WIC(IWICBitmapSource_GetSize(source, &w, &h));
    TRY_WIC(IWICImagingFactory_CreateFormatConverter(factory, &converter));
    TRY_WIC(IWICFormatConverter_Initialize(converter, source, &GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom));
    pic->pixels = malloc(w * h * 4);
    if (!pic->pixels) { status = -1; goto done; }
    TRY_WIC(IWICFormatConverter_CopyPixels(converter, NULL, w * 4, w * h * 4, pic->pixels));
    pic->w = w;
    pic->h = h;
    static const struct { const GUID *id; const wchar_t *label; } formats[] = {
        {&GUID_ContainerFormatJpeg, L"JPEG"}, {&GUID_ContainerFormatPng, L"PNG"},
        {&GUID_ContainerFormatBmp, L"BMP"}, {&GUID_ContainerFormatTiff, L"TIFF"},
        {&GUID_ContainerFormatGif, L"GIF"}, {&GUID_ContainerFormatIco, L"ICO"},
        {&GUID_ContainerFormatWebp, L"WebP"}
    };
    for (unsigned i = 0; i < ARRAYSIZE(formats); ++i) {
        if (IsEqualGUID(&container, formats[i].id)) {
            wcscpy_s(pic->bar.format, ARRAYSIZE(pic->bar.format), formats[i].label);
            break;
        }
    }
    status = jpeg ? 2 : 1;
done:
#undef TRY_WIC
    if (converter) IWICFormatConverter_Release(converter);
    if (rotator) IWICBitmapFlipRotator_Release(rotator);
    if (scaler) IWICBitmapScaler_Release(scaler);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    return status;
}

#ifdef PP_CHROME_ATLAS
// Only the standalone viewer's UI thread requests a software surface.
// The host retains its backend across resizes and a Blood codec fallback.
static _Thread_local bool viewer_active;

bool pp_win_viewer_active(void) { return viewer_active; }

// Open the Blood surface and load its fonts while WIC decodes the image.
// No window, desktop pixels or message loop are needed for this first call.
static void prepare_viewer_controls(void) {
    register_viewer_fonts();
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return;
    BloodPaint ui;
    bp_begin(&ui, (RECT){0, 0, 64, 32}, native_color(viewer_theme.floating));
    bp_text(&ui, ui.bounds, L"100%", native_color(viewer_theme.text),
            viewer_font_px(GetDpiForSystem(), true), true, DT_CENTER);
    bp_finish(&ui, dc);
    DeleteDC(dc);
}
#endif

static int view(const uint8_t *path, size_t len, Picture pic, bool native) {
    if (!len || len > INT_MAX) return -1;
    wchar_t *name = calloc(len + 1, sizeof(*name));
    if (!name) return -1;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)path, len, name, len)) {
        free(name);
        return -1;
    }
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    POINT cursor = {0};
    GetCursorPos(&cursor);
    MONITORINFO monitor = {.cbSize = sizeof(monitor)};
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &monitor);
    pic.owned = native;
    int status;
#ifdef PP_CHROME_ATLAS
    viewer_active = true;
    HANDLE done = native && gallery.wake ? CreateEventW(NULL, FALSE, FALSE, NULL) : NULL;
    if (done) {
        // The worker borrows the path and picture until it signals completion.
        FirstDecode first = {name, &pic, done, 0};
        gallery.first = &first;
        if (SetEvent(gallery.wake)) {
            prepare_viewer_controls();
            WaitForSingleObject(done, INFINITE);
            status = first.status;
        } else {
            gallery.first = NULL;
            status = prepare_local_image(name, &pic, native);
        }
        CloseHandle(done);
    } else
#endif
    {
        status = prepare_local_image(name, &pic, native);
    }
    if (status != 0) {
        HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        status = show_picture(name, &pic, &monitor);
        free_gif(pic.gif);
        if (SUCCEEDED(init)) CoUninitialize();
    }
#ifdef PP_CHROME_ATLAS
    viewer_active = false;
#endif
    free(pic.source);
    if (pic.owned) free(pic.pixels);
    free(name);
    return status;
}

int32_t pp_win_view_file(const uint8_t *path, size_t len) {
    return view(path, len, (Picture){0}, true);
}

int32_t pp_win_view_pixels(const uint8_t *path, size_t len, uint8_t *rgba, size_t size,
                           uint32_t w, uint32_t h, const uint8_t *label, size_t label_len) {
    if ((uint64_t)w * h > MAX_PIXELS || size != (uint64_t)w * h * 4) return -1;
    Picture pic = {.w = w, .h = h, .pixels = size ? rgba : NULL};
    if (label_len && label_len < ARRAYSIZE(pic.bar.format))
        MultiByteToWideChar(CP_UTF8, 0, (const char *)label, (int)label_len,
                            pic.bar.format, ARRAYSIZE(pic.bar.format) - 1);
    return view(path, len, pic, false);
}
