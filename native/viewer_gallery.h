// One worker owns directory enumeration and decoding. The UI owns the
// filmstrip cache. The worker warms its two neighbors only when idle.
#include "viewer_types.h"

#define WM_FOLDER_READY (WM_APP + 201)
#define WM_IMAGE_READY  (WM_APP + 202)
#define THUMB_SLOTS 128

typedef struct {
    int item;
    BYTE *pixels;
    int w, h;
    BYTE *scaled;
    UINT scaled_dpi;
    COLORREF scaled_ring;
} Thumbnail;

static void free_thumbnail(Thumbnail *thumb) {
    free(thumb->pixels);
    free(thumb->scaled);
    *thumb = (Thumbnail){0};
}

typedef struct {
    wchar_t *path;
    uint64_t key, size, file_id;
    FILETIME created, modified;
    int rank;
} GalleryFile;

typedef enum { INITIAL, REFRESH_LIST, OPEN_PATH, PASTE_PIXELS } ScanMode;
typedef struct {
    ScanMode mode;
    wchar_t *path;
    GalleryFile *files;
    int count, index;
    bool ok, force;
    unsigned serial;
    uint64_t current_id;
    Picture image;
} FolderScan;

typedef struct { int index; Picture image; } Neighbor;
static const UINT_PTR watch_timer = 6, refresh_timer = 7, strip_timer = 8;

static void dispose_image(Picture *img) {
    free(img->pixels);
    free(img->source);
    free_gif(img->gif);
    *img = (Picture){0};
}

static void free_files(GalleryFile *files, int count) {
    for (int i = 0; i < count; ++i) free(files[i].path);
    free(files);
}

static void free_scan(FolderScan *scan) {
    if (!scan) return;
    free_files(scan->files, scan->count);
    free(scan->path);
    dispose_image(&scan->image);
    free(scan);
}

static int prepare_first_image(IWICImagingFactory *factory, const wchar_t *path, Picture *pic, bool native) {
    int status = native ? decode_wic(factory, path, pic, false, 0) : 1;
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
    wchar_t *path;
    GalleryFile *files;
    int count;
    HWND origin;
    void *volatile pending, *volatile scanned;
    FolderScan *opening;
    Neighbor warm[2];
    volatile LONG center;
    HANDLE watch;
    unsigned serial;
    bool scanning, modal, retry;
    uint64_t current_id;
    int retries;
    // Everything below here belongs to the UI thread.
    int total, active, wanted, hover, pressed;
    StripMotion motion;
    POINT pointer, press_point;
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
    size_t offsets[144];
    for (int x = 0; x < w; ++x)
        offsets[x] = 4 * (size_t)(((uint64_t)x * 2 + 1) * pic->w / (2 * w));
    for (int y = 0; y < h; ++y) {
        UINT sy = (UINT)(((uint64_t)y * 2 + 1) * pic->h / (2 * h));
        const BYTE *row = pic->pixels + (size_t)sy * pic->w * 4;
        for (int x = 0; x < w; ++x)
            memcpy(pixels + 4 * (y * w + x), row + offsets[x], 4);
    }
    return (Thumbnail){.item = 1, .pixels = pixels, .w = w, .h = h};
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
    free_scan(InterlockedExchangePointer(&gallery.pending, NULL));
    free_scan(gallery.opening);
    if (gallery.watch) FindCloseChangeNotification(gallery.watch);
    for (int i = 0; i < 2; ++i) dispose_image(&gallery.warm[i].image);
    for (int i = 0; i < THUMB_SLOTS; ++i) free_thumbnail(&gallery.cache[i]);
    free_files(gallery.files, gallery.count);
    free(gallery.path);
    CloseHandle(gallery.wake);
}

static const wchar_t *file_title(const wchar_t *file) {
    const wchar_t *slash = wcsrchr(file, L'\\');
    return slash ? slash + 1 : file;
}

// Only the enumeration worker sorts files. Every path in this scan
// starts with the same directory, including after Explorer ranking.
static size_t gallery_sort_prefix;

static int compare_files(const void *a, const void *b) {
    const GalleryFile *fa = a, *fb = b;
    if (fa->rank != fb->rank) return fa->rank < fb->rank ? -1 : 1;
    const GalleryFile *first = viewer_options.descending ? b : a;
    const GalleryFile *second = viewer_options.descending ? a : b;
    if (first->key != second->key) return first->key < second->key ? -1 : 1;
    const wchar_t *left = first->path + gallery_sort_prefix;
    const wchar_t *right = second->path + gallery_sort_prefix;
    int order = CompareStringEx(LOCALE_NAME_USER_DEFAULT, SORT_DIGITSASNUMBERS | NORM_IGNORECASE,
                                left, -1, right, -1, NULL, NULL, 0);
    return order && order != CSTR_EQUAL ? order - CSTR_EQUAL : wcscmp(left, right);
}

