// One worker owns directory enumeration and decoding. The UI owns the
// filmstrip cache. Only the most recent selection needs a full decode.
#include "viewer_types.h"

#define WM_FOLDER_READY (WM_APP + 201)
#define WM_IMAGE_READY  (WM_APP + 202)
#define THUMB_SLOTS 128

typedef struct {
    int item;
    BYTE *pixels;
    int w, h;
} Thumbnail;

typedef struct { wchar_t *path; FILETIME modified; } GalleryFile;

static struct {
    HANDLE wake;
    HWND hwnd;
    volatile LONG stop, request;
    void *volatile delivery;
    int job;
    wchar_t *path;
    GalleryFile *files;
    int count, initial;
    // Everything below here belongs to the UI thread.
    int total, active, wanted, hover, pressed;
    int wheel;
    bool busy;
    Thumbnail preview, cache[THUMB_SLOTS];
} gallery = {.hover = -1, .pressed = -1};

// The first tile comes from the image already in memory. No second file
// read or folder scan is needed to draw the initial filmstrip.
static Thumbnail current_thumbnail(const Picture *pic) {
    UINT longest = pic->w > pic->h ? pic->w : pic->h;
    double scale = fmin(1.0, 144.0 / longest);
    int w = (int)fmax(1, round(pic->w * scale));
    int h = (int)fmax(1, round(pic->h * scale));
    BYTE *pixels = malloc(w * h * 4);
    if (!pixels) return (Thumbnail){0};
    for (int y = 0; y < h; ++y) {
        UINT sy = (UINT)(((uint64_t)y * 2 + 1) * pic->h / (2 * h));
        for (int x = 0; x < w; ++x) {
            UINT sx = (UINT)(((uint64_t)x * 2 + 1) * pic->w / (2 * w));
            memcpy(pixels + 4 * (y * w + x), pic->pixels + 4 * (sy * pic->w + sx), 4);
        }
    }
    return (Thumbnail){1, pixels, w, h};
}

int32_t pp_win_gallery_init(void) {
    gallery.wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    return gallery.wake != NULL;
}

void pp_win_gallery_stop(void) {
    InterlockedExchange(&gallery.stop, 1);
    SetEvent(gallery.wake);
}

void pp_win_gallery_close(void) {
    for (int i = 0; i < gallery.count; ++i) free(gallery.files[i].path);
    for (int i = 0; i < THUMB_SLOTS; ++i) free(gallery.cache[i].pixels);
    free(gallery.files);
    free(gallery.path);
    CloseHandle(gallery.wake);
}

static const wchar_t *file_title(const wchar_t *file) {
    const wchar_t *slash = wcsrchr(file, L'\\');
    return slash ? slash + 1 : file;
}

static int compare_files(const void *a, const void *b) {
    const GalleryFile *first = a, *second = b;
    int time = CompareFileTime(&first->modified, &second->modified);
    if (time) return time;
    const wchar_t *left = file_title(first->path);
    const wchar_t *right = file_title(second->path);
    int order = CompareStringEx(LOCALE_NAME_USER_DEFAULT, SORT_DIGITSASNUMBERS | NORM_IGNORECASE,
                                left, -1, right, -1, NULL, NULL, 0);
    return order && order != CSTR_EQUAL ? order - CSTR_EQUAL : wcscmp(left, right);
}

static void scan_folder(void) {
    ViewerTypes types = {0};
    viewer_types(&types);
    const wchar_t *title = file_title(gallery.path);
    size_t directory = title - gallery.path;
    wchar_t *pattern = _wcsdup(gallery.path);
    if (!pattern || !*title || gallery.stop) { free(pattern); return; }
    pattern[directory] = L'*';
    pattern[directory + 1] = 0;
    WIN32_FIND_DATAW data;
    HANDLE files = FindFirstFileExW(pattern, FindExInfoBasic, &data, FindExSearchNameMatch, NULL, 0);
    free(pattern);
    if (files == INVALID_HANDLE_VALUE) return;
    int capacity = 0;
    do {
        if (gallery.stop) break;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const wchar_t *ext = wcsrchr(data.cFileName, L'.');
        bool current = !_wcsicmp(data.cFileName, title);
        if (!current && (!ext || !viewer_has(&types, ext) ||
            (data.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)))) continue;
        if (gallery.count == capacity) {
            capacity = capacity ? capacity * 2 : 64;
            GalleryFile *next = realloc(gallery.files, (size_t)capacity * sizeof(*next));
            if (!next) break;
            gallery.files = next;
        }
        size_t tail = wcslen(data.cFileName) + 1;
        wchar_t *path = malloc((directory + tail) * sizeof(wchar_t));
        if (!path) break;
        wmemcpy(path, gallery.path, directory);
        wmemcpy(path + directory, data.cFileName, tail);
        gallery.files[gallery.count++] = (GalleryFile){path, data.ftLastWriteTime};
    } while (FindNextFileW(files, &data));
    FindClose(files);
    if (!gallery.count || gallery.stop) return;
    qsort(gallery.files, gallery.count, sizeof(*gallery.files), compare_files);
    for (int i = 0; i < gallery.count; ++i) {
        if (!_wcsicmp(gallery.files[i].path, gallery.path)) {
            gallery.initial = i;
            if (!gallery.stop) SendMessageW(gallery.hwnd, WM_FOLDER_READY, 0, 0);
            break;
        }
    }
}

