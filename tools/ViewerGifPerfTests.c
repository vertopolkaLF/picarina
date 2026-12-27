// Standalone headless correctness, pixel-equivalence, memory, and speed harness
// for native/viewer_gif.h. Compiles cleanly against either f92c0e0 or current
// native/viewer_gif.h via -DTEST_GIF_HEADER=... without opening any window,
// stealing focus, or touching user data.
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
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

// Exact heap tracker for allocations performed inside viewer_gif.h.
static size_t g_alloc_count = 0;
static bool fail_resize;
static size_t g_live_bytes = 0;
static size_t g_peak_bytes = 0;

typedef struct {
    size_t size;
    size_t magic;
} TrackedHdr;

#define TRACKED_MAGIC ((size_t)0x4749465045524631ull)

static void *tracked_malloc(size_t n) {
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
    size_t n = c * s;
    void *p = tracked_malloc(n);
    if (p && n) memset(p, 0, n);
    return p;
}

static void *tracked_realloc(void *ptr, size_t n) {
    if (fail_resize) return NULL;
    if (!ptr) return tracked_malloc(n);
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
    TrackedHdr *h = ((TrackedHdr *)ptr) - 1;
    if (h->magic != TRACKED_MAGIC) abort();
    h->magic = 0;
    g_live_bytes -= h->size;
    free(h);
}

static void reset_alloc_stats(void) {
    g_alloc_count = g_live_bytes = g_peak_bytes = 0;
}

// Minimal viewer types matching native/viewer.c.
#define CANVAS RGB(20, 20, 23)
#define MAX_PIXELS (64u * 1024u * 1024u)

typedef int PpLang;
static PpLang pp_ui_lang(void) { return 0; }
static const wchar_t *tr_viewer_gif_space_to_pause(PpLang l) { (void)l; return L"PAUSE"; }
static const wchar_t *tr_viewer_gif_paused_resume(PpLang l) { (void)l; return L"PAUSED"; }
static const wchar_t *tr_viewer_gif_space_to_replay(PpLang l) { (void)l; return L"REPLAY"; }
static const wchar_t *tr_viewer_gif_playback_unavailable(PpLang l) { (void)l; return L"UNAVAIL"; }

typedef struct {
    wchar_t format[20];
    const wchar_t *playback;
    bool transparent;
} StatusBar;

typedef struct { int first, count, pos, length; } Span;

struct Gif;
typedef struct {
    UINT w, h;
    BYTE *pixels;
    BYTE *source;
    UINT *blocks;
    struct Gif *gif;
    bool owned;
    double scale, dx, dy;
    StatusBar bar;
    struct { const wchar_t *notice; } tools;
} Picture;

// Controlled virtual clock, viewport, and redraw capture.
static ULONGLONG g_now_ms = 10000;
static BOOL g_iconic = FALSE;
static RECT g_viewport = {0, 0, 1280, 720};
static bool g_redraw_called = false;
static bool g_redraw_full = false;
static RECT g_redraw_rect = {0};

static ULONGLONG stub_tick_count64(void) { return g_now_ms; }
static UINT_PTR stub_set_timer(HWND h, UINT_PTR id, UINT elapse, TIMERPROC fn) {
    (void)h; (void)fn; (void)elapse; return id;
}
static BOOL stub_kill_timer(HWND h, UINT_PTR id) { (void)h; (void)id; return TRUE; }
static BOOL stub_is_iconic(HWND h) { (void)h; return g_iconic; }
static BOOL stub_get_cursor_pos(LPPOINT pt) { (void)pt; return FALSE; }
static BOOL stub_screen_to_client(HWND h, LPPOINT pt) { (void)h; (void)pt; return FALSE; }

static RECT image_area(HWND hwnd, const Picture *pic) {
    (void)hwnd; (void)pic; return g_viewport;
}

static double view_scale(const Picture *pic, RECT client) {
    if (pic->scale > 0) return pic->scale;
    int cw = client.right - client.left;
    int ch = client.bottom - client.top;
    double sx = (double)cw / (double)pic->w;
    double sy = (double)ch / (double)pic->h;
    double s = sx < sy ? sx : sy;
    return s < 1.0 ? s : 1.0;
}

