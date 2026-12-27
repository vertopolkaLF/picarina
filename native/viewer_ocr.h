// Like the gallery, one viewer owns this state. The OCR thread sees only
// its own snapshot, even if the user rotates, switches files or closes.
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif
#define WM_OCR_READY (WM_APP + 204)
static const UINT_PTR ocr_timer = 2;
static const UINT_PTR ocr_progress_timer = 3;

// A cut before each displayed character plus a sentinel after the last.
typedef struct { int offset; double fraction; } OcrCut;
typedef struct { int word, letter; } OcrPosition;
typedef struct { OcrPosition first, last; } OcrRange;

typedef struct {
    double left, top, right, bottom; // Fractions of the displayed image.
    UINT line;
    wchar_t *text;
    OcrCut *cuts;
    int text_len;
    int letters;
} OcrWord;

typedef struct {
    HWND hwnd;
    UINT w, h;
    BYTE *gray;
    OcrWord *words;
    OcrCut *cuts_buf;
    int count, capacity;
    LONG generation;
    bool success;
    unsigned turns;
} OcrJob;

static struct {
    OcrJob *result;
    void *volatile delivery;
    volatile LONG generation;
    bool busy, whole_words;
    OcrPosition pressed, anchor, end;
} ocr = {.pressed.word = -1, .anchor.word = -1};

static inline bool ocr_cancelled(const OcrJob *job) {
    return InterlockedCompareExchange(&ocr.generation, 0, 0) != job->generation;
}

static void free_ocr(OcrJob *job) {
    if (!job) return;
    for (int i = 0; i < job->count; ++i) free(job->words[i].text);
    free(job->cuts_buf);
    free(job->words);
    free(job->gray);
    free(job);
}

static int32_t add_word(void *context, uint32_t line, const float *box, const uint16_t *text, size_t n) {
    OcrJob *job = context;
    if (ocr_cancelled(job) || !n || n > 65535 || job->count >= 65536) return 0;
    if (job->count == job->capacity) {
        int capacity = job->capacity ? job->capacity * 2 : 32;
        OcrWord *words = realloc(job->words, (size_t)capacity * sizeof(OcrWord));
        if (!words) return 0;
        job->capacity = capacity;
        job->words = words;
    }
    wchar_t *copy = malloc((n + 1) * sizeof(wchar_t));
    if (!copy) return 0;
    memcpy(copy, text, n * sizeof(wchar_t));
    copy[n] = 0;
    job->words[job->count++] = (OcrWord){
        .left = box[0] / job->w, .top = box[1] / job->h,
        .right = box[2] / job->w, .bottom = box[3] / job->h,
        .line = line, .text = copy, .text_len = (int)n
    };
    return 1;
}

// Glyph advances are no longer needed when column analysis starts.
typedef struct {
    int local[768]; // 512 gaps plus two 512-byte contrast arrays.
    int *heap;
    size_t capacity;
} OcrLayoutScratch;

static int *layout_buffer(OcrLayoutScratch *s, size_t bytes) {
    if (bytes <= sizeof(s->local)) return s->local;
    if (bytes > s->capacity) {
        int *p = realloc(s->heap, bytes);
        if (!p) return NULL;
        s->heap = p;
        s->capacity = bytes;
    }
    return s->heap;
}

