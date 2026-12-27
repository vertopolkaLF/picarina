// Headless gallery benchmark. Run via ViewerGalleryTests.py.
#define COBJMACROS
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <wincodec.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

// Track exact heap allocation counts and live/peak bytes during gallery scans.
static size_t g_alloc_count = 0;
static bool fail_growth;
static size_t g_live_bytes = 0;
static size_t g_peak_bytes = 0;
static bool g_track_allocs = false;

typedef struct {
    size_t size;
    size_t magic;
} TrackedHdr;

#define TRACKED_MAGIC ((size_t)0x5049434152494E41ull)

static void *tracked_malloc(size_t n) {
    if (!g_track_allocs) return malloc(n);
    TrackedHdr *h = malloc(sizeof(TrackedHdr) + (n ? n : 1));
    if (!h) return NULL;
    h->size = n;
    h->magic = TRACKED_MAGIC;
    ++g_alloc_count;
    g_live_bytes += n;
    if (g_live_bytes > g_peak_bytes) g_peak_bytes = g_live_bytes;
    return h + 1;
}

static void *tracked_calloc(size_t c, size_t s) {
    if (!g_track_allocs) return calloc(c, s);
    size_t n = c * s;
    void *p = tracked_malloc(n);
    if (p && n) memset(p, 0, n);
    return p;
}

static void *tracked_realloc(void *ptr, size_t n) {
    if (!g_track_allocs) return realloc(ptr, n);
    if (!ptr) return tracked_malloc(n);
    if (fail_growth && n > ((TrackedHdr *)ptr - 1)->size) return NULL;
    TrackedHdr *old_h = ((TrackedHdr *)ptr) - 1;
    if (old_h->magic != TRACKED_MAGIC) abort();
    size_t old_sz = old_h->size;
    TrackedHdr *new_h = realloc(old_h, sizeof(TrackedHdr) + (n ? n : 1));
    if (!new_h) return NULL;
    new_h->size = n;
    new_h->magic = TRACKED_MAGIC;
    ++g_alloc_count;
    g_live_bytes = g_live_bytes - old_sz + n;
    if (g_live_bytes > g_peak_bytes) g_peak_bytes = g_live_bytes;
    return new_h + 1;
}

static void tracked_free(void *ptr) {
    if (!ptr) return;
    if (!g_track_allocs) { free(ptr); return; }
    TrackedHdr *h = ((TrackedHdr *)ptr) - 1;
    if (h->magic != TRACKED_MAGIC) abort();
    h->magic = 0;
    g_live_bytes -= h->size;
    free(h);
}

static wchar_t *tracked_wcsdup(const wchar_t *s) {
    if (!s) return NULL;
    size_t n = (wcslen(s) + 1) * sizeof(wchar_t);
    wchar_t *p = tracked_malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void reset_alloc_stats(void) {
    g_alloc_count = g_live_bytes = g_peak_bytes = 0;
}

// Minimal viewer stubs required by viewer_gallery.h (matching native/viewer.c types).
#define CANVAS RGB(20, 20, 23)
#define MAX_PIXELS (64u * 1024u * 1024u)

typedef struct {
    uint32_t deep, floating, card, rim, key_rim, text, secondary, muted, accent, tint;
} NativePalette;

static NativePalette viewer_theme = {
    0x141417, 0x1c1c21, 0x24242b, 0x33333c, 0x44444e,
    0xf0f0f5, 0xc0c0ca, 0x808090, 0x78a8ff, 0xa8c8ff
};

static inline COLORREF native_color(uint32_t rgb) {
    return RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
}

typedef struct {
    wchar_t format[20], dimensions[40], size[32], ratio[24];
    const wchar_t *ocr, *playback;
    bool transparent;
    UINT dpi;
    HFONT font, strong;
} StatusBar;

typedef enum { BROWSE } InspectMode;
typedef struct { InspectMode mode; } Inspector;
typedef struct { bool active; } Pin;
typedef struct { bool sampled; const wchar_t *notice; } Toolbar;
struct Gif { int dummy; };

typedef struct {
    UINT w, h;
    BYTE *pixels;
    BYTE *source;
    UINT *blocks;
    struct Gif *gif;
    bool owned;
    const wchar_t *title;
    double scale, dx, dy;
    StatusBar bar;
    Toolbar tools;
    Inspector inspect;
    Pin pin;
} Picture;

typedef struct {
    RECT bounds;
    int width, height;
    BYTE *data;
    size_t length;
} BloodItem;

typedef struct {
    RECT bounds;
} BloodPaint;

static int g_folder_ready_count = 0;
static int g_image_ready_count = 0;

static LRESULT stub_send_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    (void)hwnd; (void)wp; (void)lp;
    if (msg == WM_APP + 201) ++g_folder_ready_count;
    else if (msg == WM_APP + 202) ++g_image_ready_count;
    return 0;
}

