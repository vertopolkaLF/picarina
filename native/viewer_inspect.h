// Inspectors replace the filmstrip temporarily, leaving the image geometry intact.
#define WM_QR_READY (WM_APP + 205)
static const UINT_PTR ruler_timer = 5;
typedef struct {
    HWND hwnd;
    BYTE *gray;
    UINT w, h;
    int count;
    wchar_t values[32768];
} QrJob;

static struct {
    void *volatile delivery;
    QrJob *result;
    bool busy, stale;
    int index;
    const wchar_t *value;
} qr;

static DWORD WINAPI scan_qr(void *data) {
    QrJob *job = data;
    job->count = pp_viewer_qr(job->gray, job->w, job->h, (uint16_t *)job->values, ARRAYSIZE(job->values));
    free(job->gray);
    HWND hwnd = job->hwnd;
    InterlockedExchangePointer(&qr.delivery, job);
    if (!PostMessageW(hwnd, WM_QR_READY, 0, 0))
        free(InterlockedExchangePointer(&qr.delivery, NULL));
    return 0;
}

static void start_qr(HWND hwnd, Picture *pic) {
    if (qr.busy || pic->w < 8 || pic->h < 8) return;
    QrJob *job = calloc(1, sizeof(*job));
    if (job) {
        job->hwnd = hwnd;
        job->gray = viewer_gray(pic, &job->w, &job->h, true);
        HANDLE thread = job->gray ? CreateThread(NULL, 0, scan_qr, job, 0, NULL) : NULL;
        if (thread) {
            qr.busy = true;
            CloseHandle(thread);
            return;
        }
        free(job->gray);
        free(job);
    }
    toolbar_notice(hwnd, pic, L"Scan failed");
}

static void finish_qr(HWND hwnd, Picture *pic) {
    QrJob *job = InterlockedExchangePointer(&qr.delivery, NULL);
    if (!job) return;
    qr.busy = false;
    if (qr.stale) {
        free(job);
        qr.stale = false;
        if (pic->inspect.mode == SCAN_QR) start_qr(hwnd, pic);
    } else {
        qr.result = job;
        qr.index = 0;
        qr.value = job->count > 0 ? job->values : NULL;
    }
    RECT r = strip_rect(hwnd, pic);
    viewer_redraw(hwnd, pic, &r);
}

static void inspect_mode(HWND hwnd, Picture *pic, InspectMode mode) {
    if (!pic->pixels) return;
    Inspector *i = &pic->inspect;
    if (GetCapture() == hwnd) ReleaseCapture();
    if (mode == SCAN_QR && i->mode == SCAN_QR && qr.value && qr.result->count > 1) {
        qr.index = (qr.index + 1) % qr.result->count;
        qr.value = qr.index ? qr.value + wcslen(qr.value) + 1 : qr.result->values;
        RECT r = strip_rect(hwnd, pic);
        viewer_redraw(hwnd, pic, &r);
        return;
    }
    if (mode == i->mode) mode = BROWSE;
    if (mode && gif_playing(pic)) toggle_gif(hwnd, pic);
    clear_selection(hwnd, pic);
    free(qr.result);
    qr.result = NULL;
    qr.value = NULL;
    qr.stale = qr.busy;
    *i = (Inspector){.mode = mode};
    pic->tools.sampled = false;
    pic->tools.notice = NULL;
    if (mode == SCAN_QR) start_qr(hwnd, pic);
    POINT p;
    if (GetCursorPos(&p) && ScreenToClient(hwnd, &p)) {
        sample_at(hwnd, pic, p);
        inspect_hover(hwnd, pic, p);
    }
    viewer_redraw(hwnd, pic, NULL);
}

static DWORD displayed_color(const Picture *pic, POINT p) {
    DWORD c;
    memcpy(&c, pic->pixels + 4 * (p.y * pic->w + p.x), 4);
    return c;
}

static void update_dimensions(Inspector *i) {
    swprintf(i->result, 96, L"Width %ld px      Height %ld px",
             i->span.right-i->span.left, i->span.bottom-i->span.top);
}

static void adjust_ruler(HWND hwnd, Picture *pic, POINT cursor, int delta) {
    Inspector *i = &pic->inspect;
    i->wheel_remainder += delta;
    int steps = i->wheel_remainder / WHEEL_DELTA;
    i->wheel_remainder %= WHEEL_DELTA;
    if (!steps) return;
    pic->ruler_level = view_max(1, view_min(RULER_LEVELS, pic->ruler_level + steps));
    RECT area = image_area(hwnd, pic);
    // A locked measurement stays anchored to its source pixel, even after zooming.
    POINT at;
    if (!i->locked && image_point(pic, area, cursor, &at)) {
        i->cursor = at;
        i->valid = true;
    }
    if (i->valid) {
        i->span = measure_gap(pic, i->cursor);
        update_dimensions(i);
        i->show_sensitivity = SetTimer(hwnd, ruler_timer, 1300, NULL) != 0;
        viewer_redraw(hwnd, pic, &area);
    }
    RECT strip = strip_rect(hwnd, pic);
    viewer_redraw(hwnd, pic, &strip);
}