static void deliver_image(Picture *image) {
    if (!gallery.stop) {
        if (gallery.job > 0 && image->pixels) {
            const wchar_t *file = gallery.files[gallery.job - 1].path;
            read_stats(image, file, file_title(file));
        }
        // The worker owns this stack frame until the synchronous notification
        // returns. Never take pointers or array indices from window messages.
        InterlockedExchangePointer(&gallery.delivery, image);
        SendMessageW(gallery.hwnd, WM_IMAGE_READY, 0, 0);
        InterlockedExchangePointer(&gallery.delivery, NULL);
    }
    // The window takes the buffers it wants before returning.
    free(image->pixels);
    free(image->source);
    free_gif(image->gif);
}

// A positive job is a selection, a negative job is a thumbnail. Return
// the signed UTF-8 path length to Blood only when WIC has no decoder.
int32_t pp_win_gallery_next(uint8_t *path, size_t cap) {
    while (WaitForSingleObject(gallery.wake, INFINITE) == WAIT_OBJECT_0 && !gallery.stop) {
        if (!gallery.files) { scan_folder(); continue; }
        int job = InterlockedExchange(&gallery.request, 0);
        if (!job) continue;
        gallery.job = job;
        const wchar_t *file = gallery.files[abs(job) - 1].path;
        Picture image = {0};
        DWORD attr = GetFileAttributesW(file);
        // Browsing past a cloud placeholder must not download the file.
        bool offline = job < 0 && (attr & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS));
        int status = offline ? -1 : decode_wic(file, &image, job < 0);
        if (status == 1) prepare_pixels(&image, false);
        if (status == 0) {
            free(image.pixels);
            image.pixels = NULL;
            int n = WideCharToMultiByte(CP_UTF8, 0, file, (int)wcslen(file), (char *)path, (int)cap, NULL, NULL);
            if (n) return job < 0 ? -n : n;
        }
        deliver_image(&image);
    }
    return 0;
}

void pp_win_gallery_supply(const uint8_t *rgba, size_t size, uint32_t w, uint32_t h,
                           const uint8_t *label, size_t len) {
    Picture image = {0};
    if (!gallery.stop && size && (uint64_t)w * h <= MAX_PIXELS && size == (uint64_t)w * h * 4 &&
        (image.pixels = malloc(size))) {
        memcpy(image.pixels, rgba, size);
        image.w = w;
        image.h = h;
        if (len && len < ARRAYSIZE(image.bar.format))
            MultiByteToWideChar(CP_UTF8, 0, (const char *)label, (int)len, image.bar.format, ARRAYSIZE(image.bar.format) - 1);
        prepare_pixels(&image, true);
    }
    deliver_image(&image);
}

static void start_gallery(HWND hwnd, const wchar_t *path) {
    if (!gallery.wake) return;
    DWORD n = GetFullPathNameW(path, 0, NULL, NULL);
    if (!n) return;
    gallery.path = calloc(n, sizeof(wchar_t));
    if (!gallery.path) return;
    DWORD written = GetFullPathNameW(path, n, gallery.path, NULL);
    if (!written || written >= n) return;
    gallery.hwnd = hwnd;
    SetEvent(gallery.wake);
}

static RECT strip_rect(HWND hwnd, const Picture *pic) {
    RECT r = image_area(hwnd, pic);
    r.top = r.bottom;
    r.bottom += dp(pic, 82);
    return r;
}

// Lay out neighbours relative to the selection, leaving unused slots
// empty at the folder edges. Never keep a separate scroll position.
static int strip_radius(RECT r, const Picture *pic) {
    int slots = (r.right - dp(pic, 96)) / dp(pic, 86);
    if (slots > THUMB_SLOTS) slots = THUMB_SLOTS;
    return slots > 1 ? (slots - 1) / 2 : 0;
}