// Windows OCR supplies only word boxes. Look for low-contrast columns
// between glyphs in the same bitmap, for both light and dark backgrounds.
static void refine_cuts(const OcrJob *job, OcrWord *word, OcrLayoutScratch *scratch) {
    int left = (int)fmax(0, floor(word->left * job->w));
    // Include one row of background so a solid vertical stroke (l, I)
    // doesn't look like an empty column in a tightly cropped word.
    int top = (int)fmax(0, floor(word->top * job->h) - 1);
    int right = (int)fmin(job->w, ceil(word->right * job->w));
    int bottom = (int)fmin(job->h, ceil(word->bottom * job->h) + 1);
    int width = right - left;
    if (!job->gray || width < word->letters * 2 || bottom - top < 3) return;
    int *gaps = layout_buffer(scratch, (size_t)width * (sizeof(int) + 2));
    if (!gaps) return;
    BYTE *col_min = (BYTE *)(gaps + width);
    BYTE *col_max = col_min + width;
    const BYTE *row = job->gray + (size_t)top * job->w + left;
    memcpy(col_min, row, (size_t)width);
    memcpy(col_max, row, (size_t)width);
    for (int y = top + 1; y < bottom; ++y) {
        row += job->w;
        int x = 0;
#if defined(__SSE2__) || defined(_M_X64)
        for (; x + 16 <= width; x += 16) {
            __m128i v = _mm_loadu_si128((const __m128i *)(row + x));
            __m128i lo = _mm_loadu_si128((const __m128i *)(col_min + x));
            __m128i hi = _mm_loadu_si128((const __m128i *)(col_max + x));
            _mm_storeu_si128((__m128i *)(col_min + x), _mm_min_epu8(lo, v));
            _mm_storeu_si128((__m128i *)(col_max + x), _mm_max_epu8(hi, v));
        }
#endif
        for (; x < width; ++x) {
            BYTE v = row[x];
            if (v < col_min[x]) col_min[x] = v;
            if (v > col_max[x]) col_max[x] = v;
        }
    }
    int count = 0, blank = -1;
    for (int x = 0; x < width; ++x) {
        if ((int)col_max[x] - (int)col_min[x] < 24) {
            if (blank < 0) blank = x;
        } else if (blank >= 0) {
            if (blank > 0) gaps[count++] = blank + x; // Twice the midpoint.
            blank = -1;
        }
    }
    // When glyphs touch or have internal gaps, snap only nearby cuts.
    OcrCut *cuts = word->cuts;
    int gap = 0;
    for (int i = 1; i < word->letters && count; ++i) {
        double expected = cuts[i].fraction;
        while (gap + 1 < count && gaps[gap] + gaps[gap + 1] < 4 * width * expected) ++gap;
        double at = gaps[count == word->letters - 1 ? i - 1 : gap] / (2.0 * width);
        double radius = 0.45 * fmin(expected - cuts[i-1].fraction, cuts[i+1].fraction - expected);
        if (count == word->letters - 1 || fabs(at - expected) < radius)
            cuts[i].fraction = at;
    }
}

static void layout_word(const OcrJob *job, OcrWord *word, HDC dc, OcrCut *cuts, OcrLayoutScratch *scratch) {
    const wchar_t *s = word->text;
    int n = word->text_len;
    word->cuts = cuts;
    // Keep UTF-16 pairs, combining marks and joined characters together.
    for (int i = 0; i < n; ++i) {
        WORD type = 0;
        if (i && s[i] >= 0x300 && !IS_SURROGATE_PAIR(s[i-1], s[i]))
            GetStringTypeW(CT_CTYPE3, s + i, 1, &type);
        if (i && (IS_LOW_SURROGATE(s[i]) || (type & (C3_NONSPACING | C3_VOWELMARK)) ||
                  s[i] == 0x200d || s[i-1] == 0x200d || (s[i] >= 0xfe00 && s[i] <= 0xfe0f))) continue;
        cuts[word->letters++].offset = i;
    }
    cuts[word->letters] = (OcrCut){n, 1};
    if (word->letters == 1) return;
    SIZE extent;
    int *advances = layout_buffer(scratch, (size_t)n * sizeof(int));
    bool measured = dc && advances && GetTextExtentExPointW(dc, s, n, INT_MAX, NULL, advances, &extent)
                    && extent.cx > 0;
    for (int i = 1; i < word->letters; ++i) {
        cuts[i].fraction = measured ? (double)advances[cuts[i].offset - 1] / extent.cx
                                    : (double)i / word->letters;
    }
    refine_cuts(job, word, scratch);
}

