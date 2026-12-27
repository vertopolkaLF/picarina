// Standalone headless correctness and performance test for native/viewer_ocr.h.
// Compiles cleanly against either current or baseline viewer_ocr.h via
// -DTEST_OCR_HEADER=... without opening windows, touching the clipboard,
// user data, or running external OCR services.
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
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

// Track exact heap allocation counts and live/peak bytes during OCR layout/gray.
static size_t g_alloc_count = 0;
static size_t g_free_count = 0;
static size_t g_live_bytes = 0;
static size_t g_peak_bytes = 0;
static bool g_track_allocs = false;

typedef struct {
    size_t size;
    size_t magic;
} TrackedHdr;

#define TRACKED_MAGIC ((size_t)0x4F43525045524621ull)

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
    TrackedHdr *old_h = ((TrackedHdr *)ptr) - 1;
    if (old_h->magic != TRACKED_MAGIC) return realloc(ptr, n);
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
    if (h->magic != TRACKED_MAGIC) { free(ptr); return; }
    h->magic = 0;
    ++g_free_count;
    g_live_bytes -= h->size;
    free(h);
}

static void reset_alloc_stats(void) {
    g_alloc_count = g_free_count = g_live_bytes = g_peak_bytes = 0;
}

// Minimal viewer stubs required by viewer_pixels.h and viewer_ocr.h.
#define CANVAS RGB(20, 20, 23)

typedef struct {
    const wchar_t *ocr;
    bool transparent;
    UINT dpi;
} StatusBar;

typedef struct {
    UINT w, h;
    BYTE *pixels;
    BYTE *source;
    UINT *blocks;
    bool owned;
    StatusBar bar;
    POINT last;
} Picture;

typedef struct { int first, count, pos, length; } Span;
typedef int32_t (*OcrEmit)(void *, uint32_t, const float *, const uint16_t *, size_t);
typedef int PpLang;

static PpLang pp_ui_lang(void) { return 0; }
static const wchar_t *tr_viewer_ocr_unavailable(PpLang lang) { (void)lang; return L"unavailable"; }
static const wchar_t *tr_viewer_ocr_ready(PpLang lang) { (void)lang; return L"ready"; }
static int dp(const Picture *pic, int n) { (void)pic; return n; }
static void viewer_redraw(HWND hwnd, Picture *pic, const RECT *area) { (void)hwnd; (void)pic; (void)area; }
static bool gif_playing(const Picture *pic) { (void)pic; return false; }
static RECT image_area(HWND hwnd, const Picture *pic) { (void)hwnd; (void)pic; return (RECT){0, 0, 1920, 1080}; }
static void image_spans(const Picture *pic, RECT area, Span *x, Span *y) {
    (void)area;
    *x = (Span){0, (int)pic->w, 0, (int)pic->w};
    *y = (Span){0, (int)pic->h, 0, (int)pic->h};
}

static int g_fake_ocr_calls = 0;
static int g_fake_ocr_emitted = 0;
static bool g_fake_ocr_cancel_midway = false;
static HWND g_fake_hwnd = NULL;
static Picture *g_fake_pic = NULL;

static void schedule_ocr(HWND hwnd, Picture *pic);

static int32_t pp_viewer_ocr(const uint8_t *gray, uint32_t w, uint32_t h, void *ctx, OcrEmit emit) {
    (void)gray;
    ++g_fake_ocr_calls;
    g_fake_ocr_emitted = 0;
    static const uint16_t word_text[] = {L'P', L'i', L'c', L'a', L'r', L'i', L'n', L'a'};
    for (int i = 0; i < 64; ++i) {
        if (g_fake_ocr_cancel_midway && i == 5 && g_fake_pic) {
            schedule_ocr(g_fake_hwnd, g_fake_pic);
        }
        float x0 = (float)(10 + (i % 8) * 100);
        float y0 = (float)(10 + (i / 8) * 40);
        if (x0 + 80 >= (float)w || y0 + 30 >= (float)h) break;
        float box[4] = {x0, y0, x0 + 80.0f, y0 + 30.0f};
        if (!emit(ctx, (uint32_t)(i / 8), box, word_text, 8)) return 0;
        ++g_fake_ocr_emitted;
    }
    return 1;
}

