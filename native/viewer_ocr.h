// Like the gallery, one viewer owns this state. The OCR thread sees only
// its own snapshot, even if the user rotates, switches files or closes.
#define WM_OCR_READY (WM_APP + 204)
static const UINT_PTR ocr_timer = 2;
static const UINT_PTR ocr_progress_timer = 3;

typedef struct {
    double left, top, right, bottom; // Fractions of the displayed image.
    UINT line;
    wchar_t *text;
} OcrWord;

typedef struct {
    HWND hwnd;
    UINT w, h;
    BYTE *gray;
    OcrWord *words;
    int count, capacity;
    bool success, vertical;
} OcrJob;

static struct {
    OcrJob *result;
    void *volatile delivery;
    bool busy, superseded, selecting;
    int anchor, end;
} ocr = {.anchor = -1};

static void free_ocr(OcrJob *job) {
    if (!job) return;
    for (int i = 0; i < job->count; ++i) free(job->words[i].text);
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
        box[0] / job->w, box[1] / job->h, box[2] / job->w, box[3] / job->h, line, copy
    };
    return 1;
}

static DWORD WINAPI run_ocr(void *data) {
    OcrJob *job = data;
    job->success = pp_viewer_ocr(job->gray, job->w, job->h, job, add_word);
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
    if (ocr.selecting && GetCapture() == hwnd) ReleaseCapture();
    free_ocr(ocr.result);
    ocr.result = NULL;
    ocr.anchor = -1;
    ocr.superseded = ocr.busy;
    pic->bar.ocr = NULL;
    // Avoid flashing a progress label on quick reads and cache hits.
    SetTimer(hwnd, ocr_progress_timer, 400, NULL);
    // Debounce rapid gallery navigation. Only one recognition can be in flight.
    if (!ocr.busy) SetTimer(hwnd, ocr_timer, 80, NULL);
}

static void start_ocr(HWND hwnd, Picture *pic) {
    KillTimer(hwnd, ocr_timer);
    if (ocr.busy || !pic->pixels || ocr.result) return;
    OcrJob *job = calloc(1, sizeof(*job));
    if (!job) goto failed;
    job->hwnd = hwnd;
    UINT longest = pic->w > pic->h ? pic->w : pic->h;
    double scale = fmin(1, 4096.0 / longest);
    job->w = (UINT)fmax(1, round(pic->w * scale));
    job->h = (UINT)fmax(1, round(pic->h * scale));
    job->gray = malloc(job->w * job->h);
    if (!job->gray) goto failed;
    // Use the composited DIB so transparent pixels and EXIF orientation
    // match the viewer. The private snapshot is bounded at 16 MiB.
    for (UINT y = 0; y < job->h; ++y) {
        UINT sy = (UINT)((y + 0.5) * pic->h / job->h);
        const BYTE *row = pic->pixels + 4 * sy * pic->w;
        for (UINT x = 0; x < job->w; ++x) {
            UINT sx = pic->w == job->w ? x : (UINT)((x + 0.5) * pic->w / job->w);
            const BYTE *p = row + 4 * sx;
            job->gray[y * job->w + x] = (BYTE)((29 * p[0] + 150 * p[1] + 77 * p[2]) >> 8);
        }
    }
    HANDLE thread = CreateThread(NULL, 0, run_ocr, job, 0, NULL);
    if (thread) {
        ocr.busy = true;
        CloseHandle(thread);
        return;
    }
failed:
    free_ocr(job);
    KillTimer(hwnd, ocr_progress_timer);
    ocr_status(hwnd, pic, L"OCR unavailable");
}

static void finish_ocr(HWND hwnd, Picture *pic) {
    OcrJob *job = InterlockedExchangePointer(&ocr.delivery, NULL);
    if (!job) return;
    KillTimer(hwnd, ocr_progress_timer);
    ocr.busy = false;
    if (ocr.superseded) {
        free_ocr(job);
        schedule_ocr(hwnd, pic);
    } else if (!job->success) {
        free_ocr(job);
        ocr_status(hwnd, pic, L"OCR unavailable");
    } else {
        ocr.result = job;
        ocr_status(hwnd, pic, job->count ? L"Text ready (Ctrl+A)" : NULL);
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
    ocr.result->vertical = !ocr.result->vertical;
    for (int i = 0; i < ocr.result->count; ++i) {
        OcrWord w = ocr.result->words[i];
        ocr.result->words[i] = (OcrWord){1 - w.bottom, w.left, 1 - w.top, w.right, w.line, w.text};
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
        bool same_row = (ocr.result->vertical ? dx : dy) == 0;
        if (on_line && !same_row) continue;
        double d = ocr.result->vertical ? 4 * dx * dx + dy * dy : dx * dx + 4 * dy * dy;
        if (same_row != on_line || d < distance) {
            best = i;
            distance = d;
            on_line = same_row;
        }
    }
    return best;
}

static void select_words(HWND hwnd, Picture *pic, int anchor, int end) {
    if (ocr.anchor == anchor && ocr.end == end) return;
    ocr.anchor = anchor;
    ocr.end = end;
    RECT area = image_area(hwnd, pic);
    viewer_redraw(hwnd, pic, &area);
}

static wchar_t *selected_text(void) {
    if (ocr.anchor < 0) return NULL;
    int first = ocr.anchor < ocr.end ? ocr.anchor : ocr.end;
    int last = ocr.anchor < ocr.end ? ocr.end : ocr.anchor;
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
        size_t n = wcslen(words[i].text);
        wmemcpy(dst, words[i].text, n);
        dst += n;
    }
    *dst = 0;
    return text;
}

static void paint_selection(HDC dc, const Picture *pic, Span x, Span y) {
    if (ocr.anchor < 0) return;
    HDC tint = CreateCompatibleDC(dc);
    HBITMAP pixel = CreateCompatibleBitmap(dc, 1, 1);
    if (tint && pixel) {
        HGDIOBJ old = SelectObject(tint, pixel);
        SetPixelV(tint, 0, 0, RGB(56, 140, 255));
        BLENDFUNCTION blend = {AC_SRC_OVER, 0, 100, 0};
        int first = ocr.anchor < ocr.end ? ocr.anchor : ocr.end;
        int last = ocr.anchor < ocr.end ? ocr.end : ocr.anchor;
        RECT image = {x.pos, y.pos, x.pos + x.length, y.pos + y.length};
        for (int i = first; i <= last; ++i) {
            RECT r = word_rect(pic, x, y, ocr.result->words[i]);
            if (IntersectRect(&r, &image, &r) && RectVisible(dc, &r))
                GdiAlphaBlend(dc, r.left, r.top, r.right - r.left, r.bottom - r.top,
                              tint, 0, 0, 1, 1, blend);
        }
        SelectObject(tint, old);
    }
    if (pixel) DeleteObject(pixel);
    if (tint) DeleteDC(tint);
}