static int tile_at(RECT r, const Picture *pic, POINT point) {
    if (pic->inspect.mode || !gallery.total || !PtInRect(&r, point)) return -1;
    if (point.x < dp(pic, 46)) return -2;
    if (point.x >= r.right - dp(pic, 46)) return -3;
    int step = dp(pic, 86), radius = strip_radius(r, pic);
    int x = point.x - (r.right / 2 - step / 2 - radius * step);
    if (x < 0 || x / step > 2 * radius) return -1;
    int index = gallery.wanted + (x / step - radius);
    return index >= 0 && index < gallery.total ? index : -1;
}

static void gallery_request(int job) {
    gallery.busy = true;
    InterlockedExchange(&gallery.request, job);
    SetEvent(gallery.wake);
}

static void refresh_strip(HWND hwnd, Picture *pic) {
    RECT r = strip_rect(hwnd, pic);
    viewer_redraw(hwnd, pic, &r);
    if (gallery.busy) return;
    // Decode the centre first, then alternate left and right.
    int radius = strip_radius(r, pic);
    for (int i = 0; i <= 2 * radius; ++i) {
        int index = gallery.wanted + (i % 2 ? -(i + 1) / 2 : i / 2);
        if (index < 0 || index >= gallery.total) continue;
        if (gallery.cache[index % THUMB_SLOTS].item != index + 1) {
            gallery_request(-index - 1);
            break;
        }
    }
}

static void select_file(HWND hwnd, Picture *pic, int index) {
    if (index < 0 || index >= gallery.total || index == gallery.wanted) return;
    gallery.wanted = index;
    gallery.hover = -1;
    if (index != gallery.active) gallery_request(index + 1);
    refresh_strip(hwnd, pic);
}

static void scroll_gallery(HWND hwnd, Picture *pic, int delta) {
    gallery.wheel += delta;
    int steps = gallery.wheel / WHEEL_DELTA;
    if (!steps || !gallery.total) return;
    gallery.wheel %= WHEEL_DELTA;
    // Follow the latest requested file even if the decoder is still busy.
    int index = gallery.wanted + steps;
    if (index < 0) index = 0;
    if (index >= gallery.total) index = gallery.total - 1;
    select_file(hwnd, pic, index);
}

static void gallery_result(HWND hwnd, Picture *pic, int job, Picture *next) {
    gallery.busy = gallery.request != 0;
    if (job < 0) {
        Thumbnail *thumb = &gallery.cache[(-job - 1) % THUMB_SLOTS];
        free(thumb->pixels);
        *thumb = (Thumbnail){-job, next->pixels, (int)next->w, (int)next->h};
        next->pixels = NULL;
    } else if (job == gallery.wanted + 1) {
        if (!next->pixels) {
            gallery.wanted = gallery.active;
            toolbar_notice(hwnd, pic, L"Cannot open image");
        } else {
            if (pic->pin.active) toggle_pin(hwnd, pic);
            if (pic->inspect.mode) inspect_mode(hwnd, pic, BROWSE);
            gallery.active = job - 1;
            const wchar_t *file = gallery.files[gallery.active].path;
            const wchar_t *title = file_title(file);
            if (pic->owned) free(pic->pixels);
            free(pic->source);
            KillTimer(hwnd, gif_timer);
            free_gif(pic->gif);
            pic->gif = next->gif;
            next->gif = NULL;
            pic->owned = true;
            pic->pixels = next->pixels;
            pic->source = next->source;
            next->source = next->pixels = NULL;
            pic->w = next->w;
            pic->h = next->h;
            next->bar.dpi = pic->bar.dpi;
            next->bar.font = pic->bar.font;
            next->bar.strong = pic->bar.strong;
            pic->bar = next->bar;
            start_gif(hwnd, pic);
            schedule_ocr(hwnd, pic);
            pic->scale = pic->dx = pic->dy = 0;
            pic->tools.sampled = false;
            pic->tools.notice = NULL;
            toolbar_layout(hwnd, pic);
            pic->title = title;
            SetWindowTextW(hwnd, title);
            // Fast scrolling may outrun the thumbnail queue. Seed the
            // selected tile from the decoded image instead of reading it twice.
            Thumbnail *selected = &gallery.cache[gallery.active % THUMB_SLOTS];
            if (selected->item != job || !selected->pixels) {
                free(selected->pixels);
                *selected = current_thumbnail(pic);
                selected->item = job;
            }
            POINT cursor;
            if (GetCursorPos(&cursor) && ScreenToClient(hwnd, &cursor)) sample_at(hwnd, pic, cursor);
            viewer_redraw(hwnd, pic, NULL);
        }
    }
    refresh_strip(hwnd, pic);
}