#include "viewer_pixels.h"

#define malloc tracked_malloc
#define calloc tracked_calloc
#define realloc tracked_realloc
#define free tracked_free

#ifndef TEST_OCR_HEADER
#define TEST_OCR_HEADER "viewer_ocr.h"
#define TEST_EXPECT_CANCEL 1
#endif
// Keep schedule_ocr and run_ocr entirely inside the test.
#define SetTimer(...) ((void)0)
#define PostMessageW(...) TRUE
#include TEST_OCR_HEADER
#undef PostMessageW
#undef SetTimer

#undef malloc
#undef calloc
#undef realloc
#undef free

static double now_ms(void) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return 1000.0 * (double)c.QuadPart / (double)f.QuadPart;
}

// Reference scalar viewer_gray matching the original algorithm.
static BYTE *ref_viewer_gray(const Picture *pic, UINT *w, UINT *h, bool white_background) {
    UINT longest = pic->w > pic->h ? pic->w : pic->h;
    double scale = fmin(1, 4096.0 / longest);
    UINT width = (UINT)fmax(1, round(pic->w * scale));
    UINT height = (UINT)fmax(1, round(pic->h * scale));
    BYTE *gray = malloc((size_t)width * height);
    if (!gray) return NULL;
    *w = width;
    *h = height;
    for (UINT y = 0; y < height; ++y) {
        UINT sy = (UINT)((y + 0.5) * pic->h / height);
        const BYTE *row = pic->pixels + 4 * (size_t)sy * pic->w;
        for (UINT x = 0; x < width; ++x) {
            UINT sx = pic->w == width ? x : (UINT)((x + 0.5) * pic->w / width);
            DWORD original;
            const BYTE *p = row + 4 * (size_t)sx;
            if (white_background && pic->source && p[3] && p[3] != 255) {
                original = original_bgra(pic, sy * pic->w + sx);
                p = (const BYTE *)&original;
            }
            gray[(size_t)y * width + x] = viewer_luma(p, white_background);
        }
    }
    return gray;
}

// Reference column-major refine_cuts matching the original algorithm.
static void ref_refine_cuts(const OcrJob *job, OcrWord *word) {
    int left = (int)fmax(0, floor(word->left * job->w));
    int top = (int)fmax(0, floor(word->top * job->h) - 1);
    int right = (int)fmin(job->w, ceil(word->right * job->w));
    int bottom = (int)fmin(job->h, ceil(word->bottom * job->h) + 1);
    int width = right - left;
    if (!job->gray || width < word->letters * 2 || bottom - top < 3) return;
    int *gaps = malloc((size_t)width * sizeof(int));
    if (!gaps) return;
    int count = 0, blank = -1;
    for (int x = 0; x < width; ++x) {
        int low = 255, high = 0;
        for (int y = top; y < bottom; ++y) {
            int v = job->gray[(size_t)y * job->w + left + x];
            if (v < low) low = v;
            if (v > high) high = v;
        }
        if (high - low < 24) {
            if (blank < 0) blank = x;
        } else if (blank >= 0) {
            if (blank > 0) gaps[count++] = blank + x;
            blank = -1;
        }
    }
    OcrCut *cuts = word->cuts;
    int gap = 0;
    for (int i = 1; i < word->letters && count; ++i) {
        double expected = cuts[i].fraction;
        while (gap + 1 < count && gaps[gap] + gaps[gap + 1] < 4 * width * expected) ++gap;
        double at = gaps[count == word->letters - 1 ? i - 1 : gap] / (2.0 * width);
        double radius = 0.45 * fmin(expected - cuts[i - 1].fraction, cuts[i + 1].fraction - expected);
        if (count == word->letters - 1 || fabs(at - expected) < radius)
            cuts[i].fraction = at;
    }
    free(gaps);
}