static int dp(const Picture *pic, int v) { return MulDiv(v, pic->bar.dpi ? (int)pic->bar.dpi : 96, 96); }
static int viewer_font_px(UINT dpi, bool bold) { int u = MulDiv(8, dpi ? (int)dpi : 96, 96); return MulDiv(bold ? 26 : 25, u, 16); }
static RECT image_area(HWND hwnd, const Picture *pic) { (void)hwnd; (void)pic; return (RECT){0, 46, 1280, 600}; }
static void viewer_redraw(HWND hwnd, Picture *pic, const RECT *area) { (void)hwnd; (void)pic; (void)area; }
static void read_stats(Picture *pic, const wchar_t *path, const wchar_t *title) { (void)pic; (void)path; (void)title; }
static void free_gif(struct Gif *g) { free(g); }
static void start_gif(HWND hwnd, Picture *pic) { (void)hwnd; (void)pic; }
static void schedule_ocr(HWND hwnd, Picture *pic) { (void)hwnd; (void)pic; }
static void toolbar_layout(HWND hwnd, Picture *pic) { (void)hwnd; (void)pic; }
static void toolbar_notice(HWND hwnd, Picture *pic, const wchar_t *msg) { (void)hwnd; (void)pic; (void)msg; }
static void toggle_pin(HWND hwnd, Picture *pic) { (void)hwnd; (void)pic; }
static void inspect_mode(HWND hwnd, Picture *pic, InspectMode mode) { (void)hwnd; (void)pic; (void)mode; }
static void sample_at(HWND hwnd, Picture *pic, POINT pt) { (void)hwnd; (void)pic; (void)pt; }
static int pp_ui_lang(void) { return 0; }
static const wchar_t *tr_viewer_notice_cannot_open_image(int lang) { (void)lang; return L"Cannot open"; }
static IWICImagingFactory *open_imaging(void) { return NULL; }
static void close_imaging(IWICImagingFactory *f) { (void)f; }
static int decode_wic(IWICImagingFactory *f, const wchar_t *path, Picture *pic, bool thumb) {
    (void)f; (void)path; (void)pic; (void)thumb; return -1;
}
static bool prepare_image(Picture *pic, const BYTE *rgba, bool keep, BYTE *spare) {
    (void)pic; (void)rgba; (void)keep; (void)spare; return true;
}
static bool prepare_pixels(Picture *pic, bool rgba) { (void)pic; (void)rgba; return true; }
static void bp_begin(BloodPaint *ui, RECT r, COLORREF c) { (void)c; ui->bounds = r; }
static void bp_rect(BloodPaint *ui, RECT r, COLORREF c, int rad) { (void)ui; (void)r; (void)c; (void)rad; }
static void bp_text(BloodPaint *ui, RECT r, const wchar_t *t, COLORREF c, int px, bool b, UINT f) {
    (void)ui; (void)r; (void)t; (void)c; (void)px; (void)b; (void)f;
}
static void bp_image(BloodPaint *ui, RECT r, const BYTE *p, int w, int h) {
    (void)ui; (void)r; (void)p; (void)w; (void)h;
}
static BloodItem *bp_add(BloodPaint *ui, int kind, RECT r, int x, int w, int h, size_t len) {
    (void)ui; (void)kind; (void)r; (void)x; (void)w; (void)h; (void)len; return NULL;
}
static bool bp_finish(BloodPaint *ui, HDC dc) { (void)ui; (void)dc; return true; }
static const int icon_left_fill = 0, icon_right_fill = 1;
static void paint_mask(BloodPaint *ui, int icon, int x, int y, int sz, COLORREF c) {
    (void)ui; (void)icon; (void)x; (void)y; (void)sz; (void)c;
}
enum { gif_timer = 1 };