static Span visible_span(UINT pixels, int viewport, double offset, double scale) {
    double origin = (viewport - pixels * scale) * 0.5 + offset;
    int first = (int)fmax(0, floor(-origin / scale));
    int end = (int)fmin(pixels, ceil((viewport - origin) / scale));
    int pos = (int)round(origin + first * scale);
    int length = (int)round(origin + end * scale) - pos;
    return (Span){first, end - first, pos, length > 0 ? length : 1};
}

static void image_spans(const Picture *pic, RECT client, Span *x, Span *y) {
    double scale = view_scale(pic, client);
    *x = visible_span(pic->w, client.right, pic->dx, scale);
    *y = visible_span(pic->h, client.bottom - client.top, pic->dy, scale);
    y->pos += client.top;
}

static void viewer_redraw(HWND hwnd, Picture *pic, const RECT *area) {
    (void)hwnd; (void)pic;
    g_redraw_called = true;
    if (!area) {
        g_redraw_full = true;
        g_redraw_rect = g_viewport;
    } else {
        g_redraw_full = false;
        g_redraw_rect = *area;
    }
}

static void schedule_ocr(HWND hwnd, Picture *pic) { (void)hwnd; (void)pic; }
static void sample_at(HWND hwnd, Picture *pic, POINT pt) { (void)hwnd; (void)pic; (void)pt; }

#include "../native/viewer_pixels.h"
#include "../native/viewer_scale.h"

#ifndef TEST_GIF_HEADER
#define TEST_GIF_HEADER "../native/viewer_gif.h"
#endif

// Route viewer_gif.h allocations and Win32 timer/clock calls through headless stubs.
#define malloc(n)            tracked_malloc(n)
#define calloc(c, s)         tracked_calloc(c, s)
#define realloc(p, n)        tracked_realloc(p, n)
#define free(p)              tracked_free(p)
#define GetTickCount64       stub_tick_count64
#define SetTimer             stub_set_timer
#define KillTimer            stub_kill_timer
#define IsIconic             stub_is_iconic
#define GetCursorPos         stub_get_cursor_pos
#define ScreenToClient       stub_screen_to_client
#ifdef FORCE_BGRA
#undef IWICBitmapFrameDecode_CopyPalette
#define IWICBitmapFrameDecode_CopyPalette(frame, palette) E_FAIL
#endif
#include TEST_GIF_HEADER
#undef malloc
#undef calloc
#undef realloc
#undef free
#undef GetTickCount64
#undef SetTimer
#undef KillTimer
#undef IsIconic
#undef GetCursorPos
#undef ScreenToClient

static double now_ms(void) {
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)freq.QuadPart;
}

