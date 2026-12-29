// Included by viewer.c. Property handlers can touch disk, so ask for metadata
// only while the panel is open. Keep one request in flight per viewer.
#define WM_DETAILS_READY (WM_APP + 206)
enum { DETAILS_CLOSE = -2, DETAILS_NONE = -1 };

static const struct {
    const wchar_t *key;
    const wchar_t *(*label)(PpLang);
} detail_fields[] = {
    {L"System.Photo.DateTaken", tr_viewer_details_taken},
    {L"System.Photo.CameraManufacturer", tr_viewer_details_make},
    {L"System.Photo.CameraModel", tr_viewer_details_camera},
    {L"System.Photo.LensModel", tr_viewer_details_lens},
    {L"System.Photo.ExposureTime", tr_viewer_details_exposure},
    {L"System.Photo.FNumber", tr_viewer_details_aperture},
    {L"System.Photo.ISOSpeed", tr_viewer_details_iso},
    {L"System.Photo.FocalLength", tr_viewer_details_focal},
    {L"System.Photo.FlashText", tr_viewer_details_flash},
    {L"System.Photo.ExposureBias", tr_viewer_details_bias},
    {L"System.DateModified", tr_viewer_details_modified},
    {L"System.DateCreated", tr_viewer_details_created},
    {L"System.Image.BitDepth", tr_viewer_details_depth},
    {L"System.Image.HorizontalResolution", tr_viewer_details_resolution},
    {L"System.SoftwareUsed", tr_viewer_details_software},
    {L"System.Author", tr_viewer_details_author},
    {L"System.Copyright", tr_viewer_details_copyright},
    {L"System.Title", tr_viewer_details_subject},
    {L"System.Keywords", tr_viewer_details_tags},
    {L"System.ItemFolderPathDisplay", tr_viewer_details_folder},
};

typedef struct {
    const wchar_t *label;
    wchar_t value[512];
} DetailRow;

typedef struct {
    HWND hwnd;
    wchar_t *path;
    DetailRow rows[ARRAYSIZE(detail_fields)];
    int count;
} DetailsJob;

static struct {
    void *volatile delivery;
    bool busy;
    int count, first, wheel, hot;
    DetailRow rows[4 + ARRAYSIZE(detail_fields)];
} details = {.hot = DETAILS_NONE};

static DWORD WINAPI read_details(void *arg) {
    DetailsJob *job = arg;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IPropertyStore *store = NULL;
    if (SUCCEEDED(init) && SUCCEEDED(SHGetPropertyStoreFromParsingName(job->path, NULL,
            GPS_BESTEFFORT, &IID_IPropertyStore, (void **)&store))) {
        for (size_t i = 0; i < ARRAYSIZE(detail_fields); ++i) {
            PROPERTYKEY key;
            PROPVARIANT value = {0};
            DetailRow *row = &job->rows[job->count];
            if (SUCCEEDED(PSGetPropertyKeyFromName(detail_fields[i].key, &key)) &&
                SUCCEEDED(IPropertyStore_GetValue(store, &key, &value)) &&
                value.vt != VT_EMPTY && value.vt != VT_NULL &&
                SUCCEEDED(PSFormatForDisplay(&key, &value, PDFF_DEFAULT, row->value, ARRAYSIZE(row->value))) &&
                row->value[0]) {
                row->label = detail_fields[i].label(pp_ui_lang());
                ++job->count;
            }
            PropVariantClear(&value);
        }
        IPropertyStore_Release(store);
    }
    if (SUCCEEDED(init)) CoUninitialize();
    HWND hwnd = job->hwnd;
    InterlockedExchangePointer(&details.delivery, job);
    if (!PostMessageW(hwnd, WM_DETAILS_READY, 0, 0)) {
        job = InterlockedExchangePointer(&details.delivery, NULL);
        if (job) { free(job->path); free(job); }
    }
    return 0;
}