static void inspect_hover(HWND hwnd, Picture *pic, POINT point) {
    Inspector *i = &pic->inspect;
    if (!((i->mode == RULER && !i->locked) || i->measuring ||
          (i->mode == CONTRAST && i->locked))) return;
    RECT area = image_area(hwnd, pic);
    POINT at;
    if (i->measuring) {
        Span x, y;
        image_spans(pic, area, &x, &y);
        point.x = view_max(x.pos, view_min(x.pos+x.length-1, point.x));
        point.y = view_max(y.pos, view_min(y.pos+y.length-1, point.y));
    }
    if (!image_point(pic, area, point, &at)) return;
    i->cursor = at;
    i->valid = true;
    if (i->mode == CONTRAST) {
        DWORD c = displayed_color(pic, at);
        double ratio = contrast_ratio(i->reference, c);
        swprintf(i->result, 96, L"#%06X   /   #%06X      %.2f:1    %ls", i->reference & 0xffffff,
                 c & 0xffffff, ratio, ratio >= 7 ? L"AAA" : ratio >= 4.5 ? L"AA" :
                 ratio >= 3 ? L"AA large text only" : L"Below AA");
    } else {
        POINT a = i->start;
        i->span = i->mode == RULER ? measure_gap(pic, at) :
            (RECT){view_min(a.x,at.x), view_min(a.y,at.y), view_max(a.x,at.x)+1, view_max(a.y,at.y)+1};
        update_dimensions(i);
        viewer_redraw(hwnd, pic, &area);
    }
    RECT strip = strip_rect(hwnd, pic);
    viewer_redraw(hwnd, pic, &strip);
}

static void copy_inspection(HWND hwnd, Picture *pic) {
    Inspector *i = &pic->inspect;
    if (i->mode == SCAN_QR) {
        if (qr.value) copy_text(hwnd, pic, qr.value);
    } else if (i->mode == RULER || i->mode == CONTRAST) {
        if (i->valid) copy_text(hwnd, pic, i->result);
    } else copy_sample(hwnd, pic);
}

static void inspect_click(HWND hwnd, Picture *pic, POINT point) {
    Inspector *i = &pic->inspect;
    POINT at;
    if (!image_point(pic, image_area(hwnd, pic), point, &at)) return;
    switch (i->mode) {
    case RULER:
        inspect_hover(hwnd, pic, point);
        i->locked = !i->locked;
        break;
    case PICK_MEAN:
        i->start = at;
        i->measuring = true;
        SetCapture(hwnd);
        inspect_hover(hwnd, pic, point);
        break;
    case CONTRAST:
        if (!i->locked) {
            i->reference = displayed_color(pic, at);
            i->locked = true;
            inspect_hover(hwnd, pic, point);
        } else {
            inspect_hover(hwnd, pic, point);
            i->locked = false;
            copy_inspection(hwnd, pic);
        }
        break;
    case SCAN_QR: break;
    default:
        if (sample_at(hwnd, pic, point)) copy_sample(hwnd, pic);
    }
    RECT strip = strip_rect(hwnd, pic);
    viewer_redraw(hwnd, pic, &strip);
}

static void end_average(HWND hwnd, Picture *pic, POINT point) {
    Inspector *i = &pic->inspect;
    inspect_hover(hwnd, pic, point);
    i->measuring = false;
    ReleaseCapture();
    pic->tools.bgra = mean_color(pic, i->span);
    pic->tools.sampled = true;
    color_text(pic->tools.bgra, pic->tools.format, i->result);
    copy_sample(hwnd, pic);
    viewer_redraw(hwnd, pic, NULL);
}

static int project_edge(Span s, double v) {
    double scaled = s.pos + round((v - s.first) * s.length / s.count);
    return (int)fmax(-1000000, fmin(1000000, scaled));
}