static uint64_t fnv1a_bytes(const void *data, size_t len) {
    const BYTE *p = data;
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static bool open_gif_file(IWICImagingFactory *factory, const wchar_t *path, Picture *pic) {
    memset(pic, 0, sizeof(*pic));
    IWICBitmapDecoder *dec = NULL;
    if (FAILED(IWICImagingFactory_CreateDecoderFromFilename(factory, path, NULL, GENERIC_READ,
            WICDecodeMetadataCacheOnDemand, &dec))) return false;
    bool ok = load_gif(path, dec, pic);
    IWICBitmapDecoder_Release(dec);
    return ok;
}

static void close_gif_pic(Picture *pic) {
    free_gif(pic->gif);
    pic->gif = NULL;
    tracked_free(pic->pixels);
    pic->pixels = NULL;
}

static void do_rotate_90(Picture *pic) {
    BYTE *temp = malloc(4 * (size_t)pic->w * pic->h);
    if (!temp) abort();
    rotate_pixels(pic->pixels, temp, pic->w, pic->h);
    memcpy(pic->pixels, temp, 4 * (size_t)pic->w * pic->h);
    free(temp);
    UINT old_w = pic->w;
    pic->w = pic->h;
    pic->h = old_w;
    rotate_gif(pic);
}

static bool step_gif(Picture *pic) {
    if (!gif_playing(pic)) return false;
    g_now_ms = pic->gif->due;
    g_redraw_called = false;
    g_redraw_full = false;
    SetRectEmpty(&g_redraw_rect);
    advance_gif((HWND)(intptr_t)1, pic);
    return true;
}

// Render clipped region using scale_preview / scale_nearest / 1:1 into a DIB.
static bool render_scaled_clip(const Picture *pic, DWORD *fb, int fbw, int fbh,
                               Span x, Span y, RECT clip) {
    RECT dest = {x.pos, y.pos, x.pos + x.length, y.pos + y.length};
    RECT bounds = {0, 0, fbw, fbh};
    if (!IntersectRect(&clip, &clip, &dest) || !IntersectRect(&clip, &clip, &bounds)) return true;
    DWORD *out = fb + (size_t)clip.top * fbw + clip.left;
    const BYTE *src = pic->pixels + 4 * ((size_t)y.first * pic->w + x.first);
    RECT rel = clip;
    OffsetRect(&rel, -x.pos, -y.pos);
    if (x.count == x.length && y.count == y.length) {
        for (int j = rel.top; j < rel.bottom; ++j) {
            const BYTE *row = src + 4 * ((size_t)j * pic->w + rel.left);
            DWORD *dst = out + (size_t)(j - rel.top) * fbw;
            for (int i = 0; i < rel.right - rel.left; ++i)
                dst[i] = read_bgra(row + 4 * i) | 0xff000000u;
        }
        return true;
    }
    if (x.count > x.length && y.count > y.length)
        return scale_preview(src, (int)pic->w, x.count, y.count, out, fbw, x.length, y.length, rel);
    if (x.count <= x.length && y.count <= y.length)
        return scale_nearest(src, (int)pic->w, x.count, y.count, out, fbw, x.length, y.length, rel);
    return false;
}

// Reference render via Windows GDI StretchDIBits (HALFTONE or COLORONCOLOR).
static bool render_gdi_clip(const Picture *pic, DWORD *out_bits, int fbw, int fbh,
                            Span x, Span y, RECT image) {
    BITMAPINFO bi = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER),
        .biWidth = fbw, .biHeight = -fbh, .biPlanes = 1, .biBitCount = 32}};
    HDC dc = CreateCompatibleDC(NULL);
    DWORD *bits = NULL;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
    if (!dc || !bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        if (dc) DeleteDC(dc);
        return false;
    }
    HGDIOBJ old = SelectObject(dc, bmp);
    memset(bits, 0x11, (size_t)fbw * fbh * 4);
    IntersectClipRect(dc, image.left, image.top, image.right, image.bottom);
    SetStretchBltMode(dc, (x.count < x.length || y.count < y.length) ? COLORONCOLOR : HALFTONE);
    SetBrushOrgEx(dc, 0, 0, NULL);
    BITMAPINFO sbi = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER),
        .biWidth = (LONG)pic->w, .biHeight = -y.count, .biPlanes = 1, .biBitCount = 32}};
    int drawn = StretchDIBits(dc, x.pos, y.pos, x.length, y.length, x.first, 0, x.count, y.count,
                  pic->pixels + 4 * (size_t)pic->w * y.first, &sbi, DIB_RGB_COLORS, SRCCOPY);
    bool ok = drawn > 0 && GdiFlush();
    for (int j = image.top; j < image.bottom; ++j)
        for (int i = image.left; i < image.right; ++i)
            out_bits[(size_t)j * fbw + i] = bits[(size_t)j * fbw + i] | 0xff000000u;
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    return ok;
}