static bool test_gray_equivalence(void) {
    // 1. Exhaustive 24-bit RGB equivalence (all 16,777,216 colors in 4096x4096).
    Picture full = {0};
    full.w = 4096;
    full.h = 4096;
    full.pixels = malloc((size_t)full.w * full.h * 4);
    if (!full.pixels) return false;
    for (uint32_t i = 0; i < 4096u * 4096u; ++i) {
        full.pixels[4 * i + 0] = (BYTE)(i & 255);
        full.pixels[4 * i + 1] = (BYTE)((i >> 8) & 255);
        full.pixels[4 * i + 2] = (BYTE)((i >> 16) & 255);
        full.pixels[4 * i + 3] = (BYTE)((i >> 5) & 255);
    }
    UINT w1 = 0, h1 = 0, w2 = 0, h2 = 0;
    BYTE *g1 = viewer_gray(&full, &w1, &h1, false);
    BYTE *g2 = ref_viewer_gray(&full, &w2, &h2, false);
    bool ok = g1 && g2 && w1 == w2 && h1 == h2 && memcmp(g1, g2, (size_t)w1 * h1) == 0;
    free(g1);
    free(g2);
    if (!ok) { printf("FAIL: exhaustive 24-bit RGB opaque mismatch\n"); free(full.pixels); return false; }

    // Same 4096x4096 with white_background=true and mixed alpha (no pic->source, GIF-like).
    g1 = viewer_gray(&full, &w1, &h1, true);
    g2 = ref_viewer_gray(&full, &w2, &h2, true);
    ok = g1 && g2 && w1 == w2 && h1 == h2 && memcmp(g1, g2, (size_t)w1 * h1) == 0;
    free(g1);
    free(g2);
    free(full.pixels);
    if (!ok) { printf("FAIL: 4096x4096 white_background mixed alpha mismatch\n"); return false; }

    // 2. Non-multiple-of-16 dimensions, downscaling, and packed pic->blocks transparency.
    const UINT dims[][2] = {{17, 13}, {333, 211}, {5120, 2880}, {6000, 4000}, {1, 5000}};
    for (size_t d = 0; d < ARRAYSIZE(dims); ++d) {
        Picture p = {0};
        p.w = dims[d][0];
        p.h = dims[d][1];
        size_t n = (size_t)p.w * p.h;
        p.pixels = malloc(n * 4);
        if (!p.pixels) return false;
        for (size_t i = 0; i < n; ++i) {
            p.pixels[4 * i + 0] = (BYTE)((i * 37) & 255);
            p.pixels[4 * i + 1] = (BYTE)((i * 73 + 11) & 255);
            p.pixels[4 * i + 2] = (BYTE)((i * 19 + 5) & 255);
            // Exercise opaque blocks, solid alpha blocks, sparse alpha blocks, and dense alpha blocks.
            size_t blk = i / PIXEL_BLOCK;
            BYTE a = 255;
            if ((blk & 7) == 1) a = 128;
            else if ((blk & 7) == 2 && (i % PIXEL_BLOCK) == 5) a = 64;
            else if ((blk & 7) == 3) a = (BYTE)((i * 13) & 255);
            p.pixels[4 * i + 3] = a;
        }
        prepare_pixels(&p, false);
        for (int white = 0; white <= 1; ++white) {
            g1 = viewer_gray(&p, &w1, &h1, white != 0);
            g2 = ref_viewer_gray(&p, &w2, &h2, white != 0);
            ok = g1 && g2 && w1 == w2 && h1 == h2 && memcmp(g1, g2, (size_t)w1 * h1) == 0;
            free(g1);
            free(g2);
            if (!ok) {
                printf("FAIL: gray mismatch at %ux%u white=%d\n", p.w, p.h, white);
                free(p.source);
                free(p.pixels);
                return false;
            }
        }
        free(p.source);
        free(p.pixels);
    }
    return true;
}

