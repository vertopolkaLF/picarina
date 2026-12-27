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

// Compile the real viewer declarations and folder scanner together. The
// harness never starts the viewer thread or opens an Explorer window.
#define malloc(n)      tracked_malloc(n)
#define calloc(c, s)   tracked_calloc(c, s)
#define realloc(p, n)  tracked_realloc(p, n)
#define free(p)        tracked_free(p)
#define _wcsdup(s)     tracked_wcsdup(s)
#include "viewer.c"
#undef malloc
#undef calloc
#undef realloc
#undef free
#undef _wcsdup

static double now_ms(void) {
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)freq.QuadPart;
}

static uint64_t fnv1a_names(const FolderScan *scan) {
    uint64_t h = 14695981039346656037ull;
    for (int i = 0; i < scan->count; ++i) {
        const wchar_t *s = file_title(scan->files[i].path);
        for (; *s; ++s) {
            h ^= (uint64_t)(uint16_t)*s;
            h *= 1099511628211ull;
        }
        h ^= 0xffu;
        h *= 1099511628211ull;
    }
    return h;
}

static void dump_names(const FolderScan *scan, const wchar_t *out_path) {
    FILE *f = _wfopen(out_path, L"wb");
    if (!f) return;
    for (int i = 0; i < scan->count; ++i) {
        const wchar_t *s = file_title(scan->files[i].path);
        char utf8[1024];
        int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, utf8, (int)sizeof(utf8), NULL, NULL);
        if (n > 1) {
            fwrite(utf8, 1, (size_t)(n - 1), f);
            fputc('\n', f);
        }
    }
    fclose(f);
}

static int cmd_scan(const wchar_t *target_file, int repeats, const wchar_t *dump_path) {
    double best_ms = 1e9, sum_ms = 0;
    int final_count = 0, final_initial = -1, ready = 0;
    uint64_t final_hash = 0;
    size_t peak_b = 0, live_b = 0, allocs = 0;

    for (int r = 0; r < repeats; ++r) {
        reset_alloc_stats();
        g_track_allocs = true;
        FolderScan *scan = tracked_calloc(1, sizeof(*scan));
        if (!scan) return 2;
        scan->path = tracked_wcsdup(target_file);
        scan->index = -1;
        if (!scan->path) return 2;
        double t0 = now_ms();
        scan_folder(NULL, scan);
        double dt = now_ms() - t0;
        if (fail_growth ? scan->ok : !scan->ok) return 4;
        if (dt < best_ms) best_ms = dt;
        sum_ms += dt;
        final_count = scan->count;
        final_initial = scan->index;
        ready = scan->ok && scan->index >= 0;
        final_hash = fnv1a_names(scan);
        peak_b = g_peak_bytes;
        live_b = g_live_bytes;
        allocs = g_alloc_count;
        if (r == 0 && dump_path && *dump_path) dump_names(scan, dump_path);
        free_scan(scan);
        g_track_allocs = false;
        if (g_live_bytes != 0) {
            fprintf(stderr, "LEAK: %zu bytes remained live after close!\n", g_live_bytes);
            return 3;
        }
    }

    printf("SCAN count=%d initial=%d ready=%d hash=%016llx best_ms=%.3f avg_ms=%.3f "
           "live_bytes=%zu peak_bytes=%zu allocs=%zu \n",
           final_count, final_initial, ready, (unsigned long long)final_hash,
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

// Keep the Unicode entry point when GCC drops unused viewer code.
__attribute__((externally_visible)) int wmain(int argc, wchar_t **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: scan <file> <repeats> [dump] | tile [dump] | partial <file> <repeats>\n");
        return 1;
    }
    if (!wcscmp(argv[1], L"cancel") && argc == 3) {
        FolderScan scan = {.path = argv[2], .index = -1};
        gallery.stop = 1;
        g_track_allocs = true;
        scan_folder(NULL, &scan);
        return scan.ok || scan.files || scan.count || g_live_bytes ? 5 : 0;
    }
    fail_growth = !wcscmp(argv[1], L"partial");
    if ((fail_growth || !wcscmp(argv[1], L"scan")) && argc >= 4) {
        return cmd_scan(argv[2], _wtoi(argv[3]), argc >= 5 ? argv[4] : NULL);
    }
    if (!wcscmp(argv[1], L"tile")) {
        return cmd_tile(argc >= 3 ? argv[2] : NULL);
    }
    return 1;
}
