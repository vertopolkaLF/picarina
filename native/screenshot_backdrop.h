#pragma once
#ifdef __SSE2__
#include <emmintrin.h>
#endif

static inline void shot_shade(uint32_t *dst, const uint32_t *src, int n, bool stream) {
#ifdef __SSE2__
    const __m128i mask = _mm_set1_epi32(0x007f7f7f), tint = _mm_set1_epi32(0x00050912);
    if (stream && n >= 2048 && !((uintptr_t)dst & 15)) {
        for (; n >= 4; n -= 4, dst += 4, src += 4) {
            __m128i p = _mm_loadu_si128((const __m128i *)src);
            p = _mm_and_si128(_mm_srli_epi32(p, 1), mask);
            _mm_stream_si128((__m128i *)dst, _mm_add_epi32(p, tint));
        }
    }
    for (; n >= 4; n -= 4, dst += 4, src += 4) {
        __m128i p = _mm_loadu_si128((const __m128i *)src);
        p = _mm_and_si128(_mm_srli_epi32(p, 1), mask);
        _mm_storeu_si128((__m128i *)dst, _mm_add_epi32(p, tint));
    }
#else
    (void)stream;
#endif
    for (; n > 0; --n, ++dst, ++src)
        *dst = ((*src >> 1) & 0x007f7f7fu) + 0x00050912u;
}

static void shot_backdrop_rect(Screenshot *s, RECT area, RECT selection) {
    RECT bounds = {0, 0, s->w, s->h}, clear;
    if (!IntersectRect(&area, &area, &bounds)) return;
    IntersectRect(&clear, &area, &selection);
    int width = area.right - area.left;
    // Keep small updates in cache for the immediate presentation blit.
    bool stream = width >= 2048 && area.bottom - area.top >= 128;
    for (int y = area.top; y < area.bottom; ++y) {
        size_t offset = (size_t)y * s->w + area.left;
        uint32_t *dst = s->frame.pixels + offset;
        const uint32_t *src = s->original.pixels + offset;
        if (y < clear.top || y >= clear.bottom) {
            shot_shade(dst, src, width, stream);
            continue;
        }
        int left = clear.left - area.left, right = clear.right - area.left;
        shot_shade(dst, src, left, stream);
        memcpy(dst + left, src + left, (right - left) * sizeof(*dst));
        shot_shade(dst + right, src + right, width - right, stream);
    }
#ifdef __SSE2__
    if (stream) _mm_sfence();
#endif
}

// Client coordinates already index the top-down DIB, including on left monitors.
// Return the matching GDI clip so a fallback also repaints all decorations.
static HRGN shot_backdrop(Screenshot *s, HRGN dirty, RECT selection) {
    GdiFlush(); // Finish queued reads and writes before touching the DIB directly.
    RECT area = {0, 0, s->w, s->h};
    if (dirty) {
        int kind = GetRgnBox(dirty, &area);
        if (kind == NULLREGION) return dirty;
        if (kind == COMPLEXREGION) {
            struct { RGNDATAHEADER header; RECT rects[64]; } local;
            RGNDATA *data = (RGNDATA *)&local;
            DWORD bytes = GetRegionData(dirty, sizeof(local), data);
            if (!bytes) {
                DWORD size = GetRegionData(dirty, 0, NULL);
                data = size ? malloc(size) : NULL;
                if (data) bytes = GetRegionData(dirty, size, data);
            }
            if (bytes) {
                RECT *rects = (RECT *)data->Buffer;
                for (DWORD i = 0; i < data->rdh.nCount; ++i)
                    shot_backdrop_rect(s, rects[i], selection);
            }
            if (data != (RGNDATA *)&local) free(data);
            if (bytes) return dirty;
        }
        if (kind != SIMPLEREGION) {
            area = (RECT){0, 0, s->w, s->h};
            dirty = NULL;
        }
    }
    shot_backdrop_rect(s, area, selection);
    return dirty;
}
