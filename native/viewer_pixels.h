#include <stdint.h>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

// Compositing changes RGB but preserves alpha. Index groups of 64 pixels so
// the picker and QR reader can retrieve a single original color in O(1).
// Each entry is zero (opaque), a common RGB, or a byte offset into source.
// Offsets fit in 30 bits because even a full BGRA image is at most 256 MiB.
enum { PIXEL_BLOCK = 64, ORIGINAL_SOLID = 0x80000000u, ORIGINAL_SPARSE = 0x40000000u };

static inline DWORD read_bgra(const BYTE *p) {
    DWORD value;
    memcpy(&value, p, 4);
    return value;
}

static DWORD original_bgra(const Picture *pic, UINT i) {
    DWORD shown = read_bgra(pic->pixels + 4 * i);
    if (!pic->source || (shown >> 24) == 255) return shown;
    if (!pic->blocks) return read_bgra(pic->source + 4 * i);
    DWORD tag = pic->blocks[i / PIXEL_BLOCK];
    if (!tag) return shown;
    DWORD alpha = shown & 0xff000000u;
    if (tag & ORIGINAL_SOLID) return alpha | (tag & 0xffffffu);

    const BYTE *rgb = pic->source + (tag & ~ORIGINAL_SPARSE);
    UINT j = i % PIXEL_BLOCK;
    if (tag & ORIGINAL_SPARSE) {
        uint64_t mask;
        memcpy(&mask, rgb, sizeof(mask));
        rgb += sizeof(mask);
        j = (UINT)__builtin_popcountll(mask & ((1ull << j) - 1));
    }
    rgb += 3 * j;
    return alpha | rgb[0] | (rgb[1] << 8) | (rgb[2] << 16);
}

static void restore_colors(const Picture *pic, UINT tag, BYTE *p, UINT n) {
    if (tag & ORIGINAL_SOLID) {
        for (UINT j = 0; j < n; ++j, p += 4)
            if (p[3] != 255) memcpy(p, &tag, 3);
    } else {
        bool sparse = (tag & ORIGINAL_SPARSE) != 0;
        const BYTE *rgb = pic->source + (tag & ~ORIGINAL_SPARSE);
        if (sparse) rgb += sizeof(uint64_t);
        for (UINT j = 0; j < n; ++j, p += 4) {
            if (sparse && p[3] == 255) continue;
            memcpy(p, rgb, 3);
            rgb += 3;
        }
    }
}

// Restore in place for rotation, or directly into the editor's shared section.
static void expand_source(const void *context, BYTE *out) {
    const Picture *pic = context;
    UINT count = pic->w * pic->h;
    if (!pic->blocks) {
        memcpy(out, pic->source ? pic->source : pic->pixels, 4 * count);
        return;
    }
    if (out != pic->pixels) memcpy(out, pic->pixels, 4 * count);
    for (UINT i = 0; i < count; i += PIXEL_BLOCK) {
        DWORD tag = pic->blocks[i / PIXEL_BLOCK];
        if (!tag) continue;
        UINT n = count - i < PIXEL_BLOCK ? count - i : PIXEL_BLOCK;
        restore_colors(pic, tag, out + 4 * i, n);
    }
}

#if defined(__SSE2__) || defined(_M_X64)
// Two BGRA pixels widened to 16-bit lanes. For 0 <= v <= 65025,
// (v + 128 + ((v + 128) >> 8)) >> 8 equals (v + 127) / 255 exactly.
static inline __m128i composite_pair(__m128i v) {
    const __m128i bg = _mm_set_epi16(0, GetRValue(CANVAS), GetGValue(CANVAS), GetBValue(CANVAS),
                                      0, GetRValue(CANVAS), GetGValue(CANVAS), GetBValue(CANVAS));
    const __m128i bias = _mm_add_epi16(_mm_mullo_epi16(bg, _mm_set1_epi16(255)), _mm_set1_epi16(128));
    __m128i a = _mm_shufflehi_epi16(_mm_shufflelo_epi16(v, 255), 255);
    __m128i sum = _mm_add_epi16(_mm_mullo_epi16(_mm_sub_epi16(v, bg), a), bias);
    return _mm_srli_epi16(_mm_add_epi16(sum, _mm_srli_epi16(sum, 8)), 8);
}
#endif