static void draw_gallery(HDC dc, RECT strip, const Picture *pic) {
    const COLORREF base = native_color(viewer_theme.deep);
    HBRUSH brush = GetStockObject(DC_BRUSH);
    SetDCBrushColor(dc, base);
    FillRect(dc, &strip, brush);
    if (!gallery.total && !gallery.preview.pixels) return;
    SelectObject(dc, GetStockObject(NULL_PEN));
    SelectObject(dc, brush);
    SelectObject(dc, pic->bar.font);
    SetBkMode(dc, TRANSPARENT);
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, NULL);
    int middle = (strip.top + strip.bottom) / 2;
    int step = dp(pic, 86), radius = strip_radius(strip, pic);
    int tw = dp(pic, 76), th = dp(pic, 58), gap = dp(pic, 2);
    int first = gallery.wanted - radius, last = gallery.wanted + radius;
    if (first < 0) first = 0;
    if (last >= gallery.total) last = gallery.total ? gallery.total - 1 : 0;
    for (int index = first; index <= last; ++index) {
        Thumbnail *thumb = gallery.total ? &gallery.cache[index % THUMB_SLOTS] : &gallery.preview;
        int left = (strip.right - tw) / 2 + (index - gallery.wanted) * step;
        int top = middle - th / 2;
        RECT tile = {left, top, left + tw, top + th};
        if (!RectVisible(dc, &tile)) continue;
        if (index == gallery.wanted || index == gallery.hover) {
            SetDCBrushColor(dc, native_color(index == gallery.wanted ? viewer_theme.accent : viewer_theme.muted));
            RoundRect(dc, left - gap, top - gap, tile.right + gap, tile.bottom + gap, dp(pic, 16), dp(pic, 16));
        }
        int corner = dp(pic, 12);
        HRGN mask = CreateRoundRectRgn(left, top, tile.right + 1, tile.bottom + 1, corner, corner);
        int clip = SaveDC(dc);
        ExtSelectClipRgn(dc, mask, RGN_AND);
        DeleteObject(mask);
        if (thumb->item == index + 1 && thumb->pixels) {
            double scale = fmax((double)tw / thumb->w, (double)th / thumb->h);
            int w = (int)round(tw / scale), h = (int)round(th / scale);
            if (!w) w = 1;
            if (!h) h = 1;
            BITMAPINFO info = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER),
                .biWidth = thumb->w, .biHeight = -h, .biPlanes = 1, .biBitCount = 32}};
            StretchDIBits(dc, left, top, tw, th, (thumb->w - w) / 2, 0, w, h,
                          thumb->pixels + 4 * thumb->w * ((thumb->h - h) / 2), &info, DIB_RGB_COLORS, SRCCOPY);
        } else {
            SetDCBrushColor(dc, native_color(viewer_theme.card));
            FillRect(dc, &tile, brush);
            SetTextColor(dc, native_color(viewer_theme.muted));
            const wchar_t *ext = wcsrchr(gallery.files[index].path, L'.');
            if (ext) DrawTextW(dc, ext + 1, -1, &tile, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        }
        RestoreDC(dc, clip);
    }
    for (int i = 0; i < 2; ++i) {
        int x = i ? strip.right - dp(pic, 23) : dp(pic, 23);
        bool enabled = i ? gallery.wanted + 1 < gallery.total : gallery.wanted > 0;
        COLORREF color = native_color(!enabled ? viewer_theme.key_rim :
                                     gallery.hover == -2 - i ? viewer_theme.tint : viewer_theme.secondary);
        draw_mask(dc, i ? icon_right_fill : icon_left_fill, x, middle, dp(pic, 22), color, base);
    }
}

static void paint_gallery(HDC dc, RECT strip, const Picture *pic) {
    // The fullscreen overlay is already buffered. In a normal window, never
    // expose the intermediate empty strip while laying out the thumbnails.
    if (!pic->fullscreen) {
        int height = strip.bottom - strip.top;
        HDC buffer = CreateCompatibleDC(dc);
        HBITMAP bitmap = CreateCompatibleBitmap(dc, strip.right, height);
        if (buffer && bitmap) {
            HGDIOBJ old = SelectObject(buffer, bitmap);
            RECT local = {0, 0, strip.right, height};
            draw_gallery(buffer, local, pic);
            BitBlt(dc, 0, strip.top, strip.right, height, buffer, 0, 0, SRCCOPY);
            SelectObject(buffer, old);
        }
        if (bitmap) DeleteObject(bitmap);
        if (buffer) DeleteDC(buffer);
        if (buffer && bitmap) return;
    }
    int saved = SaveDC(dc);
    draw_gallery(dc, strip, pic);
    RestoreDC(dc, saved);
}