// Route gallery allocations through the tracker and SendMessageW through the headless stub.
#define malloc(n)      tracked_malloc(n)
#define calloc(c, s)   tracked_calloc(c, s)
#define realloc(p, n)  tracked_realloc(p, n)
#define free(p)        tracked_free(p)
#define _wcsdup(s)     tracked_wcsdup(s)
#define SendMessageW   stub_send_message
#include TEST_GALLERY_HEADER
#undef malloc
#undef calloc
#undef realloc
#undef free
#undef _wcsdup
#undef SendMessageW

#ifdef BASE_MODE
static const wchar_t *entry_name_at(int i) { return file_title(gallery.files[i].path); }
#else
static const wchar_t *entry_name_at(int i) { return gallery_name(i); }
#endif

static double now_ms(void) {
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)freq.QuadPart;
}

static uint64_t fnv1a_names(void) {
    uint64_t h = 14695981039346656037ull;
    for (int i = 0; i < gallery.count; ++i) {
        const wchar_t *s = entry_name_at(i);
        for (; *s; ++s) {
            h ^= (uint64_t)(uint16_t)*s;
            h *= 1099511628211ull;
        }
        h ^= 0xffu;
        h *= 1099511628211ull;
    }
    return h;
}

static void dump_names(const wchar_t *out_path) {
    FILE *f = _wfopen(out_path, L"wb");
    if (!f) return;
    for (int i = 0; i < gallery.count; ++i) {
        const wchar_t *s = entry_name_at(i);
        char utf8[1024];
        int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, utf8, (int)sizeof(utf8), NULL, NULL);
        if (n > 1) {
            fwrite(utf8, 1, (size_t)(n - 1), f);
            fputc('\n', f);
        }
    }
    fclose(f);
}

static void reset_gallery_state(void) {
    g_track_allocs = true;
    pp_win_gallery_close();
    memset(&gallery, 0, sizeof(gallery));
    g_track_allocs = false;
}

static int cmd_scan(const wchar_t *target_file, int repeats, const wchar_t *dump_path) {
    double best_ms = 1e9, sum_ms = 0;
    int final_count = 0, final_initial = -1;
    uint64_t final_hash = 0;
    size_t peak_b = 0, live_b = 0, allocs = 0;

    for (int r = 0; r < repeats; ++r) {
        reset_alloc_stats();
        g_folder_ready_count = 0;
        g_track_allocs = true;
        if (!pp_win_gallery_init()) return 2;
        gallery.path = tracked_wcsdup(target_file);
        if (!gallery.path) return 2;
        gallery.hwnd = (HWND)(intptr_t)1;

        double t0 = now_ms();
        scan_folder();
        double dt = now_ms() - t0;

        g_track_allocs = false;
        if (dt < best_ms) best_ms = dt;
        sum_ms += dt;
        final_count = gallery.count;
        final_initial = gallery.initial;
        final_hash = fnv1a_names();
        peak_b = g_peak_bytes;
        live_b = g_live_bytes;
        allocs = g_alloc_count;
        if (r == 0 && dump_path && *dump_path) dump_names(dump_path);

        reset_gallery_state();
        if (g_live_bytes != 0) {
            fprintf(stderr, "LEAK: %zu bytes remained live after close!\n", g_live_bytes);
            return 3;
        }
    }

    printf("SCAN count=%d initial=%d ready=%d hash=%016llx best_ms=%.3f avg_ms=%.3f "
           "live_bytes=%zu peak_bytes=%zu allocs=%zu \n",
           final_count, final_initial, g_folder_ready_count, (unsigned long long)final_hash,
           best_ms, sum_ms / repeats, live_b, peak_b, allocs);
    return 0;
}