static void composite_block(BYTE *p, UINT count) {
#if defined(__SSE2__) || defined(_M_X64)
    const __m128i zero = _mm_setzero_si128(), alpha = _mm_set1_epi32((int)0xff000000u);
    for (; count >= 4; count -= 4, p += 16) {
        __m128i src = _mm_loadu_si128((const __m128i *)p);
        __m128i lo = composite_pair(_mm_unpacklo_epi8(src, zero));
        __m128i hi = composite_pair(_mm_unpackhi_epi8(src, zero));
        __m128i rgb = _mm_andnot_si128(alpha, _mm_packus_epi16(lo, hi));
        _mm_storeu_si128((__m128i *)p, _mm_or_si128(rgb, _mm_and_si128(src, alpha)));
    }
#endif
    for (; count; --count, p += 4) {
        UINT a = p[3];
        if (a == 255) continue;
        p[0] = (p[0] * a + GetBValue(CANVAS) * (255 - a) + 127) / 255;
        p[1] = (p[1] * a + GetGValue(CANVAS) * (255 - a) + 127) / 255;
        p[2] = (p[2] * a + GetRValue(CANVAS) * (255 - a) + 127) / 255;
    }
}

static inline uint64_t translucent_mask(const BYTE *p, UINT n) {
    uint64_t mask = 0;
    UINT j = 0;
#if defined(__SSE2__) || defined(_M_X64)
    const __m128i opaque = _mm_set1_epi32(255);
    for (; j + 4 <= n; j += 4) {
        __m128i v = _mm_loadu_si128((const __m128i *)(p + 4 * j));
        __m128i eq = _mm_cmpeq_epi32(_mm_srli_epi32(v, 24), opaque);
        mask |= (uint64_t)(_mm_movemask_ps(_mm_castsi128_ps(eq)) ^ 15) << j;
    }
#endif
    for (; j < n; ++j) if (p[4 * j + 3] != 255) mask |= 1ull << j;
    return mask;
}

static UINT original_layout(const BYTE *p, UINT n, UINT *bytes) {
    DWORD all = 0xffffffffu, any = 0;
    for (UINT j = 0; j < n; ++j) {
        DWORD v = read_bgra(p + 4 * j);
        all &= v;
        any |= v;
    }
    if ((all >> 24) == 255) return 0;
    if (((any ^ all) & 0xffffffu) == 0) return ORIGINAL_SOLID | (all & 0xffffffu);

    UINT offset = *bytes;
    if ((any >> 24) != 255) {
        *bytes += 3 * n;
        return offset;
    }
    uint64_t mask = translucent_mask(p, n);
    if (!mask) return 0;
    DWORD color = read_bgra(p + 4 * __builtin_ctzll(mask)) & 0xffffffu;
    uint64_t rest = mask & (mask - 1);
    while (rest && (read_bgra(p + 4 * __builtin_ctzll(rest)) & 0xffffffu) == color)
        rest &= rest - 1;
    if (!rest) return ORIGINAL_SOLID | color;
    UINT packed = sizeof(uint64_t) + 3 * (UINT)__builtin_popcountll(mask);
    if (packed < 3 * n) {
        *bytes += packed;
        return ORIGINAL_SPARSE | offset;
    }
    *bytes += 3 * n;
    return offset;
}

static bool prepare_image(Picture *pic, const BYTE *rgba, bool keep_source, BYTE *spare) {
    UINT count = pic->w * pic->h;
    if (rgba) {
        for (UINT i = 0; i < count; ++i) {
            BYTE *p = pic->pixels + 4 * i;
            const BYTE *s = rgba + 4 * i;
            BYTE r = s[0];
            p[0] = s[2]; p[1] = s[1]; p[2] = r; p[3] = s[3];
        }
    }
    if (!keep_source) {
        composite_block(pic->pixels, count);
        return true;
    }

    UINT slots = (count + PIXEL_BLOCK - 1) / PIXEL_BLOCK;
    UINT *map = NULL;
    UINT bytes = slots * sizeof(UINT);
    for (UINT i = 0; i < count; i += PIXEL_BLOCK) {
        UINT n = count - i < PIXEL_BLOCK ? count - i : PIXEL_BLOCK;
        UINT tag = original_layout(pic->pixels + 4 * i, n, &bytes);
        if (!tag) continue;
        if (!map) {
            pic->bar.transparent = true;
            map = calloc(slots, sizeof(UINT));
            if (!map) break;
        }
        map[i / PIXEL_BLOCK] = tag;
    }
    if (!pic->bar.transparent) return true;
    // Retain a simple contiguous copy for tiny pictures or allocation failure.
    if (map && bytes < 4 * count) pic->source = realloc(map, bytes);
    if (!pic->source) {
        free(map);
        // Rotation already has a complete copy in its temporary buffer.
        pic->source = spare ? spare : malloc(4 * count);
        if (!pic->source) return false;
        if (!spare) memcpy(pic->source, pic->pixels, 4 * count);
        composite_block(pic->pixels, count);
        return true;
    }
    pic->blocks = (UINT *)pic->source;
    for (UINT i = 0; i < count; i += PIXEL_BLOCK) {
        UINT tag = pic->blocks[i / PIXEL_BLOCK];
        if (!tag) continue;
        BYTE *p = pic->pixels + 4 * i;
        UINT n = count - i < PIXEL_BLOCK ? count - i : PIXEL_BLOCK;
        if (!(tag & ORIGINAL_SOLID)) {
            bool sparse = (tag & ORIGINAL_SPARSE) != 0;
            BYTE *start = pic->source + (tag & ~ORIGINAL_SPARSE);
            if (sparse) {
                uint64_t mask = translucent_mask(p, n);
                memcpy(start, &mask, sizeof(mask));
                BYTE *rgb = start + sizeof(mask);
                for (; mask; mask &= mask - 1, rgb += 3)
                    memcpy(rgb, p + 4 * __builtin_ctzll(mask), 3);
            } else {
                for (UINT j = 0; j < n; ++j) memcpy(start + 3 * j, p + 4 * j, 3);
            }
        }
        composite_block(p, n);
    }
    return true;
}