static bool layout_ocr(OcrJob *job) {
    if (!job->count) return true;
    size_t total_cuts = 0;
    for (int i = 0; i < job->count; ++i) total_cuts += (size_t)job->words[i].text_len + 1;
    job->cuts_buf = calloc(total_cuts, sizeof(OcrCut));
    if (!job->cuts_buf) return false;
    HDC dc = CreateCompatibleDC(NULL);
    HFONT font = CreateFontW(-96, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                              DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ old = dc && font ? SelectObject(dc, font) : NULL;
    OcrLayoutScratch scratch = {0};
    OcrCut *cursor = job->cuts_buf;
    bool ok = true;
    for (int i = 0; i < job->count; ++i) {
        if (ocr_cancelled(job)) { ok = false; break; }
        layout_word(job, &job->words[i], dc, cursor, &scratch);
        cursor += job->words[i].letters + 1;
    }
    free(scratch.heap);
    if (old) SelectObject(dc, old);
    if (font) DeleteObject(font);
    if (dc) DeleteDC(dc);
    return ok;
}

static DWORD WINAPI run_ocr(void *data) {
    OcrJob *job = data;
    if (!ocr_cancelled(job)) {
        job->success = pp_viewer_ocr(job->gray, job->w, job->h, job, add_word);
        if (job->success) job->success = !ocr_cancelled(job) && layout_ocr(job);
    }
    free(job->gray);
    job->gray = NULL;
    HWND hwnd = job->hwnd;
    InterlockedExchangePointer(&ocr.delivery, job);
    if (!PostMessageW(hwnd, WM_OCR_READY, 0, 0))
        free_ocr(InterlockedExchangePointer(&ocr.delivery, NULL));
    return 0;
}

static void ocr_status(HWND hwnd, Picture *pic, const wchar_t *label) {
    pic->bar.ocr = label;
    RECT r;
    GetClientRect(hwnd, &r);
    r.top = r.bottom - dp(pic, 34);
    viewer_redraw(hwnd, pic, &r);
}

static void schedule_ocr(HWND hwnd, Picture *pic) {
    if (ocr.pressed.word >= 0 && GetCapture() == hwnd) ReleaseCapture();
    free_ocr(ocr.result);
    ocr.result = NULL;
    ocr.anchor.word = -1;
    InterlockedIncrement(&ocr.generation);
    pic->bar.ocr = NULL;
    if (gif_playing(pic)) {
        KillTimer(hwnd, ocr_timer);
        KillTimer(hwnd, ocr_progress_timer);
        return;
    }
    // Avoid flashing a progress label on quick reads and cache hits.
    SetTimer(hwnd, ocr_progress_timer, 400, NULL);
    // Debounce rapid gallery navigation. Only one recognition can be in flight.
    if (!ocr.busy) SetTimer(hwnd, ocr_timer, 80, NULL);
}

static inline BYTE viewer_luma(const BYTE *p, bool white_background) {
    int v = (29 * p[0] + 150 * p[1] + 77 * p[2]) >> 8;
    return (BYTE)(white_background ? 255 - (255 - v) * p[3] / 255 : v);
}

#if defined(__SSE2__) || defined(_M_X64)
static inline __m128i viewer_luma_4px(__m128i v, __m128i zero, __m128i weights) {
    __m128i lo = _mm_madd_epi16(_mm_unpacklo_epi8(v, zero), weights);
    __m128i hi = _mm_madd_epi16(_mm_unpackhi_epi8(v, zero), weights);
    __m128i bg = _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(lo), _mm_castsi128_ps(hi), _MM_SHUFFLE(2, 0, 2, 0)));
    __m128i r = _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(lo), _mm_castsi128_ps(hi), _MM_SHUFFLE(3, 1, 3, 1)));
    return _mm_srli_epi32(_mm_add_epi32(bg, r), 8);
}
#endif