static void clear_details_hover(HWND hwnd, Picture *pic) {
    details.hot = DETAILS_NONE;
    ViewerTip *tip = &pic->tools.tip;
    if (tip->target == TOOL_COUNT) dismiss_tip(hwnd, tip);
    tip->detail = NULL;
}

static void load_details(HWND hwnd, Picture *pic) {
    const PpLang lang = pp_ui_lang();
    details.first = details.wheel = details.count = 0;
    clear_details_hover(hwnd, pic);
    const wchar_t *labels[] = {tr_viewer_details_filename(lang), tr_viewer_details_dimensions(lang),
                               tr_viewer_details_format(lang), tr_viewer_details_size(lang)};
    const wchar_t *values[] = {pic->title, pic->bar.dimensions, pic->bar.format, pic->bar.size};
    for (size_t i = 0; i < ARRAYSIZE(values); ++i) {
        if (!values[i] || !*values[i]) continue;
        DetailRow *row = &details.rows[details.count++];
        row->label = labels[i];
        wcsncpy_s(row->value, ARRAYSIZE(row->value), values[i], _TRUNCATE);
    }
    if (details.busy || !pic->path) return;
    DetailsJob *job = calloc(1, sizeof(*job));
    if (!job) return;
    job->hwnd = hwnd;
    job->path = _wcsdup(pic->path);
    HANDLE worker = job->path ? CreateThread(NULL, 0, read_details, job, 0, NULL) : NULL;
    if (worker) {
        details.busy = true;
        CloseHandle(worker);
    } else {
        free(job->path);
        free(job);
    }
}

static RECT details_box(HWND hwnd, const Picture *pic) {
    RECT box = viewer_canvas(hwnd, pic);
    box.left = image_area(hwnd, pic).right;
    return box;
}

static void finish_details(HWND hwnd, Picture *pic) {
    DetailsJob *job = InterlockedExchangePointer(&details.delivery, NULL);
    if (!job) return;
    details.busy = false;
    if (pic->details_open) {
        if (!pic->path || wcscmp(job->path, pic->path)) {
            load_details(hwnd, pic);
        } else {
            memcpy(details.rows + details.count, job->rows, job->count * sizeof(DetailRow));
            details.count += job->count;
        }
        RECT box = details_box(hwnd, pic);
        viewer_redraw(hwnd, pic, &box);
    }
    free(job->path);
    free(job);
}

static void toggle_details(HWND hwnd, Picture *pic) {
    if (!pic->pixels || pic->pin.active) return;
    pic->details_open = !pic->details_open;
    if (pic->details_open) load_details(hwnd, pic);
    else clear_details_hover(hwnd, pic);
    clamp_pan(pic, image_area(hwnd, pic));
    viewer_redraw(hwnd, pic, NULL);
}

// Very short clients have only one row of space between toolbar and strip.
// Put the close button alongside that row instead of hiding the value.
static bool details_compact(const Picture *pic, RECT box) {
    return box.bottom - box.top < dp(pic, 136);
}

static RECT details_card(const Picture *pic, RECT box) {
    if (details_compact(pic, box))
        return (RECT){box.left + dp(pic, 6), box.top + dp(pic, 4),
                      box.right - dp(pic, 50), box.bottom - dp(pic, 4)};
    int inset = dp(pic, 12);
    RECT card = {box.left + inset, box.top + dp(pic, 58),
                 box.right - inset, box.bottom - inset};
    if (card.right < card.left) card.right = card.left;
    if (card.bottom < card.top) card.bottom = card.top;
    return card;
}

static RECT details_close_box(const Picture *pic, RECT box) {
    int inset = dp(pic, 12), size = dp(pic, 34);
    int top = box.top + dp(pic, 10);
    RECT close = {view_max(box.left, box.right - inset - size), top,
                  view_max(box.left, box.right - inset), view_min(box.bottom, top + size)};
    return close;
}

static int details_step(const Picture *pic, RECT card) {
    return view_min(dp(pic, 56), view_max(1, card.bottom - card.top - 2 * dp(pic, 4)));
}