static bool prepare_pixels(Picture *pic, bool rgba) {
    return prepare_image(pic, rgba ? pic->pixels : NULL, true, NULL);
}

static void rotate_pixels(const BYTE *pixels, BYTE *buffer, UINT w, UINT h) {
    // Rotate a small tile at a time. Four reversed input rows transpose
    // into four contiguous output rows without scalar, page-strided writes.
    enum { tile = 32 };
    for (UINT by = 0; by < h; by += tile) {
        UINT end_y = h - by < tile ? h : by + tile;
        for (UINT bx = 0; bx < w; bx += tile) {
            UINT end_x = w - bx < tile ? w : bx + tile;
            for (UINT y = by; y < end_y;) {
                UINT rows = end_y - y < 4 ? end_y - y : 4;
                UINT x = bx;
#if defined(__SSE2__) || defined(_M_X64)
                if (rows == 4) {
                    for (; x + 4 <= end_x; x += 4) {
                        const BYTE *src = pixels + 4 * (y * w + x);
                        __m128 a = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)(src + 12 * w)));
                        __m128 b = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)(src + 8 * w)));
                        __m128 c = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)(src + 4 * w)));
                        __m128 d = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)src));
                        _MM_TRANSPOSE4_PS(a, b, c, d);
                        BYTE *dst = buffer + 4 * (x * h + h - y - 4);
                        _mm_storeu_si128((__m128i *)dst, _mm_castps_si128(a));
                        _mm_storeu_si128((__m128i *)(dst + 4 * h), _mm_castps_si128(b));
                        _mm_storeu_si128((__m128i *)(dst + 8 * h), _mm_castps_si128(c));
                        _mm_storeu_si128((__m128i *)(dst + 12 * h), _mm_castps_si128(d));
                    }
                }
#endif
                for (; x < end_x; ++x) for (UINT k = y; k < y + rows; ++k)
                    memcpy(buffer + 4 * (x * h + h - 1 - k), pixels + 4 * (k * w + x), 4);
                y += rows;
            }
        }
    }
}
static void rotate_view_pixels(Picture *pic, BYTE *temp) {
    size_t bytes = 4 * pic->w * pic->h;
    if (pic->blocks) {
        expand_source(pic, pic->pixels);
        free(pic->source);
        pic->source = NULL;
        pic->blocks = NULL;
        rotate_pixels(pic->pixels, temp, pic->w, pic->h);
        memcpy(pic->pixels, temp, bytes);
        prepare_image(pic, NULL, true, temp);
        if (pic->source != temp) free(temp);
    } else {
        rotate_pixels(pic->pixels, temp, pic->w, pic->h);
        if (pic->owned) {
            BYTE *old = pic->pixels;
            pic->pixels = temp;
            temp = old;
        } else {
            // The Blood fallback owns the display buffer for the entire call.
            memcpy(pic->pixels, temp, bytes);
        }
        if (pic->source) {
            rotate_pixels(pic->source, temp, pic->w, pic->h);
            free(pic->source);
            pic->source = temp;
        } else free(temp);
    }
    UINT old_w = pic->w;
    pic->w = pic->h;
    pic->h = old_w;
}