static void gray_bgra(BYTE *dst, const BYTE *src, size_t count, bool white) {
    size_t i = 0;
#if defined(__SSE2__) || defined(_M_X64)
    const __m128i zero = _mm_setzero_si128();
    const __m128i weights = _mm_set_epi16(0, 77, 150, 29, 0, 77, 150, 29);
    const __m128i opaque = _mm_set1_epi32(255);
    for (; i + 16 <= count; i += 16, src += 64, dst += 16) {
        __m128i v0 = _mm_loadu_si128((const __m128i *)src);
        __m128i v1 = _mm_loadu_si128((const __m128i *)(src + 16));
        __m128i v2 = _mm_loadu_si128((const __m128i *)(src + 32));
        __m128i v3 = _mm_loadu_si128((const __m128i *)(src + 48));
        __m128i all = _mm_and_si128(_mm_and_si128(v0, v1), _mm_and_si128(v2, v3));
        if (!white || _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_srli_epi32(all, 24), opaque))) == 15) {
            __m128i a = viewer_luma_4px(v0, zero, weights);
            __m128i b = viewer_luma_4px(v1, zero, weights);
            __m128i c = viewer_luma_4px(v2, zero, weights);
            __m128i d = viewer_luma_4px(v3, zero, weights);
            _mm_storeu_si128((__m128i *)dst, _mm_packus_epi16(_mm_packs_epi32(a, b), _mm_packs_epi32(c, d)));
        } else {
            for (int j = 0; j < 16; ++j) dst[j] = viewer_luma(src + 4 * j, true);
        }
    }
#endif
    for (; i < count; ++i, src += 4) *dst++ = viewer_luma(src, white);
}

static BYTE *viewer_gray(const Picture *pic, UINT *w, UINT *h, bool white_background) {
    UINT longest = pic->w > pic->h ? pic->w : pic->h;
    double scale = fmin(1, 4096.0 / longest);
    UINT width = (UINT)fmax(1, round(pic->w * scale));
    UINT height = (UINT)fmax(1, round(pic->h * scale));
    size_t count = (size_t)width * height;
    BYTE *gray = malloc(count);
    if (!gray) return NULL;
    // OCR uses the displayed pixels. A QR code often has black modules on
    // transparent paper, so give it a white background. Limit each snapshot to 16 MiB.
    *w = width;
    *h = height;
    if (width == pic->w && height == pic->h) {
        if (!white_background) {
            gray_bgra(gray, pic->pixels, count, false);
            return gray;
        }
        if (pic->blocks) {
            // Decode sequentially instead of looking up a packed offset per pixel.
            BYTE block[4 * PIXEL_BLOCK];
            for (size_t i = 0; i < count; i += PIXEL_BLOCK) {
                UINT n = count - i < PIXEL_BLOCK ? (UINT)(count - i) : PIXEL_BLOCK;
                UINT tag = pic->blocks[i / PIXEL_BLOCK];
                const BYTE *p = pic->pixels + 4 * i;
                if (!tag) {
                    gray_bgra(gray + i, p, n, false);
                } else {
                    memcpy(block, p, 4 * n);
                    restore_colors(pic, tag, block, n);
                    for (UINT j = 0; j < n; ++j) gray[i + j] = viewer_luma(block + 4 * j, true);
                }
            }
            return gray;
        }
        if (!pic->source) {
            gray_bgra(gray, pic->pixels, count, true);
            return gray;
        }
        for (size_t i = 0; i < count; ++i) {
            DWORD original;
            const BYTE *p = pic->pixels + 4 * i;
            if (p[3] && p[3] != 255) {
                original = original_bgra(pic, (UINT)i);
                p = (const BYTE *)&original;
            }
            gray[i] = viewer_luma(p, true);
        }
        return gray;
    }

    // Precompute horizontal sample coordinates once instead of per pixel.
    UINT sx_map[4096]; // Width is capped by the snapshot scale.
    for (UINT x = 0; x < width; ++x)
        sx_map[x] = pic->w == width ? x : (UINT)((x + 0.5) * pic->w / width);

    if (!white_background) {
#if defined(__SSE2__) || defined(_M_X64)
        const __m128i zero = _mm_setzero_si128();
        const __m128i weights = _mm_set_epi16(0, 77, 150, 29, 0, 77, 150, 29);
#endif
        for (UINT y = 0; y < height; ++y) {
            UINT sy = (UINT)((y + 0.5) * pic->h / height);
            const BYTE *row = pic->pixels + (size_t)sy * pic->w * 4;
            BYTE *dst = gray + (size_t)y * width;
            UINT x = 0;
#if defined(__SSE2__) || defined(_M_X64)
            for (; x + 8 <= width; x += 8) {
                __m128i v0 = _mm_set_epi32((int)read_bgra(row + 4 * (size_t)sx_map[x + 3]),
                                           (int)read_bgra(row + 4 * (size_t)sx_map[x + 2]),
                                           (int)read_bgra(row + 4 * (size_t)sx_map[x + 1]),
                                           (int)read_bgra(row + 4 * (size_t)sx_map[x]));
                __m128i v1 = _mm_set_epi32((int)read_bgra(row + 4 * (size_t)sx_map[x + 7]),
                                           (int)read_bgra(row + 4 * (size_t)sx_map[x + 6]),
                                           (int)read_bgra(row + 4 * (size_t)sx_map[x + 5]),
                                           (int)read_bgra(row + 4 * (size_t)sx_map[x + 4]));
                __m128i a = viewer_luma_4px(v0, zero, weights);
                __m128i b = viewer_luma_4px(v1, zero, weights);
                _mm_storel_epi64((__m128i *)(dst + x), _mm_packus_epi16(_mm_packs_epi32(a, b), zero));
            }
#endif
            for (; x < width; ++x) dst[x] = viewer_luma(row + 4 * (size_t)sx_map[x], false);
        }
    } else if (!pic->source) {
        for (UINT y = 0; y < height; ++y) {
            UINT sy = (UINT)((y + 0.5) * pic->h / height);
            const BYTE *row = pic->pixels + (size_t)sy * pic->w * 4;
            BYTE *dst = gray + (size_t)y * width;
            for (UINT x = 0; x < width; ++x)
                dst[x] = viewer_luma(row + 4 * (size_t)sx_map[x], true);
        }
    } else {
        for (UINT y = 0; y < height; ++y) {
            UINT sy = (UINT)((y + 0.5) * pic->h / height);
            const BYTE *row = pic->pixels + (size_t)sy * pic->w * 4;
            BYTE *dst = gray + (size_t)y * width;
            for (UINT x = 0; x < width; ++x) {
                UINT sx = sx_map[x];
                DWORD original;
                const BYTE *p = row + 4 * (size_t)sx;
                if (p[3] && p[3] != 255) {
                    original = original_bgra(pic, sy * pic->w + sx);
                    p = (const BYTE *)&original;
                }
                dst[x] = viewer_luma(p, true);
            }
        }
    }
    return gray;
}