static int details_page(const Picture *pic, RECT box) {
    RECT card = details_card(pic, box);
    int height = card.bottom - card.top - 2 * dp(pic, 4);
    return height > 0 && card.right > card.left ? height / details_step(pic, card) : 0;
}

static void scroll_details(HWND hwnd, Picture *pic, int delta) {
    RECT box = details_box(hwnd, pic);
    details.wheel += delta;
    int steps = details.wheel / WHEEL_DELTA;
    details.wheel %= WHEEL_DELTA;
    int page = details_page(pic, box);
    int limit = view_max(0, details.count - view_max(1, page));
    int first = view_max(0, view_min(limit, details.first - steps * (page > 1 ? 2 : 1)));
    if (!delta || first != details.first) clear_details_hover(hwnd, pic);
    if (first != details.first) {
        details.first = first;
        viewer_redraw(hwnd, pic, &box);
    }
}

static int details_hit(HWND hwnd, const Picture *pic, POINT point) {
    if (!pic->details_open || pic->pin.active) return DETAILS_NONE;
    RECT box = details_box(hwnd, pic), close = details_close_box(pic, box);
    if (!PtInRect(&box, point)) return DETAILS_NONE;
    if (PtInRect(&close, point)) return DETAILS_CLOSE;
    RECT card = details_card(pic, box);
    int step = details_step(pic, card);
    card.top += dp(pic, 4);
    card.bottom -= dp(pic, 4);
    if (!PtInRect(&card, point)) return DETAILS_NONE;
    int row = (point.y - card.top) / step;
    return row < details_page(pic, box) && details.first + row < details.count
        ? details.first + row : DETAILS_NONE;
}

static RECT details_text_box(const Picture *pic, RECT card, int page, bool show_copy) {
    card.left += dp(pic, 14);
    card.right -= dp(pic, details.count > page ? 20 : 14);
    if (show_copy) card.right -= dp(pic, 22);
    return card;
}

static void details_hover(HWND hwnd, Picture *pic, POINT point) {
    int hot = details_hit(hwnd, pic, point);
    if (hot == details.hot) return;
    clear_details_hover(hwnd, pic);
    details.hot = hot;
    RECT box = details_box(hwnd, pic);
    if (hot >= 0) {
        // A long path can be read without replacing the clipboard. Use a
        // single transient tip and retire it before reusing the row storage.
        RECT card = details_card(pic, box);
        int step = details_step(pic, card);
        RECT text = details_text_box(pic, card, details_page(pic, box), true);
        DetailRow *row = &details.rows[hot];
        if (measure_text(NULL, pic->bar.strong, row->value) > text.right - text.left) {
            int top = card.top + dp(pic, 4) + (hot - details.first) * step;
            pic->tools.tip.detail_box = (RECT){card.left, top, card.right, top + step};
            pic->tools.tip.detail = row->value;
        }
    }
    viewer_redraw(hwnd, pic, &box);
}