static int cmd_verify(IWICImagingFactory *factory, const wchar_t *path, int loops,
                      int rotate_every, const wchar_t *trace_out) {
    reset_alloc_stats();
    Picture pic;
    if (!open_gif_file(factory, path, &pic)) {
        fprintf(stderr, "Failed to open GIF\n");
        return 2;
    }
    start_gif((HWND)(intptr_t)1, &pic);
    FILE *tf = _wfopen(trace_out, L"wb");
    if (!tf) return 6;
    UINT total_steps = pic.gif->count * (UINT)loops;
    uint64_t combined_hash = 14695981039346656037ull;

    // Frame 0 hash
    uint64_t h0 = fnv1a_bytes(pic.pixels, 4 * (size_t)pic.w * pic.h);
    combined_hash = (combined_hash ^ h0) * 1099511628211ull;
    fprintf(tf, "0 idx=%u wh=%ux%u tr=%d delay=%u ended=%d hash=%016llx\n",
                    pic.gif->index, pic.w, pic.h, (int)pic.bar.transparent,
                    pic.gif->delay, (int)pic.gif->ended, (unsigned long long)h0);

    size_t paused_live = 0;
    for (UINT step = 1; step < total_steps; ++step) {
        if (rotate_every > 0 && (step % (UINT)rotate_every) == 0) {
            // Pause, rotate, measure paused memory, resume
            toggle_gif((HWND)(intptr_t)1, &pic);
            do_rotate_90(&pic);
            toggle_gif((HWND)(intptr_t)1, &pic);
        }
        if (!step_gif(&pic) || pic.gif->ended) return 5;
        uint64_t h = fnv1a_bytes(pic.pixels, 4 * (size_t)pic.w * pic.h);
        combined_hash = (combined_hash ^ h) * 1099511628211ull;
        fprintf(tf, "%u idx=%u wh=%ux%u tr=%d delay=%u ended=%d hash=%016llx\n",
                        step, pic.gif->index, pic.w, pic.h, (int)pic.bar.transparent,
                        pic.gif->delay, (int)pic.gif->ended, (unsigned long long)h);
    }

    // Measure paused live bytes at end of active playback
    if (!pic.gif->ended && !pic.gif->paused) {
        toggle_gif((HWND)(intptr_t)1, &pic);
        paused_live = g_live_bytes;
    }

    size_t base_bytes = 4 * (size_t)pic.gif->w * pic.gif->h + pic.gif->size + sizeof(Gif);
    size_t peak_extra = g_peak_bytes > base_bytes ? g_peak_bytes - base_bytes : 0;
    size_t paused_extra = paused_live > base_bytes ? paused_live - base_bytes : 0;
    size_t allocs = g_alloc_count;

    if (ferror(tf) || fclose(tf)) return 6;
    close_gif_pic(&pic);
    if (g_live_bytes != 0) {
        fprintf(stderr, "MEMORY LEAK in verify: %zu bytes live!\n", g_live_bytes);
        return 3;
    }

    printf("VERIFY steps=%u hash=%016llx allocs=%zu peak_extra=%zu paused_extra=%zu\n",
           total_steps, (unsigned long long)combined_hash, allocs, peak_extra, paused_extra);
    return 0;
}

static int cmd_bench(IWICImagingFactory *factory, const wchar_t *path, int loops,
                     int turns, int with_paint) {
    reset_alloc_stats();
    g_viewport = (RECT){0, 0, 1280, 720};
    Picture pic;
    double t_load0 = now_ms();
    if (!open_gif_file(factory, path, &pic)) return 2;
    double load_ms = now_ms() - t_load0;

    for (int t = 0; t < (turns & 3); ++t) do_rotate_90(&pic);
    start_gif((HWND)(intptr_t)1, &pic);

    size_t base_bytes = 4 * (size_t)pic.gif->w * pic.gif->h + pic.gif->size + sizeof(Gif);
    size_t allocs_before = g_alloc_count;
    g_peak_bytes = g_live_bytes;

    int fbw = g_viewport.right, fbh = g_viewport.bottom;
    DWORD *fb = NULL, *ref = NULL;
    if (with_paint) {
        fb = calloc((size_t)fbw * fbh, 4);
        ref = calloc((size_t)fbw * fbh, 4);
        Span x, y;
        image_spans(&pic, g_viewport, &x, &y);
        RECT image = {x.pos, y.pos, x.pos + x.length, y.pos + y.length};
        IntersectRect(&image, &image, &g_viewport);
        if (!render_scaled_clip(&pic, fb, fbw, fbh, x, y, image)) abort();
    }

    UINT frames = pic.gif->count * (UINT)loops;
    double decode_ms = 0, paint_ms = 0;
    uint64_t final_hash = 14695981039346656037ull;

    for (UINT step = 1; step <= frames; ++step) {
        double t0 = now_ms();
        if (!step_gif(&pic) || pic.gif->ended) return 5;
        double t1 = now_ms();
        decode_ms += (t1 - t0);

        if (with_paint) {
            Span x, y;
            image_spans(&pic, g_viewport, &x, &y);
            RECT image = {x.pos, y.pos, x.pos + x.length, y.pos + y.length};
            IntersectRect(&image, &image, &g_viewport);
            double p0 = now_ms();
            if (g_redraw_called) {
                RECT clip = g_redraw_full ? image : g_redraw_rect;
                if (!render_scaled_clip(&pic, fb, fbw, fbh, x, y, clip)) abort();
            }
            double p1 = now_ms();
            paint_ms += (p1 - p0);

            // Verify bit-exact equivalence against full-frame scale_preview on loop 1!
            if (step <= pic.gif->count) {
                memset(ref, 0, (size_t)fbw * fbh * 4);
                if (!render_scaled_clip(&pic, ref, fbw, fbh, x, y, image)) abort();
                for (int j = image.top; j < image.bottom; ++j) {
                    for (int i = image.left; i < image.right; ++i) {
                        if (fb[(size_t)j * fbw + i] != ref[(size_t)j * fbw + i]) {
                            fprintf(stderr, "DIRTY PAINT MISMATCH step=%u at (%d,%d): got=%08lx exp=%08lx\n",
                                    step, i, j, fb[(size_t)j * fbw + i], ref[(size_t)j * fbw + i]);
                            free(fb); free(ref); close_gif_pic(&pic);
                            return 4;
                        }
                    }
                }
            }
        }
        if (step <= pic.gif->count) {
            final_hash = (final_hash ^ fnv1a_bytes(pic.pixels, 4 * (size_t)pic.w * pic.h)) * 1099511628211ull;
        }
    }

    size_t play_allocs = g_alloc_count - allocs_before;
    size_t peak_extra = g_peak_bytes > base_bytes ? g_peak_bytes - base_bytes : 0;

    // Pause and measure live extra bytes while paused.
    toggle_gif((HWND)(intptr_t)1, &pic);
    size_t paused_extra = g_live_bytes > base_bytes ? g_live_bytes - base_bytes : 0;

    free(fb);
    free(ref);
    close_gif_pic(&pic);
    if (g_live_bytes != 0) {
        fprintf(stderr, "MEMORY LEAK in bench: %zu bytes live!\n", g_live_bytes);
        return 3;
    }

    printf("BENCH frames=%u load_ms=%.3f decode_ms=%.3f per_frame_ms=%.3f paint_ms=%.3f "
           "play_allocs=%zu peak_extra_kb=%.1f paused_extra_kb=%.1f hash=%016llx\n",
           frames, load_ms, decode_ms, decode_ms / (double)frames, paint_ms,
           play_allocs, (double)peak_extra / 1024.0, (double)paused_extra / 1024.0,
           (unsigned long long)final_hash);
    return 0;
}