static void start_ocr(HWND hwnd, Picture *pic) {
    KillTimer(hwnd, ocr_timer);
    if (ocr.busy || !pic->pixels || ocr.result || gif_playing(pic)) return;
    OcrJob *job = calloc(1, sizeof(*job));
    if (!job) goto failed;
    job->hwnd = hwnd;
    job->generation = InterlockedCompareExchange(&ocr.generation, 0, 0);
    job->gray = viewer_gray(pic, &job->w, &job->h, false);
    if (!job->gray) goto failed;
    HANDLE thread = CreateThread(NULL, 0, run_ocr, job, 0, NULL);
    if (thread) {
        ocr.busy = true;
        CloseHandle(thread);
        return;
    }
failed:
    free_ocr(job);
    KillTimer(hwnd, ocr_progress_timer);
    ocr_status(hwnd, pic, tr_viewer_ocr_unavailable(pp_ui_lang()));
}

static void finish_ocr(HWND hwnd, Picture *pic) {
    OcrJob *job = InterlockedExchangePointer(&ocr.delivery, NULL);
    if (!job) return;
    KillTimer(hwnd, ocr_progress_timer);
    ocr.busy = false;
    const PpLang lang = pp_ui_lang();
    if (ocr_cancelled(job)) {
        free_ocr(job);
        schedule_ocr(hwnd, pic);
    } else if (!job->success) {
        free_ocr(job);
        ocr_status(hwnd, pic, tr_viewer_ocr_unavailable(lang));
    } else {
        ocr.result = job;
        ocr_status(hwnd, pic, job->count ? tr_viewer_ocr_ready(lang) : NULL);
        POINT cursor;
        if (!GetCapture() && GetForegroundWindow() == hwnd &&
            GetCursorPos(&cursor) && WindowFromPoint(cursor) == hwnd)
            SendMessageW(hwnd, WM_SETCURSOR, (WPARAM)hwnd, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
    }
}

static void rotate_ocr(HWND hwnd, Picture *pic) {
    if (!ocr.result || !ocr.result->count) {
        schedule_ocr(hwnd, pic);
        return;
    }
    ocr.result->turns = (ocr.result->turns + 1) % 4;
    for (int i = 0; i < ocr.result->count; ++i) {
        OcrWord *w = &ocr.result->words[i];
        double left = w->left, right = w->right;
        w->left = 1 - w->bottom;
        w->right = 1 - w->top;
        w->top = left;
        w->bottom = right;
    }
}

static RECT word_rect(const Picture *pic, Span x, Span y, OcrWord w) {
    double sx = (double)x.length / x.count, sy = (double)y.length / y.count;
    return (RECT){
        x.pos + (int)floor((w.left * pic->w - x.first) * sx),
        y.pos + (int)floor((w.top * pic->h - y.first) * sy),
        x.pos + (int)ceil((w.right * pic->w - x.first) * sx),
        y.pos + (int)ceil((w.bottom * pic->h - y.first) * sy)
    };
}

// Only a real hit may start a selection. Once captured, dragging through
// whitespace extends the range to the nearest word in reading order.
static int word_at(const Picture *pic, RECT area, POINT p, bool nearest) {
    if (!ocr.result || !ocr.result->count || IsRectEmpty(&area) || (!nearest && !PtInRect(&area, p))) return -1;
    Span x, y;
    image_spans(pic, area, &x, &y);
    if (x.count <= 0 || y.count <= 0) return -1;
    int best = -1;
    double distance = INFINITY;
    bool on_line = false;
    for (int i = 0; i < ocr.result->count; ++i) {
        RECT r = word_rect(pic, x, y, ocr.result->words[i]);
        if (PtInRect(&r, p)) return i;
        if (!nearest) continue;
        double dx = fmax(0, fmax(r.left - p.x, p.x - r.right));
        double dy = fmax(0, fmax(r.top - p.y, p.y - r.bottom));
        // Stay on the current line when dragging past its last word.
        bool vertical = ocr.result->turns & 1;
        bool same_row = (vertical ? dx : dy) == 0;
        if (on_line && !same_row) continue;
        double d = vertical ? 4 * dx * dx + dy * dy : dx * dx + 4 * dy * dy;
        if (same_row != on_line || d < distance) {
            best = i;
            distance = d;
            on_line = same_row;
        }
    }
    return best;
}

// Input and highlighting share the same rounded boundaries at every zoom.
static int letter_edge(const OcrWord *word, RECT rect, int index) {
    bool vertical = ocr.result->turns & 1;
    int start = vertical ? rect.top : rect.left;
    int end = vertical ? rect.bottom : rect.right;
    double t = word->cuts[index].fraction;
    return start + (int)round((end - start) * (ocr.result->turns >= 2 ? 1 - t : t));
}

static OcrPosition letter_at(const Picture *pic, RECT area, POINT point, bool nearest) {
    int index = word_at(pic, area, point, nearest);
    if (index < 0) return (OcrPosition){-1, 0};
    Span x, y;
    image_spans(pic, area, &x, &y);
    const OcrWord *word = &ocr.result->words[index];
    RECT r = word_rect(pic, x, y, *word);
    int coord = (ocr.result->turns & 1) ? point.y : point.x;
    int i = 0;
    while (i + 1 < word->letters) {
        int edge = letter_edge(word, r, i + 1);
        if (ocr.result->turns >= 2 ? coord >= edge : coord < edge) break;
        ++i;
    }
    return (OcrPosition){index, i};
}

static void select_text(HWND hwnd, Picture *pic, OcrPosition anchor, OcrPosition end, bool whole_words) {
    if (ocr.anchor.word == anchor.word && ocr.anchor.letter == anchor.letter &&
        ocr.end.word == end.word && ocr.end.letter == end.letter && ocr.whole_words == whole_words) return;
    ocr.anchor = anchor;
    ocr.end = end;
    ocr.whole_words = whole_words;
    RECT area = image_area(hwnd, pic);
    viewer_redraw(hwnd, pic, &area);
}

static void clear_selection(HWND hwnd, Picture *pic) {
    if (ocr.anchor.word < 0) return;
    OcrPosition none = {-1, 0};
    select_text(hwnd, pic, none, none, false);
}

static void extend_selection(HWND hwnd, Picture *pic, POINT point) {
    // Ignore click jitter until a drag begins. Returning to the starting
    // letter after crossing the threshold still selects that letter.
    if (ocr.anchor.word < 0 && abs(point.x - pic->last.x) < dp(pic, 2) &&
        abs(point.y - pic->last.y) < dp(pic, 2)) return;
    OcrPosition end = letter_at(pic, image_area(hwnd, pic), point, true);
    if (end.word >= 0) select_text(hwnd, pic, ocr.pressed, end, ocr.whole_words);
}

static OcrRange selection_range(void) {
    OcrPosition a = ocr.anchor, b = ocr.end;
    bool reverse = a.word > b.word || (a.word == b.word && a.letter > b.letter);
    OcrRange range = reverse ? (OcrRange){b, a} : (OcrRange){a, b};
    if (ocr.whole_words) {
        range.first.letter = 0;
        range.last.letter = ocr.result->words[range.last.word].letters - 1;
    }
    return range;
}

static wchar_t *selected_text(void) {
    if (ocr.anchor.word < 0) return NULL;
    OcrRange range = selection_range();
    int first = range.first.word, last = range.last.word;
    OcrWord *words = ocr.result->words;
    size_t len = 1;
    for (int i = first; i <= last; ++i) len += wcslen(words[i].text) + 2;
    wchar_t *text = malloc(len * sizeof(wchar_t));
    if (!text) return NULL;
    wchar_t *dst = text;
    for (int i = first; i <= last; ++i) {
        if (i > first) {
            if (words[i].line == words[i-1].line) *dst++ = L' ';
            else { *dst++ = L'\r'; *dst++ = L'\n'; }
        }
        int start = i == first ? words[i].cuts[range.first.letter].offset : 0;
        int end = i == last ? words[i].cuts[range.last.letter + 1].offset
                            : words[i].cuts[words[i].letters].offset;
        size_t n = end - start;
        wmemcpy(dst, words[i].text + start, n);
        dst += n;
    }
    *dst = 0;
    return text;
}

static void paint_selection(HDC dc, const Picture *pic, Span x, Span y) {
    if (ocr.anchor.word < 0) return;
    HDC tint = CreateCompatibleDC(dc);
    HBITMAP pixel = CreateCompatibleBitmap(dc, 1, 1);
    if (tint && pixel) {
        HGDIOBJ old = SelectObject(tint, pixel);
        SetPixelV(tint, 0, 0, RGB(56, 140, 255));
        BLENDFUNCTION blend = {AC_SRC_OVER, 0, 100, 0};
        OcrRange range = selection_range();
        int first = range.first.word, last = range.last.word;
        RECT image = {x.pos, y.pos, x.pos + x.length, y.pos + y.length};
        for (int i = first; i <= last; ++i) {
            const OcrWord *word = &ocr.result->words[i];
            RECT r = word_rect(pic, x, y, *word);
            if (i == first || i == last) {
                int a = letter_edge(word, r, i == first ? range.first.letter : 0);
                int b = letter_edge(word, r, i == last ? range.last.letter + 1 : word->letters);
                int lo = a < b ? a : b, hi = a < b ? b : a;
                if (ocr.result->turns & 1) { r.top = lo; r.bottom = hi; }
                else { r.left = lo; r.right = hi; }
            }
            if (IntersectRect(&r, &image, &r) && RectVisible(dc, &r))
                GdiAlphaBlend(dc, r.left, r.top, r.right - r.left, r.bottom - r.top,
                              tint, 0, 0, 1, 1, blend);
        }
        SelectObject(tint, old);
    }
    if (pixel) DeleteObject(pixel);
    if (tint) DeleteDC(tint);
}
