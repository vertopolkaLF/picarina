#pragma once

static void shot_init_loupe(Screenshot *s) {
    const size_t side = SHOT_CELLS * SHOT_MAX_ZOOM;
    s->lens_pixels = malloc(side * side * sizeof(*s->lens_pixels));
    LOGBRUSH brush = {BS_SOLID, native_color(s->ui.palette.accent), 0};
    DWORD pattern[] = {2, 2};
    s->guides = ExtCreatePen(PS_COSMETIC | PS_USERSTYLE, 1, &brush, ARRAYSIZE(pattern), pattern);
}

static void shot_guides(HDC dc, const Screenshot *s) {
    if (!s->guides) return;
    HGDIOBJ old = SelectObject(dc, s->guides);
    // The system crosshair already marks the center.
    int x = s->pointer.x, y = s->pointer.y;
    if (x > 10) { MoveToEx(dc, 0, y, NULL); LineTo(dc, x - 10, y); }
    if (x + 10 < s->w) { MoveToEx(dc, x + 10, y, NULL); LineTo(dc, s->w, y); }
    if (y > 10) { MoveToEx(dc, x, 0, NULL); LineTo(dc, x, y - 10); }
    if (y + 10 < s->h) { MoveToEx(dc, x, y + 10, NULL); LineTo(dc, x, s->h); }
    SelectObject(dc, old);
}

// Place the readout and optional lens as one unit. When the lens is off,
// reserve neither its diameter nor the gap above the card.
static RECT shot_loupe_bounds(POINT p, RECT monitor, RECT help, RECT target, int u, int readout, int d) {
    int w = d > readout ? d : readout;
    int h = (d ? d + u : 0) + (IsRectEmpty(&target) ? 4 : 7)*u;
    if (w > monitor.right-monitor.left || h > monitor.bottom-monitor.top) return (RECT){0};
    RECT best = {0};
    int score = -1;
    for (int i = 0; i < 4; ++i) {
        int x = i & 1 ? p.x - 2*u - w : p.x + 2*u;
        int y = i & 2 ? p.y - 2*u - h : p.y + 2*u;
        RECT box = {x, y, x + w, y + h}, overlap;
        // Keep the whole control visible even when the cursor is in its center.
        if (IntersectRect(&overlap, &box, &target)) {
            int dy = i & 2 ? target.top-u-box.bottom : target.bottom+u-box.top;
            int dx = i & 1 ? target.left-u-box.right : target.right+u-box.left;
            if (abs(dy) <= 8*u && box.top+dy >= monitor.top && box.bottom+dy <= monitor.bottom)
                OffsetRect(&box, 0, dy);
            else if (abs(dx) <= 8*u && box.left+dx >= monitor.left && box.right+dx <= monitor.right)
                OffsetRect(&box, dx, 0);
        }
        // On narrow or heavily scaled displays one axis may need to overlap
        // the cursor, as long as the other axis still leaves room.
        if (box.left < monitor.left) OffsetRect(&box, monitor.left-box.left, 0);
        if (box.right > monitor.right) OffsetRect(&box, monitor.right-box.right, 0);
        if (box.top < monitor.top) OffsetRect(&box, 0, monitor.top-box.top);
        if (box.bottom > monitor.bottom) OffsetRect(&box, 0, monitor.bottom-box.bottom);
        RECT safe = box;
        InflateRect(&safe, u, u);
        if (PtInRect(&safe, p)) continue;
        bool clear = (p.x < safe.left || p.x >= safe.right) && (p.y < safe.top || p.y >= safe.bottom);
        int rank = (IntersectRect(&overlap, &box, &help) ? 0 : 2) +
                   (IntersectRect(&overlap, &box, &target) ? 0 : 1);
        rank = rank * 2 + clear;
        if (rank > score) { best = box; score = rank; }
        if (score == 7) break;
    }
    return best;
}

