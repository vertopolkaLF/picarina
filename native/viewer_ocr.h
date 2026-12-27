// Like the gallery, one viewer owns this state. The OCR thread sees only
// its own snapshot, even if the user rotates, switches files or closes.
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
    int letters;
} OcrWord;

typedef struct {
    HWND hwnd;
    UINT w, h;
    BYTE *gray;
    OcrWord *words;
    int count, capacity;
    bool success;
    unsigned turns;
} OcrJob;

static struct {
    OcrJob *result;
    void *volatile delivery;
    bool busy, superseded, whole_words;
    OcrPosition pressed, anchor, end;
} ocr = {.pressed.word = -1, .anchor.word = -1};

static void free_ocr(OcrJob *job) {
    if (!job) return;
    for (int i = 0; i < job->count; ++i) {
        free(job->words[i].cuts);
        free(job->words[i].text);
    }
    free(job->words);
    free(job->gray);
    free(job);
}

static int32_t add_word(void *context, uint32_t line, const float *box, const uint16_t *text, size_t n) {
    OcrJob *job = context;
    if (!n || n > 65535 || job->count >= 65536) return 0;
    if (job->count == job->capacity) {
        int capacity = job->capacity ? job->capacity * 2 : 32;
        OcrWord *words = realloc(job->words, capacity * sizeof(OcrWord));
        if (!words) return 0;
        job->capacity = capacity;
        job->words = words;
    }
    wchar_t *copy = calloc(n + 1, sizeof(wchar_t));
    if (!copy) return 0;
    memcpy(copy, text, n * sizeof(wchar_t));
    job->words[job->count++] = (OcrWord){
        .left = box[0] / job->w, .top = box[1] / job->h,
        .right = box[2] / job->w, .bottom = box[3] / job->h, .line = line, .text = copy
    };
    return 1;
}

// Windows OCR supplies only word boxes. Look for low-contrast columns
// between glyphs in the same bitmap, for both light and dark backgrounds.
static void refine_cuts(const OcrJob *job, OcrWord *word) {
    int left = (int)fmax(0, floor(word->left * job->w));
    // Include one row of background so a solid vertical stroke (l, I)
    // doesn't look like an empty column in a tightly cropped word.
    int top = (int)fmax(0, floor(word->top * job->h) - 1);
    int right = (int)fmin(job->w, ceil(word->right * job->w));
    int bottom = (int)fmin(job->h, ceil(word->bottom * job->h) + 1);
    int width = right - left;
    if (!job->gray || width < word->letters * 2 || bottom - top < 3) return;
    int *gaps = malloc(width * sizeof(int));
    if (!gaps) return;
    int count = 0, blank = -1;
    for (int x = 0; x < width; ++x) {
        int low = 255, high = 0;
        for (int y = top; y < bottom; ++y) {
            int v = job->gray[y * job->w + left + x];
            if (v < low) low = v;
            if (v > high) high = v;
        }
        if (high - low < 24) {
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
    free(gaps);
}

static bool layout_word(const OcrJob *job, OcrWord *word, HDC dc) {
    const wchar_t *s = word->text;
    int n = (int)wcslen(s);
    OcrCut *cuts = word->cuts = calloc(n + 1, sizeof(*cuts));
    if (!cuts) return false;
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
    if (word->letters == 1) return true;
    SIZE extent;
    int *advances = malloc(n * sizeof(int));
    bool measured = dc && advances && GetTextExtentExPointW(dc, s, n, INT_MAX, NULL, advances, &extent)
                    && extent.cx > 0;
    for (int i = 1; i < word->letters; ++i) {
        cuts[i].fraction = measured ? (double)advances[cuts[i].offset - 1] / extent.cx
                                    : (double)i / word->letters;
    }
    free(advances);
    refine_cuts(job, word);
    return true;
}

static bool layout_ocr(OcrJob *job) {
    if (!job->count) return true;
    HDC dc = CreateCompatibleDC(NULL);
    HFONT font = CreateFontW(-96, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                              DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ old = dc && font ? SelectObject(dc, font) : NULL;
    bool ok = true;
    for (int i = 0; ok && i < job->count; ++i) ok = layout_word(job, &job->words[i], dc);
    if (old) SelectObject(dc, old);
    if (font) DeleteObject(font);
    if (dc) DeleteDC(dc);
    return ok;
}

static DWORD WINAPI run_ocr(void *data) {
    OcrJob *job = data;
    job->success = pp_viewer_ocr(job->gray, job->w, job->h, job, add_word);
    if (job->success) job->success = layout_ocr(job);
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
    ocr.superseded = ocr.busy;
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

static BYTE *viewer_gray(const Picture *pic, UINT *w, UINT *h, bool white_background) {
    UINT longest = pic->w > pic->h ? pic->w : pic->h;
    double scale = fmin(1, 4096.0 / longest);
    UINT width = (UINT)fmax(1, round(pic->w * scale));
    UINT height = (UINT)fmax(1, round(pic->h * scale));
    BYTE *gray = malloc(width * height);
    if (!gray) return NULL;
    // OCR uses the displayed pixels. A QR code often has black modules on
    // transparent paper, so give it a white background. Limit each snapshot to 16 MiB.
    *w = width;
    *h = height;
    if (pic->blocks && white_background && width == pic->w && height == pic->h) {
        // Decode sequentially instead of looking up a packed offset per pixel.
        BYTE block[4 * PIXEL_BLOCK];
        UINT count = width * height;
        for (UINT i = 0; i < count; i += PIXEL_BLOCK) {
            UINT n = count - i < PIXEL_BLOCK ? count - i : PIXEL_BLOCK;
            UINT tag = pic->blocks[i / PIXEL_BLOCK];
            const BYTE *p = pic->pixels + 4 * i;
            if (tag) {
                memcpy(block, p, 4 * n);
                restore_colors(pic, tag, block, n);
                p = block;
            }
            for (UINT j = 0; j < n; ++j) gray[i + j] = viewer_luma(p + 4 * j, true);
        }
        return gray;
    }
    for (UINT y = 0; y < height; ++y) {
        UINT sy = (UINT)((y + 0.5) * pic->h / height);
        const BYTE *row = pic->pixels + 4 * sy * pic->w;
        for (UINT x = 0; x < width; ++x) {
            UINT sx = pic->w == width ? x : (UINT)((x + 0.5) * pic->w / width);
            DWORD original;
            const BYTE *p = row + 4 * sx;
            if (white_background && pic->source && p[3] && p[3] != 255) {
                original = original_bgra(pic, sy * pic->w + sx);
                p = (const BYTE *)&original;
            }
            gray[y * width + x] = viewer_luma(p, white_background);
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
    if (ocr.superseded) {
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
