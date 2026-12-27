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
    int count, first, wheel;
    DetailRow rows[4 + ARRAYSIZE(detail_fields)];
} details;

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

static void load_details(HWND hwnd, const Picture *pic) {
    const PpLang lang = pp_ui_lang();
    details.first = details.wheel = details.count = 0;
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
    clamp_pan(pic, image_area(hwnd, pic));
    viewer_redraw(hwnd, pic, NULL);
}

static int details_page(const Picture *pic, RECT box) {
    return view_max(1, (box.bottom - box.top - dp(pic, 46)) / dp(pic, 52));
}

static void scroll_details(HWND hwnd, Picture *pic, int delta) {
    RECT box = details_box(hwnd, pic);
    details.wheel += delta;
    int steps = details.wheel / WHEEL_DELTA;
    details.wheel %= WHEEL_DELTA;
    int limit = view_max(0, details.count - details_page(pic, box));
    int first = view_max(0, view_min(limit, details.first - steps * 2));
    if (first != details.first) {
        details.first = first;
        viewer_redraw(hwnd, pic, &box);
    }
}

static int details_hit(HWND hwnd, const Picture *pic, POINT point) {
    if (!pic->details_open || pic->pin.active) return DETAILS_NONE;
    RECT box = details_box(hwnd, pic);
    if (!PtInRect(&box, point)) return DETAILS_NONE;
    int y = point.y - box.top - dp(pic, 46);
    if (y < 0) return point.x >= box.right - dp(pic, 46) ? DETAILS_CLOSE : DETAILS_NONE;
    int row = y / dp(pic, 52);
    return row < details_page(pic, box) && details.first + row < details.count
        ? details.first + row : DETAILS_NONE;
}

static void paint_details(HWND hwnd, HDC dc, const Picture *pic) {
    RECT box = details_box(hwnd, pic);
    if (IsRectEmpty(&box) || !RectVisible(dc, &box)) return;
    const NativePalette *p = &viewer_theme;
    COLORREF rim = native_color(p->rim), text = native_color(p->text);
    int pad = dp(pic, 16), head = dp(pic, 46), step = dp(pic, 52);
    int font = viewer_font_px(pic->bar.dpi, false), strong = viewer_font_px(pic->bar.dpi, true);
    const PpLang lang = pp_ui_lang();
    BloodPaint ui;
    bp_begin(&ui, box, native_color(p->floating));
    bp_rect(&ui, (RECT){box.left, box.top, box.left + 1, box.bottom}, rim, 0);
    int y = box.top + head;
    bp_text(&ui, (RECT){box.left + pad, box.top, box.right - head, y},
            tr_viewer_details_title(lang), text, strong, true, DT_LEFT);
    paint_mask(&ui, icon_close_fill, box.right - head/2, box.top + head/2, dp(pic, 18), native_color(p->secondary));
    bp_rect(&ui, (RECT){box.left, y - 1, box.right, y}, rim, 0);
    int page = details_page(pic, box);
    for (int i = details.first; i < view_min(details.count, details.first + page); ++i, y += step) {
        DetailRow *row = &details.rows[i];
        RECT label = {box.left + pad, y + dp(pic, 5), box.right - pad, y + dp(pic, 25)};
        RECT value = {label.left, label.bottom, label.right, y + dp(pic, 46)};
        bp_text(&ui, label, row->label, native_color(p->muted), font, false, DT_LEFT);
        bp_text(&ui, value, row->value, text, strong, true, DT_LEFT);
    }
    if (details.busy || details.count <= 4) {
        bp_text(&ui, (RECT){box.left + pad, y, box.right - pad, y + head},
            details.busy ? tr_viewer_details_loading(lang) : tr_viewer_details_empty(lang),
            native_color(p->muted), font, false, DT_LEFT);
    }
    if (details.count > page) {
        int track = box.bottom - box.top - head;
        int thumb = view_max(dp(pic, 12), MulDiv(track, page, details.count));
        int top = box.top + head + MulDiv(track - thumb, details.first, details.count - page);
        bp_rect(&ui, (RECT){box.right - dp(pic, 6), top, box.right - dp(pic, 3), top + thumb},
                native_color(p->muted), dp(pic, 2));
    }
    bp_finish(&ui, dc);
}
