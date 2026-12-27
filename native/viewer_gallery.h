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

typedef struct {
    union { uint64_t modified; const char *key; };
    uint32_t name_offset;
    uint16_t name_len;
    bool current;
} GalleryFile;

static int prepare_first_image(IWICImagingFactory *factory, const wchar_t *path, Picture *pic, bool native) {
    int status = native ? decode_wic(factory, path, pic, false) : 1;
    if (status == 1 && !prepare_pixels(pic, !native)) {
        if (pic->owned) free(pic->pixels);
        pic->pixels = NULL;
        return -1;
    }
    return status;
}

static int prepare_local_image(const wchar_t *path, Picture *pic, bool native) {
    IWICImagingFactory *factory = native ? open_imaging() : NULL;
    int status = prepare_first_image(factory, path, pic, native);
    close_imaging(factory);
    return status;
}

#ifdef PP_CHROME_ATLAS
typedef struct {
    const wchar_t *path;
    Picture *pic;
    HANDLE done;
    int status;
} FirstDecode;
#endif

static struct {
#ifdef PP_CHROME_ATLAS
    FirstDecode *first;
#endif
    HANDLE wake;
    HWND hwnd;
    volatile LONG stop, request;
    void *volatile delivery;
    int job;
    bool scanned;
    wchar_t *path;
    size_t dir_len;
    GalleryFile *files;
    wchar_t *names;
    int count, initial;
    // Everything below here belongs to the UI thread.
    int total, active, wanted, hover, pressed;
    int wheel;
    bool busy;
    Thumbnail preview, cache[THUMB_SLOTS];
} gallery = {.hover = -1, .pressed = -1};

static inline const wchar_t *gallery_name(int index) {
    return gallery.names + gallery.files[index].name_offset;
}

static bool gallery_full_path(int index, wchar_t *buf, size_t cap, wchar_t **heap_out, const wchar_t **out) {
    *heap_out = NULL;
    size_t dir = gallery.dir_len;
    size_t len = gallery.files[index].name_len;
    if (dir > SIZE_MAX / sizeof(wchar_t) - len - 1 || dir > INT_MAX - len) return false;
    size_t need = dir + len + 1;
    wchar_t *dst = buf;
    if (need > cap) {
        dst = malloc(need * sizeof(wchar_t));
        if (!dst) return false;
        *heap_out = dst;
    }
    wmemcpy(dst, gallery.path, dir);
    wmemcpy(dst + dir, gallery.names + gallery.files[index].name_offset, len + 1);
    *out = dst;
    return true;
}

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
    if (gallery.wake) SetEvent(gallery.wake);
}

void pp_win_gallery_close(void) {
    for (int i = 0; i < THUMB_SLOTS; ++i) free(gallery.cache[i].pixels);
    free(gallery.files);
    free(gallery.names);
    free(gallery.path);
    if (gallery.wake) CloseHandle(gallery.wake);
    memset(&gallery, 0, sizeof(gallery));
    gallery.hover = -1;
    gallery.pressed = -1;
}

static const wchar_t *file_title(const wchar_t *file) {
    const wchar_t *slash = wcsrchr(file, L'\\');
    return slash ? slash + 1 : file;
}

static int compare_modified(const void *a, const void *b) {
    const GalleryFile *x = a, *y = b;
    return (x->modified > y->modified) - (x->modified < y->modified);
}

static int compare_names(const void *a, const void *b) {
    const GalleryFile *x = a, *y = b;
    const wchar_t *left = gallery.names + x->name_offset, *right = gallery.names + y->name_offset;
    int order = CompareStringEx(LOCALE_NAME_USER_DEFAULT, SORT_DIGITSASNUMBERS | NORM_IGNORECASE,
                                left, -1, right, -1, NULL, NULL, 0);
    return order && order != CSTR_EQUAL ? order - CSTR_EQUAL : wcscmp(left, right);
}

static int compare_keys(const void *a, const void *b) {
    const GalleryFile *x = a, *y = b;
    int order = strcmp(x->key, y->key);
    return order ? order : wcscmp(gallery.names + x->name_offset, gallery.names + y->name_offset);
}