// DateTimeOriginal is a local wall time. Compare it with local file times
// when a folder mixes camera photos and images without capture metadata.
static bool date_taken(IWICImagingFactory *factory, const wchar_t *path, FILETIME *result) {
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICMetadataQueryReader *reader = NULL;
    bool found = false;
    if (!factory || FAILED(IWICImagingFactory_CreateDecoderFromFilename(factory, path, NULL,
        GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder))) return false;
    if (SUCCEEDED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame)) &&
        SUCCEEDED(IWICBitmapFrameDecode_GetMetadataQueryReader(frame, &reader))) {
        const wchar_t *queries[] = {L"/app1/ifd/exif/{ushort=36867}", L"/ifd/exif/{ushort=36867}"};
        for (size_t i = 0; i < ARRAYSIZE(queries) && !found; ++i) {
            PROPVARIANT value = {0};
            if (SUCCEEDED(IWICMetadataQueryReader_GetMetadataByName(reader, queries[i], &value)) &&
                value.vt == VT_LPSTR && value.pszVal && strlen(value.pszVal) == 19) {
                SYSTEMTIME t = {0};
                if (sscanf(value.pszVal, "%4hu:%2hu:%2hu %2hu:%2hu:%2hu",
                           &t.wYear, &t.wMonth, &t.wDay, &t.wHour, &t.wMinute, &t.wSecond) == 6)
                    found = SystemTimeToFileTime(&t, result);
            }
            PropVariantClear(&value);
        }
    }
    if (reader) IWICMetadataQueryReader_Release(reader);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    IWICBitmapDecoder_Release(decoder);
    return found;
}

static uint64_t gallery_key(IWICImagingFactory *factory, const wchar_t *path, const WIN32_FIND_DATAW *data) {
    FILETIME time = data->ftLastWriteTime;
    switch (viewer_options.sort_by) {
    case SORT_NAME: return 0;
    case SORT_SIZE: return ((uint64_t)data->nFileSizeHigh << 32) | data->nFileSizeLow;
    case SORT_CREATED: time = data->ftCreationTime; break;
    case SORT_TAKEN: {
        // Never fetch cloud placeholders just to sort a folder.
        DWORD offline = FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN;
        FILETIME local;
        if ((!(data->dwFileAttributes & offline) && date_taken(factory, path, &local)) ||
            FileTimeToLocalFileTime(&time, &local)) time = local;
        break;
    }
    case SORT_MODIFIED: break;
    }
    return ((uint64_t)time.dwHighDateTime << 32) | time.dwLowDateTime;
}

#include "viewer_folder.h"

static void scan_folder(IWICImagingFactory *factory, FolderScan *scan) {
    ViewerTypes types = {0};
    viewer_types(&types);
    struct { wchar_t ext[17]; bool supported; } cache[64] = {0};
    const wchar_t *title = file_title(scan->path);
    size_t title_len = wcslen(title);
    size_t directory = title - scan->path;
    wchar_t *pattern = calloc(directory + 2, sizeof(wchar_t));
    if (!pattern || !directory || gallery.stop) { free(pattern); return; }
    wmemcpy(pattern, scan->path, directory);
    pattern[directory] = L'*';
    WIN32_FIND_DATAW data;
    HANDLE files = FindFirstFileExW(pattern, FindExInfoBasic, &data, FindExSearchNameMatch, NULL,
                                    FIND_FIRST_EX_LARGE_FETCH);
    if (files == INVALID_HANDLE_VALUE && !gallery.stop)
        files = FindFirstFileExW(pattern, FindExInfoBasic, &data, FindExSearchNameMatch, NULL, 0);
    free(pattern);
    if (files == INVALID_HANDLE_VALUE) return;
    const GalleryFile *current_file = NULL;
    if (scan->mode == REFRESH_LIST) {
        for (int i = 0; i < gallery.count; ++i)
            if (!_wcsicmp(scan->path, gallery.files[i].path)) { current_file = &gallery.files[i]; break; }
    }
    // Reuse EXIF for unchanged files. A single new photo must not reopen
    // every image in a large folder on each change notification.
    GalleryFile *known = NULL;
    if (scan->mode == REFRESH_LIST && viewer_options.sort_by == SORT_TAKEN && gallery.count && !scan->force) {
        size_t bytes = (size_t)gallery.count * sizeof(*known);
        known = malloc(bytes);
        if (known) {
            memcpy(known, gallery.files, bytes);
            qsort(known, gallery.count, sizeof(*known), compare_paths);
        }
    }
    int capacity = 0;
    bool complete = true;
    do {
        if (gallery.stop) break;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        size_t name_len = wcslen(data.cFileName);
        bool current = name_len == title_len && !_wcsicmp(data.cFileName, title);
        // Editors can temporarily rename an open image to a non-image
        // extension. Keep the displayed frame through that transition.
        GalleryFile entry = {.size = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow,
            .modified = data.ftLastWriteTime, .created = data.ftCreationTime};
        bool possible_rename = current_file && scan->current_id && same_version(&entry, current_file);

        const wchar_t *ext = wcsrchr(data.cFileName, L'.');
        bool visible = ext && !(data.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM));
        if (visible && wcslen(ext) >= ARRAYSIZE(cache[0].ext)) {
            visible = viewer_has(&types, ext);
        } else if (visible) {
            unsigned slot = (ext[1] * 31u + (ext[1] ? ext[2] : 0)) % ARRAYSIZE(cache);
            if (wcscmp(cache[slot].ext, ext)) {
                wcscpy_s(cache[slot].ext, ARRAYSIZE(cache[slot].ext), ext);
                cache[slot].supported = viewer_has(&types, ext);
            }
            visible = cache[slot].supported;
        }
        if (!current && !possible_rename && !visible) continue;
        if (scan->count == capacity) {
            if (capacity > INT_MAX / 2) { complete = false; break; }
            capacity = capacity ? capacity * 2 : 128;
            if ((size_t)capacity > SIZE_MAX / sizeof(GalleryFile)) { complete = false; break; }
            GalleryFile *next = realloc(scan->files, (size_t)capacity * sizeof(*next));
            if (!next) { complete = false; break; }
            scan->files = next;
        }
        size_t tail = name_len + 1;
        wchar_t *path = malloc((directory + tail) * sizeof(wchar_t));
        if (!path) { complete = false; break; }
        wmemcpy(path, scan->path, directory);
        wmemcpy(path + directory, data.cFileName, tail);
        if (possible_rename || current) entry.file_id = image_file_id(path);
        if (!current && !visible && (!entry.file_id || entry.file_id != scan->current_id)) {
            free(path);
            continue;
        }
        entry.path = path;
        GalleryFile *old = known ? bsearch(&entry, known, gallery.count, sizeof(entry), compare_paths) : NULL;
        entry.key = old && same_version(old, &entry) ? old->key : gallery_key(factory, path, &data);
        scan->files[scan->count++] = entry;
    } while (FindNextFileW(files, &data));
    scan->ok = complete && !gallery.stop && GetLastError() == ERROR_NO_MORE_FILES;
    FindClose(files);
    free(known);
    if (!scan->ok || !scan->count) return;
    if (viewer_options.explorer_order && factory) explorer_order(scan, directory);
    gallery_sort_prefix = directory;
    for (int i = 1; i < scan->count; ++i) {
        if (compare_files(&scan->files[i - 1], &scan->files[i]) > 0) {
            qsort(scan->files, scan->count, sizeof(*scan->files), compare_files);
            break;
        }
    }
    scan->index = *title ? file_index(scan, scan->path) : 0;
}