static int cmd_edges(IWICImagingFactory *factory, const wchar_t *dir) {
    wchar_t path[MAX_PATH];

    // 1. Still 1-frame GIF must be rejected by load_gif.
    swprintf(path, MAX_PATH, L"%ls\\still.gif", dir);
    Picture pic;
    if (open_gif_file(factory, path, &pic)) {
        fprintf(stderr, "EDGE FAIL: still.gif should return false\n");
        close_gif_pic(&pic);
        return 10;
    }

    // 2. Finite loop=1 (plays 2 passes, ends, then Space replays; check ended memory!).
    reset_alloc_stats();
    swprintf(path, MAX_PATH, L"%ls\\finite_d3.gif", dir);
    if (!open_gif_file(factory, path, &pic)) {
        fprintf(stderr, "EDGE FAIL: finite_d3.gif open\n");
        return 11;
    }
    size_t base_bytes = 4 * (size_t)pic.gif->w * pic.gif->h + pic.gif->size + sizeof(Gif);
    start_gif((HWND)(intptr_t)1, &pic);
    int steps = 0;
    while (!pic.gif->ended && steps < 100) { step_gif(&pic); ++steps; }
    if (!pic.gif->ended || steps != 8) {
        fprintf(stderr, "EDGE FAIL: finite_d3 ended=%d steps=%d (exp 8)\n", (int)pic.gif->ended, steps);
        close_gif_pic(&pic);
        return 12;
    }
    size_t ended_extra = g_live_bytes > base_bytes ? g_live_bytes - base_bytes : 0;
    // Replay via toggle_gif
    toggle_gif((HWND)(intptr_t)1, &pic);
    if (pic.gif->ended || pic.gif->index != 0 || pic.gif->completed != 0) {
        fprintf(stderr, "EDGE FAIL: finite_d3 replay state\n");
        close_gif_pic(&pic);
        return 13;
    }
    uint64_t replay_h0 = fnv1a_bytes(pic.pixels, 4 * (size_t)pic.w * pic.h);
    close_gif_pic(&pic);
    if (g_live_bytes != 0) return 14;

    // 3. Play-once (no loop extension): plays 1 pass, ends.
    reset_alloc_stats();
    swprintf(path, MAX_PATH, L"%ls\\once.gif", dir);
    if (!open_gif_file(factory, path, &pic)) return 15;
    start_gif((HWND)(intptr_t)1, &pic);
    steps = 0;
    while (!pic.gif->ended && steps < 50) { step_gif(&pic); ++steps; }
    if (!pic.gif->ended || steps != 3) {
        fprintf(stderr, "EDGE FAIL: once ended=%d steps=%d (exp 3)\n", (int)pic.gif->ended, steps);
        close_gif_pic(&pic);
        return 16;
    }
    close_gif_pic(&pic);
    if (g_live_bytes != 0) return 17;

    // 4. Truncated/corrupt tail frame: must leave last good frame untouched and end cleanly.
    reset_alloc_stats();
    swprintf(path, MAX_PATH, L"%ls\\corrupt_tail.gif", dir);
    if (!open_gif_file(factory, path, &pic)) return 18;
    start_gif((HWND)(intptr_t)1, &pic);
    // Advance through good frames until failure
    uint64_t last_good_hash = fnv1a_bytes(pic.pixels, 4 * (size_t)pic.w * pic.h);
    int good_steps = 0;
    while (!pic.gif->ended && good_steps < 20) {
        uint64_t prev_h = last_good_hash;
        step_gif(&pic);
        if (pic.gif->ended) {
            uint64_t cur_h = fnv1a_bytes(pic.pixels, 4 * (size_t)pic.w * pic.h);
            if (cur_h != prev_h) {
                fprintf(stderr, "EDGE FAIL: corrupt tail mutated canvas!\n");
                close_gif_pic(&pic);
                return 19;
            }
            break;
        }
        last_good_hash = fnv1a_bytes(pic.pixels, 4 * (size_t)pic.w * pic.h);
        ++good_steps;
    }
    if (!pic.gif->ended) {
        fprintf(stderr, "EDGE FAIL: corrupt tail did not end\n");
        close_gif_pic(&pic);
        return 20;
    }
    close_gif_pic(&pic);
    if (g_live_bytes != 0) return 21;

    // 5. File deleted while paused (verifies no file handle is retained).
    reset_alloc_stats();
    swprintf(path, MAX_PATH, L"%ls\\deleteme.gif", dir);
    if (!open_gif_file(factory, path, &pic)) return 22;
    start_gif((HWND)(intptr_t)1, &pic);
    toggle_gif((HWND)(intptr_t)1, &pic); // pause
    if (!DeleteFileW(path)) {
        fprintf(stderr, "EDGE FAIL: could not delete file while paused (err=%lu)\n", GetLastError());
        close_gif_pic(&pic);
        return 23;
    }
    toggle_gif((HWND)(intptr_t)1, &pic); // resume
    step_gif(&pic);
    uint64_t del_h = fnv1a_bytes(pic.pixels, 4 * (size_t)pic.w * pic.h);
    close_gif_pic(&pic);
    if (g_live_bytes != 0) return 24;

    // 6. Minimized window (IsIconic): trims idle memory and does not advance frame.
    reset_alloc_stats();
    swprintf(path, MAX_PATH, L"%ls\\delta_1080p.gif", dir);
    if (!open_gif_file(factory, path, &pic)) return 25;
    size_t dbase = 4 * (size_t)pic.gif->w * pic.gif->h + pic.gif->size + sizeof(Gif);
    start_gif((HWND)(intptr_t)1, &pic);
    step_gif(&pic);
    UINT idx_before = pic.gif->index;
    g_iconic = TRUE;
    step_gif(&pic);
    g_iconic = FALSE;
    size_t iconic_extra = g_live_bytes > dbase ? g_live_bytes - dbase : 0;
    if (pic.gif->index != idx_before) {
        fprintf(stderr, "EDGE FAIL: advanced frame while iconic\n");
        close_gif_pic(&pic);
        return 26;
    }
    close_gif_pic(&pic);
    if (g_live_bytes != 0) return 27;

#ifndef BASE_MODE
    // The first disposal=3 allocation fails after decoding, before the canvas changes.
    swprintf(path, MAX_PATH, L"%ls\\finite_d3.gif", dir);
    if (!open_gif_file(factory, path, &pic)) return 31;
    start_gif((HWND)(intptr_t)1, &pic);
    fail_resize = true;
    step_gif(&pic);
    fail_resize = false;
    if (!pic.gif->ended || pic.gif->index ||
        fnv1a_bytes(pic.pixels, 4 * (size_t)pic.w * pic.h) != replay_h0) return 32;
    close_gif_pic(&pic);
    if (g_live_bytes) return 33;
#endif

    // Compare clipped GDI draws against full renders across rotations and zoom levels.
    swprintf(path, MAX_PATH, L"%ls\\delta_mixed.gif", dir);
    const struct { double scale, dx, dy; int w, h; } views[] = {
        {0.0, 0.0, 0.0, 480, 320},      // fit downscale
        {1.0, 0.0, 0.0, 800, 600},      // 1:1 actual size
        {2.5, 45.0, -30.0, 600, 400},   // zoomed in + panned (some patches off-screen!)
        {0.37, 12.0, -7.0, 300, 200},   // fractional odd downscale
        {3.33, -120.0, 80.0, 500, 350}, // fractional odd upscale + pan
    };
    for (int rot = 0; rot < 4; ++rot) {
        for (unsigned v = 0; v < ARRAYSIZE(views); ++v) {
            if (!open_gif_file(factory, path, &pic)) return 28;
            for (int r = 0; r < rot; ++r) do_rotate_90(&pic);
            g_viewport = (RECT){0, 0, views[v].w, views[v].h};
            pic.scale = views[v].scale;
            pic.dx = views[v].dx;
            pic.dy = views[v].dy;
            start_gif((HWND)(intptr_t)1, &pic);
            int fbw = views[v].w, fbh = views[v].h;
            DWORD *fb = calloc((size_t)fbw * fbh, 4);
            DWORD *ref = calloc((size_t)fbw * fbh, 4);
            Span x, y;
            image_spans(&pic, g_viewport, &x, &y);
            RECT image = {x.pos, y.pos, x.pos + x.length, y.pos + y.length};
            IntersectRect(&image, &image, &g_viewport);
            if (!render_gdi_clip(&pic, fb, fbw, fbh, x, y, image)) abort();
            for (UINT s = 1; s < pic.gif->count * 2; ++s) {
                if (!step_gif(&pic) || pic.gif->ended) return 34;
                image_spans(&pic, g_viewport, &x, &y);
                image = (RECT){x.pos, y.pos, x.pos + x.length, y.pos + y.length};
                IntersectRect(&image, &image, &g_viewport);
                if (!render_gdi_clip(&pic, ref, fbw, fbh, x, y, image)) abort();
                if (g_redraw_called) {
                    RECT clip = g_redraw_full ? image : g_redraw_rect;
                    IntersectRect(&clip, &clip, &image);
                    if (!IsRectEmpty(&clip) && !render_gdi_clip(&pic, fb, fbw, fbh, x, y, clip))
                        return 30;
                }
                for (int j = image.top; j < image.bottom; ++j) {
                    for (int i = image.left; i < image.right; ++i) {
                        if (fb[(size_t)j * fbw + i] != ref[(size_t)j * fbw + i]) {
                            fprintf(stderr, "GDI DIRTY MISMATCH rot=%d view=%u step=%u at (%d,%d)\n",
                                    rot, v, s, i, j);
                            free(fb); free(ref); close_gif_pic(&pic);
                            return 29;
                        }
                    }
                }
            }
            free(fb);
            free(ref);
            close_gif_pic(&pic);
            if (g_live_bytes) return 35;
        }
    }

    printf("EDGES ok=1 ended_extra=%zu iconic_extra=%zu replay_h0=%016llx del_h=%016llx\n",
           ended_extra, iconic_extra, (unsigned long long)replay_h0, (unsigned long long)del_h);

    return 0;
}

int wmain(int argc, wchar_t **argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (argc < 3) {
        fprintf(stderr, "Usage: verify <gif> <loops> <rot_every> <trace> | bench <gif> <loops> <turns> <paint> | edges <dir>\n");
        return 1;
    }
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED))) return 1;
    IWICImagingFactory *factory = NULL;
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWICImagingFactory, (void **)&factory))) {
        CoUninitialize();
        return 1;
    }
    int rc = 1;
    if (!wcscmp(argv[1], L"verify") && argc >= 6) {
        rc = cmd_verify(factory, argv[2], _wtoi(argv[3]), _wtoi(argv[4]), argv[5]);
    } else if (!wcscmp(argv[1], L"bench") && argc >= 6) {
        rc = cmd_bench(factory, argv[2], _wtoi(argv[3]), _wtoi(argv[4]), _wtoi(argv[5]));
    } else if (!wcscmp(argv[1], L"edges") && argc >= 3) {
        rc = cmd_edges(factory, argv[2]);
    }
    IWICImagingFactory_Release(factory);
    CoUninitialize();
    return rc;
}