static void paint_measure(HDC dc, const Picture *pic, RECT area, Span x, Span y) {
    const Inspector *i = &pic->inspect;
    if (!i->valid || (i->mode != RULER && !i->measuring)) return;
    int saved = SaveDC(dc);
    IntersectClipRect(dc, x.pos, y.pos, x.pos+x.length, y.pos+y.length);
    RECT r = {project_edge(x, i->span.left), project_edge(y, i->span.top),
              project_edge(x, i->span.right), project_edge(y, i->span.bottom)};
    int cx = project_edge(x, i->cursor.x + .5), cy = project_edge(y, i->cursor.y + .5);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    for (int width = 3; width >= 1; width -= 2) {
        HPEN pen = CreatePen(PS_SOLID, dp(pic, width), width == 3 ? RGB(18,28,44) : RGB(91,219,255));
        HGDIOBJ old = SelectObject(dc, pen);
        if (i->mode == RULER) {
            int d = dp(pic, 5);
            POINT lines[] = {{r.left,cy},{r.right-1,cy},{cx,r.top},{cx,r.bottom-1},
                {r.left,cy-d},{r.left,cy+d},{r.right-1,cy-d},{r.right-1,cy+d},
                {cx-d,r.top},{cx+d,r.top},{cx-d,r.bottom-1},{cx+d,r.bottom-1}};
            for (unsigned k = 0; k < ARRAYSIZE(lines); k += 2) Polyline(dc, lines+k, 2);
        } else Rectangle(dc, r.left, r.top, r.right, r.bottom);
        SelectObject(dc, old);
        DeleteObject(pen);
    }
    // Place the readout inside the image, clear of the sampled row and column.
    wchar_t size[64];
    swprintf(size, 64, L"%ld x %ld px", i->span.right-i->span.left, i->span.bottom-i->span.top);
    SelectObject(dc, pic->bar.font);
    int gap = dp(pic, 10), w = text_width(dc, size) + 2*gap, h = dp(pic, 26);
    int left = view_max(0, x.pos), top = view_max(area.top, y.pos);
    int right = view_min(area.right, x.pos+x.length), bottom = view_min(area.bottom, y.pos+y.length);
    wchar_t sensitivity[48];
    swprintf(sensitivity, 48, L"Sensitivity %d/%d", pic->ruler_level, RULER_LEVELS);
    int expanded = view_max(w, text_width(dc, sensitivity) + 2*gap);
    bool details = i->show_sensitivity && expanded+gap <= view_max(right-cx, cx-left) &&
                   h+dp(pic, 20)+gap <= view_max(bottom-cy, cy-top);
    if (details) {
        w = expanded;
        h += dp(pic, 20);
    }
    int bx = cx+gap+w <= right ? cx+gap : cx-gap-w;
    int by = cy+gap+h <= bottom ? cy+gap : cy-gap-h;
    if (bx >= left && by >= top && bx+w <= right && by+h <= bottom && cx >= left && cy >= top &&
        cx < right && cy < bottom) {
        RECT box = {bx, by, bx+w, by+h};
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(NULL_PEN));
        SetDCBrushColor(dc, RGB(25,40,58));
        RoundRect(dc, bx, by, bx+w, by+h, gap, gap);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(177,232,255));
        UINT flags = DT_SINGLELINE | DT_CENTER | DT_VCENTER;
        box.bottom = by + dp(pic, 26);
        DrawTextW(dc, size, -1, &box, flags);
        if (details) {
            box.top += dp(pic, 20);
            box.bottom = by+h;
            SetTextColor(dc, RGB(216,225,239));
            DrawTextW(dc, sensitivity, -1, &box, flags);
        }
    }
    RestoreDC(dc, saved);
}

static void paint_inspector(HDC dc, RECT r, const Picture *pic) {
    const Inspector *i = &pic->inspect;
    const wchar_t *value = i->result, *hint = L"Click to copy    /    Esc to exit";
    wchar_t label[128];
    switch (i->mode) {
    case SCAN_QR:
        value = qr.value ? qr.value : qr.busy ? L"Reading QR codes..." :
                qr.result && qr.result->count < 0 ? L"QR reader unavailable" : L"No QR code found";
        if (qr.value) {
            swprintf(label, 128, L"QR %d of %d    /    Click here to copy%ls    /    Esc to exit",
                     qr.index+1, qr.result->count, qr.result->count > 1 ? L"    /    Q for next" : L"");
            hint = label;
        } else hint = L"Esc to exit";
        break;
    case RULER:
        swprintf(label, 128, L"%ls      Sensitivity %d/%d",
                 i->valid ? i->result : L"Hover over a gap", pic->ruler_level, RULER_LEVELS);
        value = label;
        hint = i->locked ? L"Shift+wheel to adjust    /    Click to unlock    /    Ctrl+C to copy    /    Esc to exit" :
                           L"Shift+wheel to adjust    /    Click to lock    /    Ctrl+C to copy    /    Esc to exit";
        break;
    case PICK_MEAN:
        if (!i->valid) value = L"Average color";
        hint = L"Drag an area to copy its average color    /    Esc to exit";
        break;
    case CONTRAST:
        if (!i->valid) value = L"WCAG contrast";
        hint = i->locked ? L"Click second color to copy result    /    Esc to exit" :
                           L"Click first color    /    Esc to exit";
        break;
    case PICK_TEXT: value = L"Text color near the pointer"; break;
    default: value = L"Pixel color    /    Right-click eyedropper for more tools";
    }
    int saved = SaveDC(dc);
    SetDCBrushColor(dc, RGB(28,29,34));
    FillRect(dc, &r, GetStockObject(DC_BRUSH));
    SetBkMode(dc, TRANSPARENT);
    SelectObject(dc, pic->bar.font);
    InflateRect(&r, -dp(pic, 12), -dp(pic, 10));
    RECT title = r;
    title.bottom = r.top = (r.top + r.bottom)/2;
    UINT flags = DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS;
    SetTextColor(dc, RGB(156,205,255));
    DrawTextW(dc, value, -1, &title, flags);
    SetTextColor(dc, RGB(190,196,208));
    DrawTextW(dc, hint, -1, &r, flags);
    RestoreDC(dc, saved);
}