static bool test_layout_equivalence(void) {
    const UINT W = 3840, H = 2160;
    const wchar_t *samples[] = {
        L"Picarina", L"Привет", L"iIl1|0O", L"A",
        L"e\x0301xample", L"SuperLongWordWidthTestBeyond512PixelsCheck0123456789"
    };
    OcrJob *opt = calloc(1, sizeof(*opt));
    OcrJob *ref = calloc(1, sizeof(*ref));
    opt->w = ref->w = W;
    opt->h = ref->h = H;
    opt->gray = malloc((size_t)W * H);
    ref->gray = malloc((size_t)W * H);
    memset(opt->gray, 245, (size_t)W * H);
    for (int i = 0; i < 120; ++i) {
        const wchar_t *s = samples[i % ARRAYSIZE(samples)];
        size_t slen = wcslen(s);
        int bw = (i % ARRAYSIZE(samples) == 5) ? 720 : 220;
        int bh = 40;
        int x0 = 20 + (i % 4) * 800;
        int y0 = 20 + (i / 4) * 52;
        if (x0 + bw >= (int)W || y0 + bh >= (int)H) break;
        float box[4] = {(float)x0, (float)y0, (float)(x0 + bw), (float)(y0 + bh)};
        add_word(opt, (uint32_t)(i / 4), box, (const uint16_t *)s, slen);
        add_word(ref, (uint32_t)(i / 4), box, (const uint16_t *)s, slen);
        for (int y = y0 + 3; y < y0 + bh - 3; ++y) {
            for (int x = x0 + 2; x < x0 + bw - 2; ++x) {
                if (((x - x0) % 14) < 9) opt->gray[(size_t)y * W + x] = 25;
            }
        }
    }
    memcpy(ref->gray, opt->gray, (size_t)W * H);
    if (!layout_ocr(opt)) { printf("FAIL: layout_ocr returned false\n"); return false; }

    // Run reference layout (initial GDI fractions + ref_refine_cuts) on ref.
    HDC dc = CreateCompatibleDC(NULL);
    HFONT font = CreateFontW(-96, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                              DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ old = dc && font ? SelectObject(dc, font) : NULL;
    bool ok = (opt->count == ref->count);
    for (int i = 0; ok && i < ref->count; ++i) {
        OcrWord *rw = &ref->words[i];
        const OcrWord *ow = &opt->words[i];
        int n = (int)wcslen(rw->text);
        rw->cuts = calloc((size_t)n + 1, sizeof(OcrCut));
        for (int k = 0; k < n; ++k) {
            WORD type = 0;
            if (k && rw->text[k] >= 0x300 && !IS_SURROGATE_PAIR(rw->text[k - 1], rw->text[k]))
                GetStringTypeW(CT_CTYPE3, rw->text + k, 1, &type);
            if (k && (IS_LOW_SURROGATE(rw->text[k]) || (type & (C3_NONSPACING | C3_VOWELMARK)) ||
                      rw->text[k] == 0x200d || rw->text[k - 1] == 0x200d ||
                      (rw->text[k] >= 0xfe00 && rw->text[k] <= 0xfe0f))) continue;
            rw->cuts[rw->letters++].offset = k;
        }
        rw->cuts[rw->letters] = (OcrCut){n, 1};
        if (rw->letters > 1) {
            SIZE extent;
            int *adv = malloc((size_t)n * sizeof(int));
            bool measured = dc && adv && GetTextExtentExPointW(dc, rw->text, n, INT_MAX, NULL, adv, &extent)
                            && extent.cx > 0;
            for (int k = 1; k < rw->letters; ++k)
                rw->cuts[k].fraction = measured ? (double)adv[rw->cuts[k].offset - 1] / extent.cx
                                                : (double)k / rw->letters;
            free(adv);
            ref_refine_cuts(ref, rw);
        }
        if (rw->letters != ow->letters) ok = false;
        for (int k = 0; ok && k <= rw->letters; ++k) {
            if (rw->cuts[k].offset != ow->cuts[k].offset ||
                fabs(rw->cuts[k].fraction - ow->cuts[k].fraction) > 1e-12) {
                printf("FAIL: cut mismatch word=%d cut=%d\n", i, k);
                ok = false;
            }
        }
        free(rw->cuts);
        rw->cuts = NULL;
    }
    if (!ok || opt->count == 0) { printf("FAIL: layout equivalence count=%d\n", opt->count); return false; }
    if (old) SelectObject(dc, old);
    if (font) DeleteObject(font);
    if (dc) DeleteDC(dc);
    free_ocr(opt);
    free_ocr(ref);
    return ok;
}

static bool test_cancellation(void) {
    // Test cooperative cancellation on current viewer_ocr.h (no-op check if baseline).
    Picture pic = {.w = 1024, .h = 512};
    pic.pixels = calloc((size_t)pic.w * pic.h, 4);
    if (!pic.pixels) return false;
    g_fake_hwnd = NULL;
    g_fake_pic = &pic;
    g_fake_ocr_calls = 0;
    g_fake_ocr_emitted = 0;
    g_fake_ocr_cancel_midway = true;

    OcrJob *job = tracked_calloc(1, sizeof(*job));
    job->hwnd = NULL;
    job->gray = viewer_gray(&pic, &job->w, &job->h, false);
    ocr.busy = true;
#ifdef TEST_EXPECT_CANCEL
    job->generation = InterlockedCompareExchange(&ocr.generation, 0, 0);
#endif
    run_ocr(job);
    ocr.busy = false;
    OcrJob *delivered = InterlockedExchangePointer(&ocr.delivery, NULL);
#ifdef TEST_EXPECT_CANCEL
    bool was_superseded = delivered && !delivered->success && ocr_cancelled(delivered);
    OcrJob *stale = calloc(1, sizeof(*stale));
    if (!stale) return false;
    stale->generation = job->generation;
    run_ocr(stale);
    free_ocr(InterlockedExchangePointer(&ocr.delivery, NULL));
#endif
    free_ocr(delivered);
    free(pic.pixels);
    g_fake_pic = NULL;
    g_fake_ocr_cancel_midway = false;
#ifdef TEST_EXPECT_CANCEL
    InterlockedExchange(&ocr.generation, 0);
    if (!was_superseded || g_fake_ocr_calls != 1 || g_fake_ocr_emitted != 5) {
        printf("FAIL: expected cooperative cancel at 5 words, got superseded=%d emitted=%d\n",
               was_superseded, g_fake_ocr_emitted);
        return false;
    }
#endif
    return true;
}

static void bench_gray(const char *label, UINT w, UINT h, bool white_bg, int iters) {
    Picture pic = {0};
    pic.w = w;
    pic.h = h;
    pic.pixels = malloc((size_t)w * h * 4);
    for (size_t i = 0; i < (size_t)w * h; ++i) {
        pic.pixels[4 * i + 0] = (BYTE)(i & 255);
        pic.pixels[4 * i + 1] = (BYTE)((i >> 3) & 255);
        pic.pixels[4 * i + 2] = (BYTE)((i >> 6) & 255);
        pic.pixels[4 * i + 3] = 255;
    }
    UINT gw = 0, gh = 0;
    BYTE *g = viewer_gray(&pic, &gw, &gh, white_bg);
    uint64_t chk = g ? g[0] + g[(size_t)gw * gh - 1] : 0;
    tracked_free(g);

    double best = 1e9, total = 0;
    for (int it = 0; it < iters; ++it) {
        double t0 = now_ms();
        g = viewer_gray(&pic, &gw, &gh, white_bg);
        double dt = now_ms() - t0;
        if (dt < best) best = dt;
        total += dt;
        chk += g[it % ((size_t)gw * gh)];
        tracked_free(g);
    }
    printf("gray %-20s %ux%u->%ux%u white=%d: best=%.2fms avg=%.2fms (chk=%llu)\n",
           label, w, h, gw, gh, white_bg, best, total / iters, (unsigned long long)chk);
    free(pic.pixels);
}

static void bench_layout(UINT w, UINT h, int nwords, int iters) {
    BYTE *gray = malloc((size_t)w * h);
    memset(gray, 250, (size_t)w * h);
    const wchar_t *sample = L"PicarinaBenchmark";
    size_t slen = wcslen(sample);
    int cols = 12, bw = 280, bh = 38;
    int actual = 0;
    for (int i = 0; i < nwords; ++i) {
        int x0 = 20 + (i % cols) * 310;
        int y0 = 20 + (i / cols) * 48;
        if (x0 + bw >= (int)w || y0 + bh >= (int)h) break;
        ++actual;
        for (int y = y0 + 4; y < y0 + bh - 4; ++y)
            for (int x = x0 + 2; x < x0 + bw - 2; ++x)
                if (((x - x0) % 16) < 11) gray[(size_t)y * w + x] = 20;
    }

    double best = 1e9, total = 0;
    size_t allocs = 0, peak = 0;
    for (int it = 0; it < iters; ++it) {
        reset_alloc_stats();
        g_track_allocs = true;
        OcrJob *job = tracked_calloc(1, sizeof(*job));
        job->w = w;
        job->h = h;
        job->gray = gray;
        for (int i = 0; i < actual; ++i) {
            int x0 = 20 + (i % cols) * 310;
            int y0 = 20 + (i / cols) * 48;
            float box[4] = {(float)x0, (float)y0, (float)(x0 + bw), (float)(y0 + bh)};
            if (!add_word(job, (uint32_t)(i / cols), box, (const uint16_t *)sample, slen)) {
                printf("FAIL: add_word returned 0 at %d\n", i);
                exit(1);
            }
        }
        if (job->count != actual) {
            printf("FAIL: expected %d words, got %d\n", actual, job->count);
            exit(1);
        }
        double t0 = now_ms();
        bool ok = layout_ocr(job);
        double dt = now_ms() - t0;
        allocs = g_alloc_count;
        peak = g_peak_bytes;
        job->gray = NULL;
        free_ocr(job);
        g_track_allocs = false;
        if (!ok || g_live_bytes != 0) {
            printf("FAIL: layout bench ok=%d live_bytes=%zu\n", ok, g_live_bytes);
            exit(1);
        }
        if (dt < best) best = dt;
        total += dt;
    }
    printf("layout %ux%u (%d words): best=%.2fms avg=%.2fms allocs=%zu peak_heap=%.1fKiB\n",
           w, h, actual, best, total / iters, allocs, (double)peak / 1024.0);
    free(gray);
}

int main(void) {
    if (!test_gray_equivalence()) return 1;
    if (!test_layout_equivalence()) return 1;
    if (!test_cancellation()) return 1;
    printf("Correctness checks passed.\n");
    bench_gray("4K_16x9_OCR", 3840, 2160, false, 12);
    bench_gray("4K_DCI_OCR", 4096, 2160, false, 12);
    bench_gray("4K_MAX_OCR", 4096, 4096, false, 10);
    bench_gray("24MP_DOWNSCALE_OCR", 6000, 4000, false, 10);
    bench_gray("4K_16x9_QR_white", 3840, 2160, true, 12);
    bench_gray("24MP_DOWNSCALE_QR", 6000, 4000, true, 10);
    bench_layout(3840, 2160, 500, 10);
    return 0;
}
