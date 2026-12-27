#pragma once

// Downsampling a 4K source via StretchDIBits(HALFTONE) can block the UI for
// several display intervals. For 32-bit layered surfaces, use the same area
// weights, intermediate rounding and edge sharpening. Keep source BGRA intact:
// only the final opaque preview goes into the existing overlay DIB.
#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>

typedef struct { int first, offset; } ScaleTap;
typedef struct { ScaleTap *tap; uint16_t *weights; } ScaleAxis;
typedef struct {
    const BYTE *src;
    DWORD *dst;
    int src_stride, dst_stride, width, height;
    RECT clip; // relative to the scaled image
    ScaleAxis x, y;
    int jobs;
    volatile LONG next;
    BYTE *scratch;
} ScaleJob;

// Each input pixel contributes to at most two neighbours. Quantize the
// cumulative coverage before differencing so every box sums to exactly 8192.
static void scale_axis(ScaleAxis axis, int src, int dst, int origin, int count) {
    int offset = 0;
    for (int i = 0; i < count; ++i) {
        int64_t begin = (int64_t)(origin + i) * src;
        int first = (int)(begin / dst);
        axis.tap[i] = (ScaleTap){first, offset};
        int prev = 0;
        for (int k = first; prev < 8192; ++k) {
            int64_t end = (int64_t)(k + 1) * dst - begin;
            int next = end >= src ? 8192 : (int)(end * 8192 / src);
            axis.weights[offset++] = (uint16_t)(next - prev);
            prev = next;
        }
    }
    axis.tap[count] = (ScaleTap){src, offset};
}

static inline __m128i scale_pair(const BYTE *p, const uint16_t *weights) {
    int pair;
    memcpy(&pair, weights, 4);
    __m128i pixels = _mm_loadl_epi64((const __m128i *)p);
    __m128i channels = _mm_unpacklo_epi8(pixels, _mm_srli_si128(pixels, 4));
    return _mm_madd_epi16(_mm_unpacklo_epi8(channels, _mm_setzero_si128()), _mm_set1_epi32(pair));
}

static inline __m128i scale_single(const BYTE *p, int weight) {
    int pixel;
    memcpy(&pixel, p, 4);
    __m128i bytes = _mm_unpacklo_epi8(_mm_cvtsi32_si128(pixel), _mm_setzero_si128());
    return _mm_madd_epi16(_mm_unpacklo_epi16(bytes, _mm_setzero_si128()), _mm_set1_epi32(weight));
}

static void scale_horizontal(const ScaleJob *job, int y, BYTE *dst) {
    const BYTE *row = job->src + (size_t)y * job->src_stride * 4;
    const ScaleTap *tap = job->x.tap;
    for (int x = 0; x < job->width; ++x) {
        const BYTE *p = row + tap[x].first * 4;
        const uint16_t *weights = job->x.weights + tap[x].offset;
        // Strict reduction guarantees at least two contributing pixels.
        int count = tap[x+1].offset - tap[x].offset;
        __m128i v = scale_pair(p, weights);
        for (int t = 2; t + 1 < count; t += 2)
            v = _mm_add_epi32(v, scale_pair(p + 4 * t, weights + t));
        if (count & 1)
            v = _mm_add_epi32(v, scale_single(p + 4 * (count - 1), weights[count - 1]));
        v = _mm_srli_epi32(_mm_add_epi32(v, _mm_set1_epi32(4096)), 13);
        v = _mm_packs_epi32(v, v);
        int pixel = _mm_cvtsi128_si32(_mm_packus_epi16(v, v));
        memcpy(dst + 4 * x, &pixel, sizeof(pixel));
    }
}

// The vertical accumulator is still in units of 1/8192. Fold the final
// division by eight into the shift, then saturate all three color channels.
static inline __m128i scale_sharpen(int w, int x, const __m128i *up, const __m128i *mid, const __m128i *down) {
    __m128i a = _mm_add_epi32(up[x], down[x]);
    __m128i b = _mm_add_epi32(mid[x ? x-1 : x], mid[x+1 < w ? x+1 : x]);
    __m128i center = _mm_add_epi32(_mm_slli_epi32(mid[x], 3), _mm_slli_epi32(mid[x], 2));
    return _mm_srai_epi32(_mm_sub_epi32(center, _mm_add_epi32(a, b)), 16);
}

static void scale_finish(const ScaleJob *job, int y, const __m128i *up, const __m128i *mid, const __m128i *down) {
    DWORD *dst = job->dst + (size_t)(y - job->clip.top) * job->dst_stride;
    int x = job->clip.left, end = job->clip.right, w = job->width;
    for (; x + 4 <= end; x += 4, dst += 4) {
        __m128i a = scale_sharpen(w, x, up, mid, down);
        __m128i b = scale_sharpen(w, x + 1, up, mid, down);
        __m128i c = scale_sharpen(w, x + 2, up, mid, down);
        __m128i d = scale_sharpen(w, x + 3, up, mid, down);
        __m128i rgba = _mm_packus_epi16(_mm_packs_epi32(a, b), _mm_packs_epi32(c, d));
        _mm_storeu_si128((__m128i *)dst, _mm_or_si128(rgba, _mm_set1_epi32((int)0xff000000u)));
    }
    for (; x < end; ++x) {
        __m128i v = scale_sharpen(w, x, up, mid, down);
        v = _mm_packs_epi32(v, v);
        *dst++ = 0xff000000u | (DWORD)_mm_cvtsi128_si32(_mm_packus_epi16(v, v));
    }
}

static size_t scale_scratch_size(int width) {
    // One horizontally reduced BGRA row and three rows of four 32-bit sums.
    return (size_t)((width + 3) & ~3) * (4 + 3 * sizeof(__m128i));
}