// The frozen frame is a top-down BGRX DIB. Sample it directly so the lens
// never magnifies the dimming, selection outline, or its own previous frame.
static void shot_loupe_pixels(const Screenshot *s, int scale) {
    int side = SHOT_CELLS * scale, mid = SHOT_CELLS / 2;
    for (int row = 0; row < SHOT_CELLS; ++row) {
        int y = s->pointer.y + row - mid;
        uint32_t *line = s->lens_pixels + row * scale * side;
        for (int col = 0; col < SHOT_CELLS; ++col) {
            int x = s->pointer.x + col - mid;
            uint32_t c = x >= 0 && x < s->w && y >= 0 && y < s->h
                ? s->original.pixels[y * s->w + x] & 0xffffffu : s->ui.palette.deep;
            if ((row == mid) != (col == mid)) {
                c = native_mix(c, s->ui.palette.accent, .32f);
            }
            uint32_t grid = c - ((c >> 3) & 0x1f1f1fu);
            for (int i = 0; i < scale; ++i) {
                line[col * scale + i] = grid;
                line[side + col * scale + i] = i ? c : grid;
            }
        }
        for (int i = 2; i < scale; ++i)
            memcpy(line + i * side, line + side, (size_t)side * sizeof(*line));
    }
}

typedef struct {
    wchar_t dims[48], coords[48];
    const wchar_t *kind;
    int inset, text_x, kind_width, width;
} ShotReadout;

// Measure the line we will actually draw. Long labels fall back to the
// dimensions alone, so they must not leave an empty slot in the card.
static ShotReadout shot_measure_readout(HDC dc, const Screenshot *s, RECT target) {
    const ShotStyle *ui = &s->ui;
    int u = ui->unit;
    ShotReadout out = {.inset = 3*u/2, .width = ui->coords.w};
    swprintf(out.coords, ARRAYSIZE(out.coords), L"X %ld    Y %ld", s->pointer.x+s->x, s->pointer.y+s->y);
    if (IsRectEmpty(&target)) return out;

    out.text_x = out.inset + (ui->tile.w ? ui->tile.w + 5*u/4 : 0);
    swprintf(out.dims, ARRAYSIZE(out.dims), L"%ld x %ld px", target.right-target.left, target.bottom-target.top);
    if (s->mode==1 && !s->dragging && s->original.pixels) {
        uint32_t color=s->original.pixels[(size_t)s->pointer.y*s->w+s->pointer.x];
        swprintf(out.dims,ARRAYSIZE(out.dims),L"#%06X", (unsigned)(color&0xffffff));
    }
    HGDIOBJ prev = SelectObject(dc, ui->title);
    const wchar_t *kind = shot_label(s);
    out.kind_width = shot_width(dc, kind);
    int text_width = shot_width(dc, out.dims);
    SelectObject(dc, ui->meta);
    // Reserve one extra unit for DirectWrite advances vs. integer GDI metrics.
    int combined = out.kind_width + 2*u + shot_width(dc, out.dims);
    if (out.text_x + combined + out.inset <= 24*u) {
        out.kind = kind;
        text_width = combined;
    }
    // Reserve the coordinate slots for the monitor, not the current pointer.
    // Crossing 999/1000 or moving over a narrow digit must not resize the card.
    int coord_width = shot_width(dc, L"X 0000    Y 0000");
    if (s->x < 0) coord_width += shot_width(dc, L"-");
    if (s->y < 0) coord_width += shot_width(dc, L"-");
    if (s->w >= 10000) coord_width += shot_width(dc, L"0");
    if (s->h >= 10000) coord_width += shot_width(dc, L"0");
    SelectObject(dc, prev);
    out.width = out.text_x + (text_width > coord_width ? text_width : coord_width) + out.inset;
    return out;
}