static void publish_scan(FolderScan *scan) {
    if (!gallery.stop) {
        InterlockedExchangePointer(&gallery.scanned, scan);
        SendMessageW(gallery.hwnd, WM_FOLDER_READY, 0, 0);
        InterlockedExchangePointer(&gallery.scanned, NULL);
    }
    free_scan(scan);
}

static void deliver_image(Picture *image) {
    if (gallery.opening) {
        FolderScan *scan = gallery.opening;
        gallery.opening = NULL;
        scan->image = *image;
        if (image->pixels) {
            const wchar_t *file = scan->mode == PASTE_PIXELS ? NULL : scan->files[scan->index].path;
            read_stats(&scan->image, file, file ? file_title(file) : L"");
        }
        publish_scan(scan);
        return;
    }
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

static void clear_neighbors(void) {
    for (int i = 0; i < 2; ++i) {
        dispose_image(&gallery.warm[i].image);
        gallery.warm[i].index = -1;
    }
}

static bool local_image(DWORD attr) {
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & (FILE_ATTRIBUTE_OFFLINE |
        FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN));
}

// Only speculate after the request queue has stayed quiet. A decoded image
// needs 4 bytes per pixel plus at most another 4 for uncomposited colors.
static void warm_neighbors(IWICImagingFactory *factory, int center) {
    if (!viewer_options.preload || !factory || gallery.count < 2 || center < 0) return;
    int targets[2] = {center + 1, center - 1};
    if (viewer_options.wrap) {
        targets[0] %= gallery.count;
        if (targets[1] < 0) targets[1] = gallery.count - 1;
    }
    for (int s = 0; s < 2; ++s) {
        Neighbor *slot = &gallery.warm[s];
        if (slot->index != targets[0] && slot->index != targets[1]) {
            dispose_image(&slot->image);
            slot->index = -1;
        }
    }
    for (int i = 0; i < 2 && !gallery.stop && !gallery.request && !gallery.pending; ++i) {
        int index = targets[i];
        if (index < 0 || index >= gallery.count ||
            gallery.warm[0].index == index || gallery.warm[1].index == index) continue;
        const wchar_t *path = gallery.files[index].path;
        if (!local_image(GetFileAttributesW(path))) continue;
        MEMORYSTATUSEX mem = {.dwLength = sizeof(mem)};
        if (!GlobalMemoryStatusEx(&mem) || mem.ullAvailPhys < (512ull << 20)) return;
        uint64_t limit = mem.ullAvailPhys / 256; // at most 1/32 of available RAM per neighbor
        if (limit > 16u * 1024 * 1024) limit = 16u * 1024 * 1024;
        Neighbor *slot = &gallery.warm[gallery.warm[0].index >= 0];
        int status = decode_wic(factory, path, &slot->image, false, limit);
        if (status == 2 || (status == 1 && prepare_pixels(&slot->image, false))) slot->index = index;
        else dispose_image(&slot->image);
    }
}