static int cmd_tile(const wchar_t *dump_path) {
    // Verify current_thumbnail & fill_thumbnail_tile speed and pixel output.
    const int src_w = 3840, src_h = 2160;
    BYTE *src = malloc((size_t)src_w * src_h * 4);
    if (!src) return 2;
    for (int i = 0; i < src_w * src_h; ++i) {
        ((DWORD *)src)[i] = 0xff000000u | ((DWORD)(i * 2654435761u) & 0x00ffffffu);
    }
    Picture pic = {.w = src_w, .h = src_h, .pixels = src};
    double t0 = now_ms();
    Thumbnail th = {0};
    for (int r = 0; r < 200; ++r) {
        free(th.pixels);
        th = current_thumbnail(&pic);
    }
    double cur_ms = now_ms() - t0;

    // Benchmark fill_thumbnail_tile across 25 tiles x 150 frames at 192 DPI (152x116).
    const int tw = 152, th_px = 116, stride = tw;
    BYTE *out = calloc((size_t)tw * th_px * 4, 1);
    if (!th.pixels) return 2;
    if (!out) { free(th.pixels); free(src); return 2; }
    t0 = now_ms();
    for (int r = 0; r < 150 * 25; ++r) {
        fill_thumbnail_tile(out, stride, &th, tw, th_px, 12, (r & 3) == 0, 4, 16,
                            RGB(20, 20, 23), RGB(120, 168, 255));
    }
    double tile_ms = now_ms() - t0;

    // Hash current_thumbnail and fill_thumbnail_tile outputs.
    uint64_t h_cur = 14695981039346656037ull;
    for (size_t i = 0; i < (size_t)th.w * th.h * 4; ++i)
        h_cur = (h_cur ^ th.pixels[i]) * 1099511628211ull;

    // Also render both ringed and non-ringed deterministic sample to file for exact diff.
    BYTE *cmp_buf = calloc((size_t)tw * th_px * 4 * 2, 1);
    if (!cmp_buf) return 2;
    fill_thumbnail_tile(cmp_buf, tw, &th, tw, th_px, 12, false, 4, 16, RGB(20, 20, 23), RGB(120, 168, 255));
    fill_thumbnail_tile(cmp_buf + (size_t)tw * th_px * 4, tw, &th, tw, th_px, 12, true, 4, 16, RGB(20, 20, 23), RGB(120, 168, 255));
    if (dump_path && *dump_path) {
        FILE *f = _wfopen(dump_path, L"wb");
        if (f) {
            fwrite(cmp_buf, 1, (size_t)tw * th_px * 4 * 2, f);
            fill_thumbnail_tile(cmp_buf, 271, &th, 267, 87, 9, true, 3, 12, RGB(250, 245, 240), RGB(7, 29, 33));
            fwrite(cmp_buf, 1, 271 * 87 * 4, f);
            fclose(f);
        }
    }
    printf("TILE cur_ms=%.3f cur_hash=%016llx cur_wh=%dx%d tile_ms=%.3f\n",
           cur_ms, (unsigned long long)h_cur, th.w, th.h, tile_ms);
    free(cmp_buf);
    free(out);
    free(th.pixels);
    free(src);
    return 0;
}