static void scale_band(const ScaleJob *job, int index) {
    int w = job->width, h = job->height, rows = job->clip.bottom - job->clip.top;
    int first = job->clip.top + rows * index / job->jobs;
    int end = job->clip.top + rows * (index + 1) / job->jobs;
    BYTE *line = job->scratch + scale_scratch_size(w) * index;
    __m128i *base = (__m128i *)(line + 4 * ((w + 3) & ~3));
    __m128i *ring[] = {base, base + w, base + 2 * w};
    int last = -1;
    // Neighbouring bands read one overlapping row for the filter, but
    // write disjoint rows. Clamp the halo at the actual image boundaries.
    for (int y = first ? first - 1 : 0; y <= end; ++y) {
        if (y < h) {
            __m128i *cur = ring[y % 3];
            const ScaleTap *tap = &job->y.tap[y];
            int sy = tap->first;
            for (int i = tap->offset; i < tap[1].offset; ++i, ++sy) {
                if (last != sy) {
                    scale_horizontal(job, sy, line);
                    last = sy;
                }
                int weight = job->y.weights[i];
                if (i == tap->offset) {
                    for (int x = 0; x < w; ++x) cur[x] = scale_single(line + 4*x, weight);
                } else {
                    for (int x = 0; x < w; ++x)
                        cur[x] = _mm_add_epi32(cur[x], scale_single(line + 4*x, weight));
                }
            }
        }
        if (y > first) {
            scale_finish(job, y - 1, ring[y == 1 ? 0 : (y-2) % 3],
                         ring[(y-1) % 3], ring[(y == h ? y-1 : y) % 3]);
        }
    }
}

static VOID CALLBACK scale_worker(PTP_CALLBACK_INSTANCE instance, void *context, PTP_WORK work) {
    (void)instance;
    (void)work;
    ScaleJob *job = context;
    for (;;) {
        int i = InterlockedIncrement(&job->next) - 1;
        if (i >= job->jobs) return;
        scale_band(job, i);
    }
}

// COLORONCOLOR samples at destination pixel centres, including ties.
// Use image-relative coordinates to preserve the sampling phase under clipping.
static int scale_nearest_index(int i, int src, int dst) {
    return (int)(((2LL * i + 1) * src) / (2LL * dst));
}

static bool scale_nearest(const BYTE *src, int stride, int iw, int ih, DWORD *dst, int dst_stride,
                          int w, int h, RECT clip) {
    int width = clip.right - clip.left;
    int *indices = malloc(sizeof(int) * width);
    if (!indices) return false;
    for (int x = 0; x < width; ++x)
        indices[x] = scale_nearest_index(clip.left + x, iw, w);
    int previous = -1;
    for (int y = clip.top; y < clip.bottom; ++y) {
        int sy = scale_nearest_index(y, ih, h);
        DWORD *out = dst + (size_t)(y - clip.top) * dst_stride;
        if (sy == previous) {
            memcpy(out, out - dst_stride, sizeof(DWORD) * width);
        } else {
            const DWORD *row = (const DWORD *)src + (size_t)sy * stride;
            for (int x = 0; x < width; ++x)
                out[x] = row[indices[x]] | 0xff000000u;
            previous = sy;
        }
    }
    free(indices);
    return true;
}

static bool scale_preview(const BYTE *src, int stride, int iw, int ih, DWORD *dst, int dst_stride,
                          int w, int h, RECT clip) {
    if (w < 2 || h < 2 || iw <= w || ih <= h || iw > 65535 || ih > 65535 ||
        w > 8192 || h > 8192 || clip.left < 0 || clip.top < 0 || clip.right > w || clip.bottom > h ||
        IsRectEmpty(&clip)) return false;
    // Keep the original sampling phase, but store only the clip and its
    // immediate neighbours. Sharpening clamps at the true image edges.
    int origin = clip.left > 0 ? clip.left - 1 : 0;
    int width = clip.right + (clip.right < w) - origin;
    OffsetRect(&clip, -origin, 0);
    int jobs = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (jobs > 8) jobs = 8;
    uint64_t source_columns = ((uint64_t)iw * width + w - 1) / w;
    while (jobs > 1 && ((clip.bottom - clip.top) < 64 * jobs || source_columns * ih < 600000u * jobs)) --jobs;
    if (jobs < 1) jobs = 1;
    ScaleJob job = {.src = src, .src_stride = stride, .dst = dst, .dst_stride = dst_stride,
                    .width = width, .height = h, .clip = clip, .jobs = jobs};
    size_t scratch = scale_scratch_size(width) * jobs;
    // There are at most src + dst distinct boundaries along each axis.
    size_t bytes = scratch + (width + h + 2) * sizeof(ScaleTap) +
                   (iw + ih + width + h) * sizeof(uint16_t);
    job.scratch = malloc(bytes);
    if (!job.scratch) return false;
    job.x.tap = (ScaleTap *)(job.scratch + scratch);
    job.y.tap = job.x.tap + width + 1;
    job.x.weights = (uint16_t *)(job.y.tap + h + 1);
    job.y.weights = job.x.weights + width + iw;
    scale_axis(job.x, iw, w, origin, width);
    scale_axis(job.y, ih, h, 0, h);
    PTP_WORK work = jobs > 1 ? CreateThreadpoolWork(scale_worker, &job, NULL) : NULL;
    if (work) {
        for (int i = 1; i < jobs; ++i) SubmitThreadpoolWork(work);
        // The caller participates and can finish every band if the pool is busy.
        scale_worker(NULL, &job, work);
        WaitForThreadpoolWorkCallbacks(work, TRUE);
        CloseThreadpoolWork(work);
    } else {
        job.jobs = 1;
        scale_band(&job, 0);
    }
    free(job.scratch);
    return true;
}
#endif