static bool take_neighbor(int index, Picture *image) {
    for (int i = 0; i < 2; ++i) {
        Neighbor *slot = &gallery.warm[i];
        if (slot->index != index || !slot->image.pixels) continue;
        const GalleryFile *file = &gallery.files[index];
        WIN32_FILE_ATTRIBUTE_DATA attr;
        if (!GetFileAttributesExW(file->path, GetFileExInfoStandard, &attr) ||
            CompareFileTime(&file->modified, &attr.ftLastWriteTime) ||
            CompareFileTime(&file->created, &attr.ftCreationTime) ||
            file->size != (((uint64_t)attr.nFileSizeHigh << 32) | attr.nFileSizeLow)) return false;
        *image = slot->image;
        *slot = (Neighbor){.index = -1};
        return true;
    }
    return false;
}

// Positive requests select an image, negative requests decode a thumbnail.
// INT_MAX asks Blood to decode the clipboard in memory instead of a path.
int32_t pp_win_gallery_next(uint8_t *path, size_t cap) {
    IWICImagingFactory *factory = open_imaging();
    int32_t result = 0;
    while (!gallery.stop) {
        DWORD wait = WaitForSingleObject(gallery.wake, gallery.center && viewer_options.preload ? 120 : INFINITE);
        if (gallery.stop) break;
        if (wait == WAIT_TIMEOUT) {
            int center = InterlockedExchange(&gallery.center, 0);
            if (center) warm_neighbors(factory, center - 1);
            continue;
        }
        if (wait != WAIT_OBJECT_0) break;
#ifdef PP_CHROME_ATLAS
        FirstDecode *first = gallery.first;
        if (first) {
            gallery.first = NULL;
            first->status = prepare_first_image(factory, first->path, first->pic, true);
            SetEvent(first->done);
            continue;
        }
#endif
        FolderScan *scan = InterlockedExchangePointer(&gallery.pending, NULL);
        const wchar_t *file;
        int job;
        if (scan) {
            // Do not consume an image request that coincided with this scan.
            if (gallery.request) SetEvent(gallery.wake);
            if (scan->mode == PASTE_PIXELS) {
                gallery.opening = scan;
                gallery.job = 1;
                result = INT_MAX;
                break;
            }
            scan_folder(factory, scan);
            if (scan->mode != OPEN_PATH || !scan->ok || !scan->count || scan->index < 0) {
                publish_scan(scan);
                continue;
            }
            gallery.opening = scan;
            job = 1;
            file = scan->files[scan->index].path;
        } else {
            job = InterlockedExchange(&gallery.request, 0);
            if (!job || abs(job) > gallery.count) continue;
            file = gallery.files[abs(job)-1].path;
        }
        gallery.job = job;
        Picture image = {0};
        if (!scan && job > 0 && take_neighbor(job-1, &image)) {
            deliver_image(&image);
            continue;
        }
        bool offline = job < 0 && !local_image(GetFileAttributesW(file));
        int status = offline ? -1 : decode_wic(factory, file, &image, job < 0, 0);
        if (status == 1 && !prepare_image(&image, NULL, job > 0, NULL)) {
            free(image.pixels);
            image.pixels = NULL;
        }
        if (status == 0) {
            free(image.pixels);
            image.pixels = NULL;
            int n = WideCharToMultiByte(CP_UTF8, 0, file, (int)wcslen(file), (char *)path, (int)cap, NULL, NULL);
            if (n) {
                result = job < 0 ? -n : n;
                break;
            }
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
    gallery.hwnd = hwnd;
    clear_neighbors();
    queue_scan(INITIAL, path, false);
}

static RECT strip_rect(HWND hwnd, const Picture *pic) {
    RECT r = viewer_canvas(hwnd, pic);
    r.top = r.bottom;
    if (!pic->hidden) r.bottom += dp(pic, 82);
    return r;
}

// Slot numbers may pass either end when cycling is enabled. Each image has
// just one visible copy, including in folders shorter than the viewport.
static int gallery_index(int slot) {
    if (slot >= 0 && slot < gallery.total) return slot;
    if (!viewer_options.wrap || !gallery.total) return -1;
    int index = slot % gallery.total;
    return index < 0 ? index + gallery.total : index;
}

static int gallery_distance(int offset) {
    if (!viewer_options.wrap || !gallery.total) return offset;
    offset %= gallery.total;
    if (offset > gallery.total / 2) offset -= gallery.total;
    if (offset < -gallery.total / 2) offset += gallery.total;
    return offset;
}

// Across a wrap, indices 0 and n-1 can hash to the same slot. Keep both
// neighbours resident instead of repeatedly decoding one over the other.
static Thumbnail *gallery_thumb(int index) {
    Thumbnail *slot = &gallery.cache[index % THUMB_SLOTS];
    if (!viewer_options.wrap || slot->item == index + 1 || gallery.total <= THUMB_SLOTS) return slot;
    int farthest = -1;
    for (int i = 0; i < THUMB_SLOTS; ++i) {
        Thumbnail *t = &gallery.cache[i];
        if (t->item == index + 1) return t;
        int distance = t->item ? abs(gallery_distance(t->item - 1 - gallery.wanted)) : INT_MAX;
        if (distance > farthest) { farthest = distance; slot = t; }
    }
    return slot;
}

typedef struct {
    int center, first, last, step, left, top, w, h;
} StripLayout;

static int strip_radius(RECT strip, const Picture *pic) {
    // Include partially visible neighbours. The surface clips both ends.
    int step = view_max(1, dp(pic, 86));
    return view_min((THUMB_SLOTS - 1) / 2, strip.right / (2 * step) + 1);
}

static StripLayout strip_layout(RECT strip, const Picture *pic) {
    double position = gallery.wanted + gallery.motion.offset;
    int center = (int)round(position), radius = strip_radius(strip, pic);
    int first = center - radius, last = center + radius;
    int step = view_max(1, dp(pic, 86)), w = dp(pic, 76), h = dp(pic, 58);
    if (viewer_options.wrap && gallery.total) {
        int low = (int)floor(position - gallery.total * .5) + 1;
        first = view_max(first, low);
        last = view_min(last, low + gallery.total - 1);
    } else {
        first = view_max(first, 0);
        last = view_min(last, view_max(0, gallery.total - 1));
    }
    return (StripLayout){center, first, last, step,
        (strip.right - w) / 2 - (int)round((position - center) * step),
        (strip.top + strip.bottom) / 2 - h / 2, w, h};
}

static RECT strip_tile(StripLayout layout, int slot) {
    int x = layout.left + (slot - layout.center) * layout.step;
    return (RECT){x, layout.top, x + layout.w, layout.top + layout.h};
}

static int tile_at(RECT strip, const Picture *pic, POINT point) {
    if (pic->inspect.mode || !gallery.total || !PtInRect(&strip, point)) return -1;
    StripLayout layout = strip_layout(strip, pic);
    int slot = layout.center + (int)round((double)(point.x - layout.left - layout.w / 2) / layout.step);
    if (slot < layout.first || slot > layout.last) return -1;
    RECT tile = strip_tile(layout, slot);
    int margin = dp(pic, 2);
    InflateRect(&tile, margin, margin);
    return PtInRect(&tile, point) ? gallery_index(slot) : -1;
}

static void gallery_request(int job) {
    gallery.busy = true;
    InterlockedExchange(&gallery.request, job);
    SetEvent(gallery.wake);
}

static RECT gallery_tile_damage(RECT strip, const Picture *pic, int index) {
    StripLayout layout = strip_layout(strip, pic);
    int slot = index;
    if (viewer_options.wrap && gallery.total)
        slot = layout.first + gallery_index(index - layout.first);
    if (slot < layout.first || slot > layout.last) return (RECT){0};
    RECT tile = strip_tile(layout, slot);
    int margin = dp(pic, 2) + 1;
    InflateRect(&tile, margin, margin);
    IntersectRect(&tile, &strip, &tile);
    return tile;
}

static void redraw_gallery_item(HWND hwnd, Picture *pic, RECT strip, int index) {
    if (pic->inspect.mode || index < 0 || index >= gallery.total) return;
    RECT tile = gallery_tile_damage(strip, pic, index);
    if (!IsRectEmpty(&tile)) viewer_redraw(hwnd, pic, &tile);
}

static void stop_strip(HWND hwnd) {
    if (gallery.motion.duration > 0) KillTimer(hwnd, strip_timer);
    gallery.motion = (StripMotion){0};
}

static void move_strip(HWND hwnd, const Picture *pic, int target) {
    int steps = gallery_distance(target - gallery.wanted);
    gallery.wanted = target;
    if (pic->hidden || pic->pin.active || pic->inspect.mode || IsIconic(hwnd)) {
        stop_strip(hwnd);
        return;
    }
    bool running = gallery.motion.duration > 0;
    strip_retarget(&gallery.motion, steps, viewer_time());
    if (!gallery.motion.duration) KillTimer(hwnd, strip_timer);
    else if (!running && !SetTimer(hwnd, strip_timer, USER_TIMER_MINIMUM, NULL)) stop_strip(hwnd);
}

static void animate_strip(HWND hwnd, Picture *pic) {
    if (pic->hidden || pic->pin.active || pic->inspect.mode || IsIconic(hwnd)) {
        stop_strip(hwnd);
        return;
    }
    if (!gallery.motion.duration) return;
    strip_sample(&gallery.motion, viewer_time());
    if (!gallery.motion.duration) KillTimer(hwnd, strip_timer);
    RECT strip = strip_rect(hwnd, pic);
    gallery.hover = tile_at(strip, pic, gallery.pointer);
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
    if (gallery.busy || pic->hidden || pic->pin.active || !gallery.total) return;
    // Keep the destination warm while the visual position is catching up.
    // Prefetch only after every visible thumbnail has been requested.
    int radius = view_min((THUMB_SLOTS - 1) / 2, strip_radius(r, pic) + (viewer_options.preload ? 10 : 0));
    for (int i = 0; i <= 2 * radius; ++i) {
        int index = gallery_index(gallery.wanted + (i % 2 ? -(i + 1) / 2 : i / 2));
        if (index < 0) continue;
        if (gallery_thumb(index)->item != index + 1) {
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
    move_strip(hwnd, pic, index);
    gallery.hover = tile_at(strip_rect(hwnd, pic), pic, gallery.pointer);
    if (index != gallery.active) gallery_request(index + 1);
    refresh_strip(hwnd, pic);
}

// Follow the latest requested file even if the decoder is still busy.
static int gallery_target(int steps) {
    if (gallery.total < 2) return gallery.wanted;
    int index = gallery.wanted + steps;
    if (viewer_options.wrap) {
        index %= gallery.total;
        return index < 0 ? index + gallery.total : index;
    }
    if (index < 0) return 0;
    return index < gallery.total ? index : gallery.total - 1;
}

static void advance_gallery(HWND hwnd, Picture *pic, int steps) {
    select_file(hwnd, pic, gallery_target(steps));
}

static void scroll_gallery(HWND hwnd, Picture *pic, int delta) {
    gallery.wheel += delta;
    if (!gallery.total) return; // Apply queued wheel input when the folder is ready.
    int steps = gallery.wheel / WHEEL_DELTA;
    gallery.wheel %= WHEEL_DELTA;
    if (steps) advance_gallery(hwnd, pic, steps);
}

static void present_image(HWND hwnd, Picture *pic, Picture *next, const wchar_t *file) {
    if (pic->pin.active) toggle_pin(hwnd, pic);
    if (pic->inspect.mode) inspect_mode(hwnd, pic, BROWSE);
    const wchar_t *title = file ? file_title(file) : tr_viewer_file_clipboard(pp_ui_lang());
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
    gallery.current_id = pic->bar.file_id;
    start_gif(hwnd, pic);
    schedule_ocr(hwnd, pic);
    if (viewer_options.keep_zoom) {
        RECT area = image_area(hwnd, pic);
        if (pic->scale > 0) pic->scale = fmax(pic->scale, fit_scale(pic, area) / 8);
        clamp_pan(pic, area);
    } else {
        pic->scale = viewer_options.actual_size ? 1 : 0;
        pic->dx = pic->dy = 0;
    }
    pic->tools.sampled = false;
    pic->tools.notice = NULL;
    toolbar_layout(hwnd, pic);
    pic->title = title;
    pic->path = file;
    if (pic->details_open) load_details(hwnd, pic);
    SetWindowTextW(hwnd, title);
    POINT cursor;
    if (GetCursorPos(&cursor) && ScreenToClient(hwnd, &cursor)) sample_at(hwnd, pic, cursor);
    viewer_redraw(hwnd, pic, NULL);
}

static void seed_tile(const Picture *pic) {
    int job = gallery.active + 1;
    // Fast scrolling may outrun the thumbnail queue. Seed the
    // selected tile from the decoded image instead of reading it twice.
    Thumbnail *selected = gallery_thumb(gallery.active);
    if (selected->item != job || !selected->pixels) {
        free_thumbnail(selected);
        *selected = current_thumbnail(pic);
        selected->item = job;
    }
    InterlockedExchange(&gallery.center, job);
}

static void gallery_result(HWND hwnd, Picture *pic, int job, Picture *next) {
    gallery.busy = gallery.request != 0;
    if (job < 0) {
        Thumbnail *thumb = gallery_thumb(-job - 1);
        free_thumbnail(thumb);
        *thumb = (Thumbnail){.item = -job, .pixels = next->pixels, .w = (int)next->w, .h = (int)next->h};
        next->pixels = NULL;
    } else if (job == gallery.wanted + 1) {
        if (!next->pixels) {
            move_strip(hwnd, pic, gallery.active);
            if (gallery.retry && gallery.retries++ < 3) SetTimer(hwnd, refresh_timer, 400, NULL);
            else {
                gallery.retry = false;
                toolbar_notice(hwnd, pic, tr_viewer_notice_cannot_open_image(pp_ui_lang()));
            }
        } else {
            gallery.retry = false;
            gallery.retries = 0;
            gallery.active = job - 1;
            present_image(hwnd, pic, next, gallery.files[gallery.active].path);
            seed_tile(pic);
        }
    }
    refresh_strip_item(hwnd, pic, job < 0 ? -job - 1 : -1);
}

// UI thread only, during the worker's synchronous notification. No decode
// is in flight. Invalidate jobs indexed into the old snapshot before freeing it.
static void accept_folder(HWND hwnd, Picture *pic, FolderScan *scan) {
    if (!scan || scan->serial != gallery.serial) return;
    gallery.scanning = false;
    bool refresh = scan->mode == REFRESH_LIST;
    bool replacing = scan->mode == OPEN_PATH || scan->mode == PASTE_PIXELS;
    if (replacing && !scan->image.pixels) {
        toolbar_notice(hwnd, pic, scan->mode == PASTE_PIXELS ? tr_viewer_notice_no_clip(pp_ui_lang()) :
            scan->ok && !scan->count ? tr_viewer_notice_no_images(pp_ui_lang()) :
            tr_viewer_notice_cannot_open_image(pp_ui_lang()));
        return;
    }
    if (!replacing && !scan->ok) {
        if (scan->force) toolbar_notice(hwnd, pic, tr_viewer_notice_failed(pp_ui_lang()));
        return;
    }
    if (refresh && (gallery.modal || gallery.active != gallery.wanted || pic->pin.active ||
                    GetCapture() == hwnd || (pic->path && _wcsicmp(pic->path, scan->path)))) {
        SetTimer(hwnd, refresh_timer, 240, NULL);
        return;
    }
    int index = scan->index;
    bool reload = scan->force;
    if (refresh) {
        index = file_index(scan, pic->path);
        if (gallery.total && pic->path) {
            const GalleryFile *current = &gallery.files[gallery.active];
            if (index < 0) {
                // Follow a rename only when a unique file kept the original
                // timestamps and size. Never treat a duplicate as a rename.
                for (int i = 0; i < scan->count; ++i) {
                    if (!pic->bar.file_id || pic->bar.file_id != scan->files[i].file_id ||
                        !same_version(current, &scan->files[i])) continue;
                    if (index >= 0) { index = -1; break; }
                    index = i;
                }
            }
            if (index >= 0 && (!same_version(current, &scan->files[index]) ||
                (pic->bar.file_id && scan->files[index].file_id && scan->files[index].file_id != pic->bar.file_id)))
                reload = true;
        }
        if (index < 0 && scan->count) {
            index = view_min(gallery.active, scan->count - 1);
            reload = true;
        }
        if (!reload && gallery.count == scan->count) {
            int i = 0;
            while (i < gallery.count && !wcscmp(gallery.files[i].path, scan->files[i].path) &&
                   same_version(&gallery.files[i], &scan->files[i])) ++i;
            if (i == gallery.count) return;
        }
    }
    if (scan->mode == INITIAL && (!scan->count || index < 0)) return;
    InterlockedExchange(&gallery.request, 0);
    InterlockedExchange(&gallery.center, 0);
    clear_neighbors();
    gallery.busy = false;
    stop_strip(hwnd);
    gallery.hover = gallery.pressed = -1;
    for (int i = 0; i < THUMB_SLOTS; ++i) free_thumbnail(&gallery.cache[i]);
    GalleryFile *old = gallery.files;
    int old_count = gallery.count;
    gallery.count = gallery.total = scan->count;
    gallery.files = scan->files;
    scan->files = NULL;
    scan->count = 0;
    gallery.active = gallery.wanted = view_max(index, 0);
    if (!refresh) {
        free(gallery.path);
        gallery.path = scan->path;
        scan->path = NULL;
        watch_folder(hwnd, gallery.path);
    }
    const wchar_t *path = gallery.total ? gallery.files[gallery.active].path : NULL;
    if (replacing) {
        gallery.retries = 0;
        gallery.retry = false;
        gallery.wheel = 0;
        present_image(hwnd, pic, &scan->image, path);
    } else {
        // A removed file's pixels must never be associated with the next
        // file's path until the next decode succeeds.
        if (reload && (!path || !pic->path || _wcsicmp(path, pic->path))) path = NULL;
        bool changed = !path || !pic->path || wcscmp(pic->path, path);
        pic->path = path;
        pic->title = path ? file_title(path) : tr_viewer_file_removed(pp_ui_lang());
        if (changed) {
            SetWindowTextW(hwnd, pic->title);
            if (pic->details_open) load_details(hwnd, pic);
            viewer_redraw(hwnd, pic, NULL);
        }
    }
    free_files(old, old_count);
    if (scan->mode == INITIAL && gallery.preview.pixels) {
        gallery.preview.item = gallery.active + 1;
        gallery.cache[gallery.active % THUMB_SLOTS] = gallery.preview;
        gallery.preview = (Thumbnail){0};
    }
    free_thumbnail(&gallery.preview);
    if (!gallery.total) gallery.preview = current_thumbnail(pic);
    else if (reload) {
        gallery.retry = true;
        gallery_request(gallery.active + 1);
    } else seed_tile(pic);
    scroll_gallery(hwnd, pic, 0);
    refresh_strip(hwnd, pic);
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

static COLORREF gallery_ring(int index) {
    return native_color(index == gallery.wanted ? viewer_theme.accent :
                        index == gallery.hover ? viewer_theme.secondary : viewer_theme.border);
}

// Resample once per DPI and ring change, then move the already rounded
// pixels. A large wheel gesture shouldn't filter every visible image on each tick.
static void draw_thumbnail(BYTE *dst, int stride, Thumbnail *thumb, const Picture *pic,
                           StripLayout layout, int radius, int gap, COLORREF base, COLORREF ring) {
    int w = layout.w, h = layout.h;
    if (thumb->scaled_dpi != pic->bar.dpi || thumb->scaled_ring != ring) {
        free(thumb->scaled);
        thumb->scaled = NULL;
    }
    if (!thumb->scaled && gallery.motion.duration && w <= 256 && h <= 256) {
        thumb->scaled = malloc((size_t)w * h * 4);
        if (thumb->scaled) {
            thumb->scaled_dpi = pic->bar.dpi;
            thumb->scaled_ring = ring;
            fill_thumbnail_tile(thumb->scaled, w, thumb, w, h, radius, true, gap, radius + gap, base, ring);
        }
    }
    if (thumb->scaled) {
        for (int y = 0; y < h; ++y)
            memcpy(dst + (size_t)y * stride * 4, thumb->scaled + (size_t)y * w * 4, (size_t)w * 4);
    } else fill_thumbnail_tile(dst, stride, thumb, w, h, radius, true, gap, radius + gap, base, ring);
}

static void paint_gallery(HDC dc, RECT strip, const Picture *pic) {
    const COLORREF base = native_color(viewer_theme.shell);
    // A decoded neighbour only replaces one placeholder. Keep the original
    // strip coordinates for layout and limit the scratch surface to that tile.
    RECT panel = strip, clip;
    if (gallery.total && GetClipBox(dc, &clip) == SIMPLEREGION && clip.right - clip.left <= dp(pic, 86)) {
        POINT center = {(clip.left + clip.right) / 2, (clip.top + clip.bottom) / 2};
        int index = tile_at(strip, pic, center);
        if (index >= 0) {
            RECT damage = gallery_tile_damage(strip, pic, index);
            Thumbnail *thumb = gallery_thumb(index);
            if (thumb->item == index + 1 && thumb->pixels && EqualRect(&clip, &damage)) panel = clip;
        }
    }
    // Keep whole texture coordinates even when a tile straddles either
    // edge. The destination DC clips the overscan, never stretches a crop.
    StripLayout layout = strip_layout(strip, pic);
    if (panel.right - panel.left + 2 * layout.step <= 16384) {
        if (panel.left == strip.left) panel.left -= layout.step;
        if (panel.right == strip.right) panel.right += layout.step;
    }
    BloodPaint ui = {0};
    bp_begin(&ui, panel, base);
    if (panel.top == strip.top)
        bp_rect(&ui, (RECT){strip.left, strip.top, strip.right, strip.top + 1}, native_color(viewer_theme.divider), 0);
    if (!gallery.total && !gallery.preview.pixels) {
        (void)bp_finish(&ui, dc);
        return;
    }
    int th = layout.h, tile_radius = dp(pic, 9);
    // Queue all rings first, then batch visible thumbnails in one upload.
    // The transparent gaps preserve the rings and placeholder labels.
    RECT span = {0};
    int loaded[THUMB_SLOTS], count = 0;
    for (int slot = layout.first; slot <= layout.last; ++slot) {
        int index = gallery.total ? gallery_index(slot) : 0;
        Thumbnail *thumb = gallery.total ? gallery_thumb(index) : &gallery.preview;
        RECT tile = strip_tile(layout, slot);
        int gap = index == gallery.wanted || index == gallery.hover ? dp(pic, 2) : 1;
        RECT outer = tile;
        InflateRect(&outer, gap, gap);
        if (!RectVisible(dc, &outer)) continue;
        bp_rect(&ui, outer, gallery_ring(index), tile_radius + gap);
        if (thumb->item == index + 1 && thumb->pixels && thumb->w > 0 && thumb->h > 0) {
            UnionRect(&span, &span, &tile);
            loaded[count++] = slot;
        } else {
            bp_rect(&ui, tile, native_color(viewer_theme.card), tile_radius);
            if (gallery.total && index >= 0 && index < gallery.count && gallery.files) {
                const wchar_t *ext = wcsrchr(gallery.files[index].path, L'.');
                if (ext && ext[1]) {
                    wchar_t label[18];
                    wcsncpy_s(label, ARRAYSIZE(label), ext + 1, _TRUNCATE);
                    CharUpperBuffW(label, (DWORD)wcslen(label));
                    bp_text(&ui, tile, label, native_color(viewer_theme.muted), dp(pic, 11), true, DT_CENTER);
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
                int index = gallery.total ? gallery_index(loaded[i]) : 0;
                Thumbnail *thumb = gallery.total ? gallery_thumb(index) : &gallery.preview;
                int x = strip_tile(layout, loaded[i]).left - span.left;
                int gap = index == gallery.wanted || index == gallery.hover ? dp(pic, 2) : 1;
                draw_thumbnail(sheet->data + 4*x, stride, thumb, pic, layout, tile_radius,
                               gap, base, gallery_ring(index));
            }
        }
    } else if (count) {
        // Preserve individual previews when a whole strip exceeds the
        // renderer's dimensions or the display-list payload limit.
        for (int i = 0; i < count; ++i) {
            Thumbnail *thumb = gallery.total ? gallery_thumb(gallery_index(loaded[i])) : &gallery.preview;
            bp_image(&ui, strip_tile(layout, loaded[i]), thumb->pixels, thumb->w, thumb->h);
        }
    }
    (void)bp_finish(&ui, dc);
}