#ifndef BASE_MODE
// Verify bounded-memory sort key fallback produces identical order to direct CompareStringEx.
static int cmd_fallback(void) {
    // Build synthetic 3000 equal-timestamp entries with long shared prefixes to exhaust the key budget.
    const int N = 3000;
    gallery.files = calloc((size_t)N, sizeof(GalleryFile));
    size_t cap = (size_t)N * 140;
    gallery.names = malloc(cap * sizeof(wchar_t));
    if (!gallery.files || !gallery.names) return 2;
    size_t pos = 0;
    for (int i = 0; i < N; ++i) {
        wchar_t buf[160];
        int k = (i * 7919 + 13) % (N / 2);
        int len = swprintf(buf, ARRAYSIZE(buf),
            L"long_shared_prefix_exceeding_the_key_budget_%04d_\u0424\u043e\u0442\u043e.png", k);
        if (len < 0 || pos + len + 1 > cap) return 2;
        wmemcpy(gallery.names + pos, buf, (size_t)len + 1);
        gallery.files[i] = (GalleryFile){{1700000000ull}, (uint32_t)pos, (uint16_t)len, 0};
        pos += (size_t)len + 1;
    }
    gallery.count = N;

    GalleryFile *ref = malloc((size_t)N * sizeof(GalleryFile));
    if (!ref) return 2;
    memcpy(ref, gallery.files, (size_t)N * sizeof(GalleryFile));
    qsort(ref, N, sizeof(*ref), compare_names);
    sort_gallery_files();
    for (int i = 0; i < N; ++i) {
        if (gallery.files[i].modified != 1700000000ull || wcscmp(gallery.names + gallery.files[i].name_offset, gallery.names + ref[i].name_offset) != 0) {
            fprintf(stderr, "FALLBACK MISMATCH at %d\n", i);
            free(ref);
            pp_win_gallery_close();
            return 3;
        }
    }
    free(ref);
    pp_win_gallery_close();

    // Verify long-path (>512 wchars) heap fallback in gallery_full_path and early stop handling.
    reset_alloc_stats();
    g_track_allocs = true;
    if (!pp_win_gallery_init()) return 4;
    size_t dir_len = 540;
    gallery.path = tracked_calloc(dir_len + 16, sizeof(wchar_t));
    gallery.names = tracked_calloc(16, sizeof(wchar_t));
    gallery.files = tracked_calloc(1, sizeof(GalleryFile));
    if (!gallery.path || !gallery.names || !gallery.files) return 4;
    for (size_t i = 0; i < dir_len - 1; ++i) gallery.path[i] = L'a';
    gallery.path[dir_len - 1] = L'\\';
    wcscpy(gallery.path + dir_len, L"img.png");
    wcscpy(gallery.names, L"img.png");
    gallery.dir_len = dir_len;
    gallery.count = 1;
    gallery.files[0] = (GalleryFile){{1ull}, 0, 7, true};
    wchar_t small_buf[32];
    wchar_t *heap_out = NULL;
    const wchar_t *full = NULL;
    if (!gallery_full_path(0, small_buf, ARRAYSIZE(small_buf), &heap_out, &full) ||
        !heap_out || wcscmp(full, gallery.path) != 0) {
        fprintf(stderr, "LONG PATH FALLBACK FAILED\n");
        return 5;
    }
    tracked_free(heap_out);
    gallery.dir_len = SIZE_MAX;
    if (gallery_full_path(0, small_buf, ARRAYSIZE(small_buf), &heap_out, &full)) return 5;
    gallery.dir_len = dir_len;
    pp_win_gallery_stop();
    g_folder_ready_count = 0;
    scan_folder();
    if (g_folder_ready_count != 0) {
        fprintf(stderr, "STOP CANCELLATION FAILED\n");
        return 6;
    }
    pp_win_gallery_close();
    g_track_allocs = false;
    if (g_live_bytes != 0) {
        fprintf(stderr, "LEAK IN UNIT TESTS: %zu bytes\n", g_live_bytes);
        return 7;
    }

    printf("FALLBACK exact=OK count=%d long_path=OK stop_cancel=OK\n", N);
    return 0;
}
#endif

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: scan <file> <repeats> [dump] | tile [dump] | fallback\n");
        return 1;
    }
    fail_growth = !wcscmp(argv[1], L"partial");
    if ((fail_growth || !wcscmp(argv[1], L"scan")) && argc >= 4) {
        return cmd_scan(argv[2], _wtoi(argv[3]), argc >= 5 ? argv[4] : NULL);
    }
    if (!wcscmp(argv[1], L"tile")) {
        return cmd_tile(argc >= 3 ? argv[2] : NULL);
    }
#ifndef BASE_MODE
    if (!wcscmp(argv[1], L"fallback")) {
        return cmd_fallback();
    }
#endif
    return 1;
}
