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
    toolbar_notice(hwnd, pic, tr_viewer_notice_scan_failed(pp_ui_lang()));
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
    toolbar_layout(hwnd, pic);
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
    wchar_t w_buf[24], h_buf[24];
    swprintf(w_buf, ARRAYSIZE(w_buf), L"%ld", i->span.right - i->span.left);
    swprintf(h_buf, ARRAYSIZE(h_buf), L"%ld", i->span.bottom - i->span.top);
    tr_viewer_inspect_dimensions(pp_ui_lang(), h_buf, w_buf, i->result, ARRAYSIZE(i->result));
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
        const PpLang lang = pp_ui_lang();
        DWORD c = displayed_color(pic, at);
        double ratio = contrast_ratio(i->reference, c);
        const wchar_t *grade = ratio >= 7 ? L"AAA" : ratio >= 4.5 ? L"AA" :
            ratio >= 3 ? tr_viewer_inspect_contrast_aa_large(lang) : tr_viewer_inspect_contrast_below_aa(lang);
        swprintf(i->result, ARRAYSIZE(i->result), L"#%06X   /   #%06X      %.2f:1    %ls",
                 i->reference & 0xffffff, c & 0xffffff, ratio, grade);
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
    toolbar_layout(hwnd, pic);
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
        HPEN pen = CreatePen(PS_SOLID, dp(pic, width), native_color(width == 3 ? viewer_theme.deep : viewer_theme.accent));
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
    const PpLang lang = pp_ui_lang();
    wchar_t w_buf[24], h_buf[24], size[64];
    swprintf(w_buf, ARRAYSIZE(w_buf), L"%ld", i->span.right - i->span.left);
    swprintf(h_buf, ARRAYSIZE(h_buf), L"%ld", i->span.bottom - i->span.top);
    tr_viewer_inspect_pill_size(lang, h_buf, w_buf, size, ARRAYSIZE(size));
    int gap = dp(pic, 12), w = measure_text(dc, pic->bar.strong, size) + 2 * gap, h = dp(pic, 30);
    int left = view_max(0, x.pos), top = view_max(area.top, y.pos);
    int right = view_min(area.right, x.pos + x.length), bottom = view_min(area.bottom, y.pos + y.length);
    wchar_t lvl[16], lim[16], sensitivity[64];
    swprintf(lvl, ARRAYSIZE(lvl), L"%d", pic->ruler_level);
    swprintf(lim, ARRAYSIZE(lim), L"%d", RULER_LEVELS);
    tr_viewer_inspect_sensitivity(lang, lvl, lim, sensitivity, ARRAYSIZE(sensitivity));
    int expanded = view_max(w, measure_text(dc, pic->bar.font, sensitivity) + 2 * gap);
    bool details = i->show_sensitivity && expanded + gap <= view_max(right - cx, cx - left) &&
                   h + dp(pic, 20) + gap <= view_max(bottom - cy, cy - top);
    if (details) {
        w = expanded;
        h += dp(pic, 20);
    }
    int bx = cx + gap + w <= right ? cx + gap : cx - gap - w;
    int by = cy + gap + h <= bottom ? cy + gap : cy - gap - h;
    if (bx >= left && by >= top && bx + w <= right && by + h <= bottom && cx >= left && cy >= top &&
        cx < right && cy < bottom) {
        RECT pill = {bx, by, bx + w, by + h};
        RECT inner = {bx + 1, by + 1, bx + w - 1, by + h - 1};
        int corner = dp(pic, 18), inner_radius = view_max(0, dp(pic, 9) - 1);
        BloodPaint ui = {0};
        bp_begin(&ui, pill, native_color(viewer_theme.tile_rim));
        bp_rect(&ui, inner, native_color(viewer_theme.floating), inner_radius);
        RECT line1 = {bx, by, bx + w, by + dp(pic, 30)};
        bp_text(&ui, line1, size, native_color(viewer_theme.tint),
                viewer_font_px(pic->bar.dpi, true), true, DT_CENTER);
        if (details) {
            RECT line2 = {bx, by + dp(pic, 20), bx + w, by + h};
            bp_text(&ui, line2, sensitivity, native_color(viewer_theme.secondary),
                    viewer_font_px(pic->bar.dpi, false), false, DT_CENTER);
        }
        HRGN clip = CreateRoundRectRgn(bx, by, bx + w + 1, by + h + 1, corner, corner);
        if (clip) {
            ExtSelectClipRgn(dc, clip, RGN_AND);
            DeleteObject(clip);
        }
        (void)bp_finish(&ui, dc);
    }
    RestoreDC(dc, saved);
}

typedef struct { const wchar_t *key, *action; } InspectHint;