static void sort_name_run(GalleryFile *run, int count) {
    // Only equal timestamps share this scratch space. Restore the common
    // timestamp even if Windows cannot produce a complete set of keys.
    enum { KEY_LIMIT = 2 * 1024 * 1024 };
    int capacity = count > KEY_LIMIT / 40 ? KEY_LIMIT : count * 40;
    char *keys = count >= 64 ? malloc(capacity) : NULL;
    uint64_t modified = run[0].modified;
    int used = 0, i = 0;
    while (keys && i < count && used < capacity && !gallery.stop) {
        int len = LCMapStringEx(LOCALE_NAME_USER_DEFAULT, LCMAP_SORTKEY | SORT_DIGITSASNUMBERS | NORM_IGNORECASE,
                                gallery.names + run[i].name_offset, -1, (LPWSTR)(keys + used),
                                capacity - used, NULL, NULL, 0);
        if (!len) break;
        run[i++].key = keys + used;
        used += (len + 1) & ~1;
    }
    if (!gallery.stop) qsort(run, count, sizeof(*run), i == count ? compare_keys : compare_names);
    if (keys) {
        for (int j = 0; j < count; ++j) run[j].modified = modified;
    }
    free(keys);
}

static void sort_gallery_files(void) {
    if (gallery.count < 2 || gallery.stop) return;
    for (int i = 1; i < gallery.count; ++i) {
        if (gallery.files[i - 1].modified > gallery.files[i].modified) {
            qsort(gallery.files, gallery.count, sizeof(*gallery.files), compare_modified);
            break;
        }
    }
    for (int i = 0, j; i < gallery.count && !gallery.stop; i = j) {
        j = i + 1;
        while (j < gallery.count && gallery.files[j].modified == gallery.files[i].modified) ++j;
        if (j - i > 1) sort_name_run(gallery.files + i, j - i);
    }
}