static void paint_details(HWND hwnd, HDC dc, const Picture *pic) {
    RECT box = details_box(hwnd, pic);
    if (IsRectEmpty(&box) || !RectVisible(dc, &box)) return;
    const NativePalette *p = &viewer_theme;
    int font = dp(pic, 12), strong = viewer_font_px(pic->bar.dpi, true);
    const PpLang lang = pp_ui_lang();
    BloodPaint ui;
    bp_begin(&ui, box, native_color(p->card));
    bp_rect(&ui, (RECT){box.left, box.top, box.left + 1, box.bottom}, native_color(p->border), 0);

    RECT close = details_close_box(pic, box);
    int header_mid = box.top + dp(pic, 27);
    int icon_x = box.left + dp(pic, 29);
    if (!details_compact(pic, box) && icon_x + dp(pic, 16) < close.left) {
        int half = dp(pic, 16);
        RECT tile = {icon_x - half, header_mid - half, icon_x + half, header_mid + half};
        native_panel(&ui, tile, p->tile_top, p->tile_bottom, p->tile_rim, dp(pic, 9));
        paint_mask(&ui, icon_information_fill, icon_x, header_mid, dp(pic, 18), native_color(p->glyph));
        RECT title = {box.left + dp(pic, 55), box.top, close.left - dp(pic, 4),
                      view_min(box.bottom, box.top + dp(pic, 54))};
        int size = box.right - box.left < dp(pic, 248) ? strong : dp(pic, 15);
        bp_text(&ui, title, tr_viewer_details_title(lang), native_color(p->text), size, true, DT_LEFT);
    }
    if (!IsRectEmpty(&close)) {
        bp_button(&ui, close, BP_NEUTRAL, details.hot == DETAILS_CLOSE ? BP_HOT : BP_IDLE);
        if (close.right - close.left >= dp(pic, 18) && close.bottom - close.top >= dp(pic, 18))
            paint_mask(&ui, icon_close_fill, (close.left + close.right) / 2,
                       (close.top + close.bottom) / 2, dp(pic, 16),
                       native_color(details.hot == DETAILS_CLOSE ? p->text : p->secondary));
    }

    RECT card = details_card(pic, box);
    int page = details_page(pic, box), step = details_step(pic, card);
    if (!IsRectEmpty(&card)) {
        // Fit whole rows. A tall monitor shouldn't leave half an empty card
        // below the last property, or a dead strip below the scrollbar.
        int rows = view_min(page, details.count);
        int end = card.top + 2 * dp(pic, 4) + rows * step;
        if (details.busy || details.count <= 4) end += dp(pic, 40);
        card.bottom = view_min(card.bottom, end);
        bp_card(&ui, card, dp(pic, 12));
        int y = card.top + dp(pic, 4);
        int content_bottom = card.bottom - dp(pic, 4);
        RECT text = details_text_box(pic, card, page, false);
        for (int i = details.first; i < view_min(details.count, details.first + page); ++i, y += step) {
            int bottom = view_min(y + step, content_bottom);
            if (bottom <= y) break;
            RECT row = {card.left + dp(pic, 4), y, card.right - dp(pic, 4), bottom};
            int right = text.right;
            if (details.hot == i) {
                bp_rect(&ui, row, native_color(p->hover), dp(pic, 8));
                paint_mask(&ui, icon_copy_fill, right - dp(pic, 8), (y + bottom) / 2, dp(pic, 16), native_color(p->secondary));
                right = details_text_box(pic, card, page, true).right;
            }
            if (i > details.first && text.right > text.left)
                bp_rect(&ui, (RECT){text.left, y, text.right, y + 1}, native_color(p->divider), 0);
            int center = (y + bottom) / 2;
            RECT label = {text.left, view_max(y, center - dp(pic, 18)), right, center};
            RECT value = {text.left, center, right, view_min(bottom, center + dp(pic, 18))};
            bp_label(&ui, label, details.rows[i].label, native_color(p->muted), font, BP_REGULAR | DT_LEFT);
            bp_text(&ui, value, details.rows[i].value, native_color(p->text), strong, true, DT_LEFT);
        }
        if ((details.busy || details.count <= 4) && content_bottom - y >= dp(pic, 22)) {
            RECT message = {text.left, y, text.right, view_min(content_bottom, y + dp(pic, 40))};
            bp_text(&ui, message, details.busy ? tr_viewer_details_loading(lang) : tr_viewer_details_empty(lang),
                    native_color(p->muted), font, false, DT_LEFT);
        }
        if (page > 0 && details.count > page) {
            int track = content_bottom - (card.top + dp(pic, 4));
            int thumb = view_min(track, view_max(dp(pic, 16), MulDiv(track, page, details.count)));
            int top = card.top + dp(pic, 4) + MulDiv(track - thumb, details.first, details.count - page);
            RECT bar = {card.right - dp(pic, 8), top, card.right - dp(pic, 5), top + thumb};
            bp_rect(&ui, bar, native_color(p->muted), dp(pic, 2));
        }
    }
    bp_finish(&ui, dc);
}