static void shot_draw_lens(HDC dc, Screenshot *s, RECT box, int scale) {
    int d = SHOT_CELLS * scale;
    int x = box.left + (box.right - box.left - d)/2, y = box.top;
    HRGN circle = CreateEllipticRgn(x, y, x + d, y + d);
    if (!circle) return;
    shot_loupe_pixels(s, scale);
    BITMAPINFO info = {0};
    info.bmiHeader = (BITMAPINFOHEADER){.biSize = sizeof(BITMAPINFOHEADER), .biWidth = d,
        .biHeight = -d, .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB};
    int saved = SaveDC(dc);
    ExtSelectClipRgn(dc, circle, RGN_AND);
    SetDIBitsToDevice(dc, x, y, d, d, 0, 0, 0, d, s->lens_pixels, &info, DIB_RGB_COLORS);
    HBRUSH brush = GetStockObject(DC_BRUSH);
    DeleteObject(circle);

    int start = (d - scale) / 2;
    RECT pixel = {x + start, y + start, x + start + scale, y + start + scale};
    SetDCBrushColor(dc, RGB(255, 255, 255));
    FrameRect(dc, &pixel, brush);
    InflateRect(&pixel, 1, 1);
    SetDCBrushColor(dc, native_color(s->ui.palette.deep));
    FrameRect(dc, &pixel, brush);
    RestoreDC(dc, saved);
    shot_lens_rim(dc, &s->ui, x, y, d);
}

static void shot_readout(HDC dc, Screenshot *s, RECT monitor, RECT help, RECT target, int u) {
    const ShotStyle *ui = &s->ui;
    const NativePalette *p = &ui->palette;
    ShotReadout info_text = shot_measure_readout(dc, s, target);
    int scale = s->hide_lens || !s->lens_pixels ? 0 : shot_zoom(monitor);
    RECT box = shot_loupe_bounds(s->pointer, monitor, help, target, u, info_text.width, SHOT_CELLS * scale);
    if (IsRectEmpty(&box)) return;
    if (scale) shot_draw_lens(dc, s, box, scale);
    bool selected = !IsRectEmpty(&target);
    ShotPanel *panel = selected ? &s->ui.readout : &s->ui.coords;
    int width = info_text.width;
    if (selected && panel->w != width) {
        ShotPanel resized = {0};
        if (!shot_panel(&resized, width, 7*u, p->radius*u/8.f, 2*u,
                        native_mix(p->card, p->accent, .034f), p->floating, p->rim, p->accent)) {
            shot_release_surface(&resized.image);
            return;
        }
        shot_release_surface(&panel->image);
        *panel = resized;
    }
    int left = box.left + (box.right - box.left - width)/2;
    int top = box.bottom - panel->h;
    BloodPaint paint;
    shot_ui_begin(&paint, dc, ui, panel, left, top);
    if (!selected) {
        shot_text(&paint, ui->meta, (RECT){left, top, left+width, box.bottom},
                  info_text.coords, p->secondary, DT_CENTER);
        shot_ui_end(&paint, dc, ui);
        return;
    }
    if (ui->tile.w)
        shot_ui_tile(&paint, ui, left + info_text.inset, top + (panel->h - ui->tile.h)/2);

    // Center two equally spaced baselines against the icon. The quarter-unit
    // adjustment accounts for the extra descent below the numeric text.
    int text_top = top + (panel->h - 4*u)/2 + u/4;
    RECT row = {left + info_text.text_x, text_top, left + width - info_text.inset + u/2, text_top + 2*u};
    RECT meta = row;
    OffsetRect(&meta, 0, 2*u);
    if (info_text.kind) {
        shot_text(&paint, ui->title, row, info_text.kind, p->text, DT_LEFT);
        row.left += info_text.kind_width + u;
        shot_text(&paint, ui->meta, row, info_text.dims, p->tint, DT_LEFT);
    } else {
        shot_text(&paint, ui->title, row, info_text.dims, p->text, DT_LEFT);
    }
    shot_text(&paint, ui->meta, meta, info_text.coords, p->secondary, DT_LEFT);
    shot_ui_end(&paint, dc, ui);
}