static void scan_folder(void) {
    ViewerTypes types = {0};
    viewer_types(&types);
    // Cache both hits and misses for repeated extensions in mixed folders.
    struct { wchar_t ext[17]; bool supported; } cache[64] = {0};
    const wchar_t *title = file_title(gallery.path);
    size_t directory = (size_t)(title - gallery.path);
    gallery.dir_len = directory;
    size_t title_len = wcslen(title);
    if (!title_len || gallery.stop) return;

    wchar_t *pattern = _wcsdup(gallery.path);
    if (!pattern) return;
    pattern[directory] = L'*';
    pattern[directory + 1] = 0;
    WIN32_FIND_DATAW data;
    HANDLE files = FindFirstFileExW(pattern, FindExInfoBasic, &data, FindExSearchNameMatch, NULL,
                                    FIND_FIRST_EX_LARGE_FETCH);
    if (files == INVALID_HANDLE_VALUE && !gallery.stop)
        files = FindFirstFileExW(pattern, FindExInfoBasic, &data, FindExSearchNameMatch, NULL, 0);
    free(pattern);
    if (files == INVALID_HANDLE_VALUE) return;

    size_t capacity = 0;
    size_t names_cap = 0, names_len = 0;
    do {
        if (gallery.stop) break;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        size_t name_len = wcslen(data.cFileName);
        bool current = name_len == title_len && !_wcsicmp(data.cFileName, title);
        if (!current) {
            if (data.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
            const wchar_t *ext = wcsrchr(data.cFileName, L'.');
            if (!ext || wcslen(ext) >= ARRAYSIZE(cache[0].ext)) continue;
            unsigned slot = (ext[1] * 31u + (ext[1] ? ext[2] : 0)) % ARRAYSIZE(cache);
            if (wcscmp(cache[slot].ext, ext)) {
                wcscpy_s(cache[slot].ext, ARRAYSIZE(cache[slot].ext), ext);
                cache[slot].supported = viewer_has(&types, ext);
            }
            if (!cache[slot].supported) continue;
        }
        size_t tail = name_len + 1;
        if (name_len > UINT16_MAX || names_len > UINT32_MAX - tail) break;
        if ((size_t)gallery.count == capacity) {
            size_t next_cap = capacity ? capacity * 2 : 128;
            if (next_cap > INT_MAX || next_cap > SIZE_MAX / sizeof(GalleryFile)) break;
            GalleryFile *next = realloc(gallery.files, (size_t)next_cap * sizeof(*next));
            if (!next) break;
            gallery.files = next;
            capacity = next_cap;
        }
        if (names_len + tail > names_cap) {
            if (names_cap > SIZE_MAX / sizeof(wchar_t) / 2) break;
            size_t next_cap = names_cap ? names_cap * 2 : 4096;
            wchar_t *next_names = realloc(gallery.names, next_cap * sizeof(wchar_t));
            if (!next_names) break;
            gallery.names = next_names;
            names_cap = next_cap;
        }
        wmemcpy(gallery.names + names_len, data.cFileName, tail);
        uint64_t mod = ((uint64_t)data.ftLastWriteTime.dwHighDateTime << 32) | data.ftLastWriteTime.dwLowDateTime;
        gallery.files[gallery.count++] = (GalleryFile){
            {mod}, (uint32_t)names_len, (uint16_t)name_len, current
        };
        names_len += tail;
    } while (FindNextFileW(files, &data));
    FindClose(files);
    if (!gallery.count || gallery.stop) return;

    // Trim geometric slack before publishing the immutable directory tables.
    if (capacity > (size_t)gallery.count) {
        GalleryFile *trimmed = realloc(gallery.files, (size_t)gallery.count * sizeof(*trimmed));
        if (trimmed) gallery.files = trimmed;
    }
    if (names_cap > names_len) {
        wchar_t *trimmed = realloc(gallery.names, names_len * sizeof(wchar_t));
        if (trimmed) gallery.names = trimmed;
    }

    sort_gallery_files();
    if (gallery.stop) return;

    for (int i = 0; i < gallery.count; ++i) {
        if (gallery.files[i].current) {
            gallery.initial = i;
            if (!gallery.stop) SendMessageW(gallery.hwnd, WM_FOLDER_READY, 0, 0);
            break;
        }
    }
}

static void deliver_image(Picture *image) {
    if (!gallery.stop) {
        if (gallery.job > 0 && image->pixels) {
            wchar_t stack_path[512];
            wchar_t *heap_path = NULL;
            const wchar_t *file = NULL;
            int idx = gallery.job - 1;
            if (gallery_full_path(idx, stack_path, ARRAYSIZE(stack_path), &heap_path, &file)) {
                read_stats(image, file, gallery_name(idx));
                free(heap_path);
            }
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
    // Keep the factory on this thread across neighbouring files. Release it
    // before returning to Blood, which can resume on a different thread.
    IWICImagingFactory *factory = open_imaging();
    int32_t result = 0;
    wchar_t stack_path[512];
    while (WaitForSingleObject(gallery.wake, INFINITE) == WAIT_OBJECT_0 && !gallery.stop) {
#ifdef PP_CHROME_ATLAS
        FirstDecode *first = gallery.first;
        if (first) {
            gallery.first = NULL;
            first->status = prepare_first_image(factory, first->path, first->pic, true);
            SetEvent(first->done);
            continue;
        }
#endif
        if (!gallery.scanned) {
            if (gallery.path) {
                gallery.scanned = true;
                scan_folder();
            }
            continue;
        }
        int job = InterlockedExchange(&gallery.request, 0);
        if (!job || job < -gallery.count || job > gallery.count) continue;
        gallery.job = job;
        int idx = abs(job) - 1;
        wchar_t *heap_path = NULL;
        const wchar_t *file = NULL;
        Picture image = {0};
        if (gallery_full_path(idx, stack_path, ARRAYSIZE(stack_path), &heap_path, &file)) {
            bool offline = false;
            if (job < 0) {
                DWORD attr = GetFileAttributesW(file);
                // Browsing past a cloud placeholder must not download the file.
                offline = attr == INVALID_FILE_ATTRIBUTES ||
                          (attr & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS));
            }
            int status = offline ? -1 : decode_wic(factory, file, &image, job < 0);
            if (status == 1 && !prepare_image(&image, NULL, job > 0, NULL)) {
                free(image.pixels);
                image.pixels = NULL;
            }
            if (status == 0) {
                free(image.pixels);
                image.pixels = NULL;
                int n = path && cap ? WideCharToMultiByte(CP_UTF8, 0, file, (int)(gallery.dir_len + gallery.files[idx].name_len),
                                            (char *)path, cap > INT_MAX ? INT_MAX : (int)cap, NULL, NULL) : 0;
                free(heap_path);
                if (n) {
                    result = job < 0 ? -n : n;
                    break;
                }
                deliver_image(&image);
                continue;
            }
            free(heap_path);
        }
        deliver_image(&image);
    }
    close_imaging(factory);
    return result;
}

void pp_win_gallery_supply(const uint8_t *rgba, size_t size, uint32_t w, uint32_t h,
                           const uint8_t *label, size_t len) {
    Picture image = {0};
    if (!gallery.stop && size && (uint64_t)w * h <= MAX_PIXELS && size == (uint64_t)w * h * 4 &&
        (image.pixels = malloc(size))) {
        image.w = w;
        image.h = h;
        if (len && len < ARRAYSIZE(image.bar.format))
            MultiByteToWideChar(CP_UTF8, 0, (const char *)label, (int)len, image.bar.format, ARRAYSIZE(image.bar.format) - 1);
        if (!prepare_image(&image, rgba, gallery.job > 0, NULL)) {
            free(image.pixels);
            image.pixels = NULL;
        }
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

static RECT gallery_tile(RECT strip, const Picture *pic, int index) {
    int w = dp(pic, 76), h = dp(pic, 58);
    int left = (strip.right - w) / 2 + (index - gallery.wanted) * dp(pic, 86);
    int top = (strip.top + strip.bottom) / 2 - h / 2;
    return (RECT){left, top, left + w, top + h};
}

static RECT gallery_tile_damage(RECT strip, const Picture *pic, int index) {
    RECT tile = gallery_tile(strip, pic, index);
    int margin = dp(pic, 2) + 1;
    InflateRect(&tile, margin, margin);
    IntersectRect(&tile, &strip, &tile);
    return tile;
}

static void redraw_gallery_item(HWND hwnd, Picture *pic, RECT strip, int index) {
    if (pic->inspect.mode || index == -1) return;
    if (index == -2) strip.right = dp(pic, 46);
    else if (index == -3) strip.left = strip.right - dp(pic, 46);
    else {
        if (index < 0 || index >= gallery.total || abs(index - gallery.wanted) > strip_radius(strip, pic)) return;
        strip = gallery_tile_damage(strip, pic, index);
        if (IsRectEmpty(&strip)) return;
    }
    viewer_redraw(hwnd, pic, &strip);
}

static void gallery_hover(HWND hwnd, Picture *pic, RECT strip, int tile) {
    if (gallery.hover == tile) return;
    int previous = gallery.hover;
    gallery.hover = tile;
    redraw_gallery_item(hwnd, pic, strip, previous);
    redraw_gallery_item(hwnd, pic, strip, tile);
}

static void refresh_strip_item(HWND hwnd, Picture *pic, int changed) {
    RECT r = strip_rect(hwnd, pic);
    if (changed >= 0) redraw_gallery_item(hwnd, pic, r, changed);
    else viewer_redraw(hwnd, pic, &r);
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

static void refresh_strip(HWND hwnd, Picture *pic) {
    refresh_strip_item(hwnd, pic, -1);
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
            toolbar_notice(hwnd, pic, tr_viewer_notice_cannot_open_image(pp_ui_lang()));
        } else {
            if (pic->pin.active) toggle_pin(hwnd, pic);
            if (pic->inspect.mode) inspect_mode(hwnd, pic, BROWSE);
            gallery.active = job - 1;
            const wchar_t *title = gallery_name(gallery.active);
            if (pic->owned) free(pic->pixels);
            free(pic->source);
            KillTimer(hwnd, gif_timer);
            free_gif(pic->gif);
            pic->gif = next->gif;
            next->gif = NULL;
            pic->owned = true;
            pic->pixels = next->pixels;
            pic->source = next->source;
            pic->blocks = next->blocks;
            next->source = next->pixels = NULL;
            next->blocks = NULL;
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
    refresh_strip_item(hwnd, pic, job < 0 ? -job - 1 : -1);
}

typedef struct { int left, right; double weight; } GalleryTap;

static GalleryTap gallery_tap(double fx, int width) {
    if (fx < 0) fx = 0;
    if (fx > width - 1) fx = width - 1;
    int x = (int)fx;
    return (GalleryTap){x * 4, (x + 1 < width ? x + 1 : x) * 4, fx - x};
}

// Center-crop and anti-alias directly into a row of the RGBA strip.
static void fill_thumbnail_tile(BYTE *out, int stride, const Thumbnail *thumb, int tw, int th, int tile_r,
                                bool has_ring, int gap, int ring_r, COLORREF base, COLORREF ring) {
    double scale = fmax((double)tw / thumb->w, (double)th / thumb->h);
    double src_w = tw / scale, src_h = th / scale;
    double sx0 = (thumb->w - src_w) * 0.5, sy0 = (thumb->h - src_h) * 0.5;
    float hx = tw * 0.5f, hy = th * 0.5f;
    float rad = fminf((float)tile_r, fminf(hx, hy));
    float ohx = hx + gap, ohy = hy + gap;
    float orad = fminf((float)ring_r, fminf(ohx, ohy));
    float base_bgr[3] = {(float)GetBValue(base), (float)GetGValue(base), (float)GetRValue(base)};
    float ring_bgr[3] = {(float)GetBValue(ring), (float)GetGValue(ring), (float)GetRValue(ring)};

    // Cache normal DPI widths. Unusually wide tiles can sample directly.
    GalleryTap taps[256];
    if (tw <= (int)ARRAYSIZE(taps)) {
        for (int x = 0; x < tw; ++x)
            taps[x] = gallery_tap(sx0 + (x + 0.5) * src_w / tw - 0.5, thumb->w);
    }

    for (int y = 0; y < th; ++y) {
        double fy = sy0 + (y + 0.5) * src_h / th - 0.5;
        if (fy < 0) fy = 0;
        if (fy > thumb->h - 1) fy = thumb->h - 1;
        int y0 = (int)fy, y1 = y0 + 1 < thumb->h ? y0 + 1 : y0;
        double wy = fy - y0;
        const BYTE *r0 = thumb->pixels + (size_t)y0 * thumb->w * 4;
        const BYTE *r1 = thumb->pixels + (size_t)y1 * thumb->w * 4;
        float dy = fabsf((y + 0.5f) - hy);
        float qy = dy - (hy - rad);
        BYTE *dst = out + (size_t)y * stride * 4;
        for (int x = 0; x < tw; ++x) {
            float cov = 1.0f;
            float dx = 0.0f;
            if (qy > 0.0f) {
                dx = fabsf((x + 0.5f) - hx);
                float qx = dx - (hx - rad);
                if (qx > 0.0f) {
                    float d = sqrtf(qx * qx + qy * qy) - rad;
                    cov = 0.5f - d;
                    if (cov < 0.0f) cov = 0.0f;
                    if (cov > 1.0f) cov = 1.0f;
                }
            }
            float bg[3] = {base_bgr[0], base_bgr[1], base_bgr[2]};
            if (cov < 1.0f && has_ring) {
                float oqx = dx - (ohx - orad), oqy = dy - (ohy - orad);
                float ocov = 1.0f;
                if (oqx > 0.0f && oqy > 0.0f) {
                    float od = sqrtf(oqx * oqx + oqy * oqy) - orad;
                    ocov = 0.5f - od;
                    if (ocov < 0.0f) ocov = 0.0f;
                    if (ocov > 1.0f) ocov = 1.0f;
                }
                for (int c = 0; c < 3; ++c) bg[c] = base_bgr[c] + (ring_bgr[c] - base_bgr[c]) * ocov;
            }
            if (cov <= 0.0f) {
                dst[2] = (BYTE)(bg[0] + 0.5f);
                dst[1] = (BYTE)(bg[1] + 0.5f);
                dst[0] = (BYTE)(bg[2] + 0.5f);
                dst[3] = 255;
                dst += 4;
                continue;
            }
            GalleryTap tap = tw <= (int)ARRAYSIZE(taps) ? taps[x] :
                             gallery_tap(sx0 + (x + 0.5) * src_w / tw - 0.5, thumb->w);
            const BYTE *p00 = r0 + tap.left, *p10 = r0 + tap.right;
            const BYTE *p01 = r1 + tap.left, *p11 = r1 + tap.right;
            double wx = tap.weight;
            for (int c = 0; c < 3; ++c) {
                double top_v = p00[c] + (p10[c] - p00[c]) * wx;
                double bot_v = p01[c] + (p11[c] - p01[c]) * wx;
                float fg = (float)(top_v + (bot_v - top_v) * wy);
                dst[2 - c] = (BYTE)(bg[c] + (fg - bg[c]) * cov + 0.5f);
            }
            dst[3] = 255;
            dst += 4;
        }
    }
}

static void paint_gallery(HDC dc, RECT strip, const Picture *pic) {
    const COLORREF base = native_color(viewer_theme.deep);
    // A decoded neighbour only replaces one placeholder. Keep the original
    // strip coordinates for layout and limit the scratch surface to that tile.
    RECT panel = strip, clip;
    if (gallery.total && GetClipBox(dc, &clip) == SIMPLEREGION && clip.right - clip.left <= dp(pic, 86)) {
        POINT center = {(clip.left + clip.right) / 2, (clip.top + clip.bottom) / 2};
        int index = tile_at(strip, pic, center);
        if (index >= 0) {
            RECT damage = gallery_tile_damage(strip, pic, index);
            Thumbnail *thumb = &gallery.cache[index % THUMB_SLOTS];
            if (thumb->item == index + 1 && thumb->pixels && EqualRect(&clip, &damage)) panel = clip;
        }
    }
    BloodPaint ui = {0};
    bp_begin(&ui, panel, base);
    if (!gallery.total && !gallery.preview.pixels) {
        (void)bp_finish(&ui, dc);
        return;
    }
    int middle = (strip.top + strip.bottom) / 2;
    int radius = strip_radius(strip, pic);
    int tw = dp(pic, 76), th = dp(pic, 58), gap = dp(pic, 2);
    int ring_radius = dp(pic, 8), tile_radius = dp(pic, 6);
    int font_px = viewer_font_px(pic->bar.dpi, false);
    int first = gallery.wanted - radius, last = gallery.wanted + radius;
    if (first < 0) first = 0;
    if (last >= gallery.total) last = gallery.total ? gallery.total - 1 : 0;
    // Queue all rings first, then batch visible thumbnails in one upload.
    // The transparent gaps preserve the rings and placeholder labels.
    RECT span = {0};
    int loaded[THUMB_SLOTS], count = 0;
    for (int index = first; index <= last; ++index) {
        Thumbnail *thumb = gallery.total ? &gallery.cache[index % THUMB_SLOTS] : &gallery.preview;
        RECT tile = gallery_tile(strip, pic, index);
        RECT outer = tile;
        InflateRect(&outer, gap, gap);
        if (!RectVisible(dc, &outer)) continue;
        bool has_ring = index == gallery.wanted || index == gallery.hover;
        COLORREF ring_color = native_color(index == gallery.wanted ? viewer_theme.accent : viewer_theme.muted);
        if (has_ring) bp_rect(&ui, outer, ring_color, ring_radius);
        if (thumb->item == index + 1 && thumb->pixels && thumb->w > 0 && thumb->h > 0) {
            UnionRect(&span, &span, &tile);
            loaded[count++] = index;
        } else {
            bp_rect(&ui, tile, native_color(viewer_theme.card), tile_radius);
            if (gallery.total && index >= 0 && index < gallery.count && gallery.files && gallery.names) {
                const wchar_t *ext = wcsrchr(gallery_name(index), L'.');
                if (ext && ext[1]) {
                    bp_text(&ui, tile, ext + 1, native_color(viewer_theme.muted), font_px, false, DT_CENTER);
                }
            }
        }
    }
    int stride = span.right - span.left;
    if (count && stride > 0 && stride <= 16384 && th > 0 && (uint64_t)stride * th <= 4096u * 4096u) {
        BloodItem *sheet = bp_add(&ui, 2, span, 0, stride, th, stride * th * 4);
        if (sheet) {
            if (count > 1) memset(sheet->data, 0, sheet->length);
            for (int i = 0; i < count; ++i) {
                int index = loaded[i];
                Thumbnail *thumb = gallery.total ? &gallery.cache[index % THUMB_SLOTS] : &gallery.preview;
                int x = gallery_tile(strip, pic, index).left - span.left;
                bool ring = index == gallery.wanted || index == gallery.hover;
                COLORREF color = native_color(index == gallery.wanted ? viewer_theme.accent : viewer_theme.muted);
                fill_thumbnail_tile(sheet->data + 4*x, stride, thumb, tw, th, tile_radius,
                                    ring, gap, ring_radius, base, color);
            }
        }
    } else if (count) {
        // Preserve individual previews when a whole strip exceeds the
        // renderer's dimensions or the display-list payload limit.
        for (int i = 0; i < count; ++i) {
            int index = loaded[i];
            Thumbnail *thumb = gallery.total ? &gallery.cache[index % THUMB_SLOTS] : &gallery.preview;
            bp_image(&ui, gallery_tile(strip, pic, index), thumb->pixels, thumb->w, thumb->h);
        }
    }
    int arrow = dp(pic, 22);
    for (int i = 0; i < 2; ++i) {
        int x = i ? strip.right - dp(pic, 23) : dp(pic, 23);
        RECT edge = {x - arrow, strip.top, x + arrow, strip.bottom};
        if (!RectVisible(dc, &edge)) continue;
        bool enabled = i ? gallery.wanted + 1 < gallery.total : gallery.wanted > 0;
        COLORREF color = native_color(!enabled ? viewer_theme.key_rim :
                                     gallery.hover == -2 - i ? viewer_theme.tint : viewer_theme.secondary);
        paint_mask(&ui, i ? icon_right_fill : icon_left_fill, x, middle, arrow, color);
    }
    (void)bp_finish(&ui, dc);
}