// Measure whole key/action pairs. Keep the primary action and Esc on small
// windows instead of cutting a shortcut in half.
static void inspector_keys(BloodPaint *ui, HDC dc, RECT row, const Picture *pic,
                           const InspectHint *hints, int count) {
    int widths[4], keys[4], pad = dp(pic, 7), gap = dp(pic, 16), total = 0;
    for (int k = 0; k < count; ++k) {
        keys[k] = measure_text(dc, pic->bar.strong, hints[k].key) + 2 * pad;
        widths[k] = keys[k] + pad + measure_text(dc, pic->bar.font, hints[k].action);
        total += widths[k] + (k ? gap : 0);
    }
    int keep = count - 1;
    while (keep && total > row.right - row.left) total -= widths[--keep] + gap;
    int x = (row.left + row.right - total) / 2, mid = (row.top + row.bottom) / 2;
    int half = dp(pic, 11), radius = dp(pic, 6), inner_radius = view_max(0, radius - 1);
    int font_px = viewer_font_px(pic->bar.dpi, false), strong_px = viewer_font_px(pic->bar.dpi, true);
    for (int k = 0; k < count; ++k) {
        if (k >= keep && k != count - 1) continue;
        RECT key = {x, mid - half, x + keys[k], mid + half};
        RECT key_inner = {key.left + 1, key.top + 1, key.right - 1, key.bottom - 1};
        bp_rect(ui, key, native_color(viewer_theme.key_rim), radius);
        bp_rect(ui, key_inner, native_color(viewer_theme.key_top), inner_radius);
        bp_text(ui, key, hints[k].key, native_color(viewer_theme.key_text), strong_px, true, DT_CENTER);
        RECT action = {key.right + pad, row.top, view_min(row.right, x + widths[k] + gap), row.bottom};
        bp_text(ui, action, hints[k].action, native_color(viewer_theme.secondary), font_px, false, DT_LEFT);
        x += widths[k] + gap;
    }
}

static void paint_inspector(HDC dc, RECT r, const Picture *pic) {
    const PpLang lang = pp_ui_lang();
    const Inspector *i = &pic->inspect;
    const wchar_t *value = i->result;
    InspectHint hints[4];
    int count = 0;
    wchar_t label[192];
    switch (i->mode) {
    case SCAN_QR:
        value = qr.value ? qr.value : qr.busy ? tr_viewer_inspect_qr_reading(lang) :
                qr.result && qr.result->count < 0 ? tr_viewer_inspect_qr_unavailable(lang) :
                tr_viewer_inspect_qr_none(lang);
        if (qr.value) {
            wchar_t idx_buf[16], tot_buf[16];
            swprintf(idx_buf, ARRAYSIZE(idx_buf), L"%d", qr.index + 1);
            swprintf(tot_buf, ARRAYSIZE(tot_buf), L"%d", qr.result->count);
            tr_viewer_inspect_qr_copy_of(lang, idx_buf, tot_buf, label, ARRAYSIZE(label));
            hints[count++] = (InspectHint){tr_viewer_key_click(lang), label};
            if (qr.result->count > 1) hints[count++] = (InspectHint){L"Q", tr_viewer_inspect_qr_next(lang)};
        }
        break;
    case RULER: {
        wchar_t lvl[16], lim[16], sens[64];
        swprintf(lvl, ARRAYSIZE(lvl), L"%d", pic->ruler_level);
        swprintf(lim, ARRAYSIZE(lim), L"%d", RULER_LEVELS);
        tr_viewer_inspect_sensitivity(lang, lvl, lim, sens, ARRAYSIZE(sens));
        swprintf(label, ARRAYSIZE(label), L"%ls    %ls",
                 i->valid ? i->result : tr_viewer_inspect_ruler_prompt(lang), sens);
        value = label;
        hints[count++] = (InspectHint){tr_viewer_key_click(lang),
                                       i->locked ? tr_viewer_inspect_unlock(lang) : tr_viewer_inspect_lock(lang)};
        hints[count++] = (InspectHint){tr_viewer_key_shift_wheel(lang), tr_viewer_inspect_adjust(lang)};
        hints[count++] = (InspectHint){L"Ctrl+C", tr_viewer_inspect_copy(lang)};
        break;
    }
    case PICK_MEAN:
        if (!i->valid) value = tr_viewer_inspect_average_color(lang);
        hints[count++] = (InspectHint){tr_viewer_key_drag(lang), tr_viewer_inspect_copy_area_average(lang)};
        break;
    case CONTRAST:
        if (!i->valid) value = tr_viewer_inspect_contrast_title(lang);
        hints[count++] = (InspectHint){tr_viewer_key_click(lang),
                                       i->locked ? tr_viewer_inspect_copy_contrast(lang) : tr_viewer_inspect_pick_first_color(lang)};
        break;
    default:
        value = i->mode == PICK_TEXT ? tr_viewer_inspect_text_color_near(lang) : tr_viewer_inspect_pixel_color(lang);
        hints[count++] = (InspectHint){tr_viewer_key_click(lang), tr_viewer_inspect_copy(lang)};
        hints[count++] = (InspectHint){tr_viewer_key_right_click(lang), tr_viewer_inspect_eyedropper_options(lang)};
    }
    hints[count++] = (InspectHint){L"Esc", tr_viewer_inspect_exit(lang)};
    BloodPaint ui = {0};
    bp_begin(&ui, r, native_color(viewer_theme.card));
    RECT inner = r;
    InflateRect(&inner, -dp(pic, 12), -dp(pic, 13));
    RECT title = inner;
    title.bottom = inner.top = (inner.top + inner.bottom) / 2;
    bp_text(&ui, title, value, native_color(viewer_theme.tint),
            viewer_font_px(pic->bar.dpi, true), true, DT_CENTER);
    inspector_keys(&ui, dc, inner, pic, hints, count);
    (void)bp_finish(&ui, dc);
}
