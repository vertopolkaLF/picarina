#pragma once

// The transparent parts of this selector show the live desktop. The pointer
// stays in physical window coordinates. Only the selected source pixel is
// transformed, so the card can follow the mouse over a stationary grid.
enum { PICKER_START = WM_APP + 92, PICKER_TIMER = 3, PICKER_CELLS = 51, PICKER_LEVELS = 4,
       PICKER_ZOOM_MS = 96, PICKER_TEXT_RADIUS = 8 };

// Use the same half-open cells for painting, hit testing and keyboard moves,
// including intermediate frames where the width is not a multiple of 51.
static int picker_edge(int index, int side) {
    return (index*side + PICKER_CELLS-1) / PICKER_CELLS;
}

static int picker_index(int offset, int side) {
    return offset*PICKER_CELLS / side;
}

static POINT picker_pixel(const Screenshot *s) {
    const ShotPicker *p = &s->picker;
    if (!p->level) return s->pointer;
    int side = p->grid.right - p->grid.left;
    return (POINT){p->origin.x + picker_index(s->pointer.x - p->grid.left, side),
                   p->origin.y + picker_index(s->pointer.y - p->grid.top, side)};
}

static RECT picker_card_bounds(POINT at, RECT monitor, int u) {
    int w = 15*u, h = 6*u, gap = 3*u;
    int x = at.x + gap, y = at.y + gap;
    if (x + w + u > monitor.right) x = at.x - gap - w;
    if (y + h + u > monitor.bottom) y = at.y - gap - h;
    x = shot_clamp(x, monitor.left, monitor.right - w);
    y = shot_clamp(y, monitor.top, monitor.bottom - h);
    return (RECT){x, y, x+w, y+h};
}

static bool picker_card(Screenshot *s, uint32_t rgb) {
    ShotPanel *card = &s->picker.card;
    const ShotStyle *ui = &s->ui;
    const NativePalette *pal = &ui->palette;
    int u = ui->unit;
    if (!card->w) *card = (ShotPanel){.w=15*u, .h=6*u, .pad=2*u};
    if (!shot_prepare_card(card, ui)) return false;
    if (card->stamp == rgb+1) return true;
    wchar_t value[8];
    swprintf(value, ARRAYSIZE(value), L"#%06X", (unsigned)rgb);
    int a = card->pad;
    RECT chip = {a+u, a+u, a+5*u, a+5*u};
    RECT label = {a+11*u/2, a, a+card->w-u/2, a+card->h};
    BloodPaint paint;
    shot_ui_begin(&paint, NULL, ui, card, a, a);
    bp_rect(&paint, chip, native_color(native_mix(rgb, pal->text, .32f)), u);
    InflateRect(&chip, -1, -1);
    bp_rect(&paint, chip, native_color(rgb), u-1);
    shot_text(&paint, ui->title, label, value, pal->text, DT_CENTER);
    if (!shot_ui_end(&paint, card->image.dc, ui)) {
        // Preserve the readout even when the offscreen renderer is unavailable.
        HDC dc = card->image.dc;
        int saved = SaveDC(dc);
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        SetDCPenColor(dc, native_color(native_mix(rgb, pal->text, .32f)));
        SetDCBrushColor(dc, native_color(rgb));
        RoundRect(dc, chip.left, chip.top, chip.right, chip.bottom, 2*u, 2*u);
        SelectObject(dc, ui->title);
        SetTextColor(dc, native_color(pal->text));
        SetBkMode(dc, TRANSPARENT);
        InflateRect(&label, 0, -3*u/2);
        SetDCBrushColor(dc, native_color(pal->floating));
        FillRect(dc, &label, GetStockObject(DC_BRUSH));
        DrawTextW(dc, value, -1, &label, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        RestoreDC(dc, saved);
    }
    GdiFlush();
    // GDI text and fills can clear the high byte of an opaque DIB.
    for (int y = a+u; y < a+5*u; ++y) {
        uint32_t *row = card->image.pixels + y*(card->w+2*a);
        for (int x = a+u; x < a+card->w-u/2; ++x) row[x] |= 0xff000000u;
    }
    card->stamp = rgb+1;
    return true;
}

// On the edge of a monitor shift the grid and the source together. The
// original pixel must still be underneath the pointer at every zoom level.
static bool picker_grid(Screenshot *s, RECT monitor, ULONGLONG now) {
    ShotPicker *p = &s->picker;
    int u = s->ui.unit, pad = u/2;
    float t = native_clamp((float)(now-p->zoom_start) / PICKER_ZOOM_MS);
    float ease = 1 - (1-t)*(1-t)*(1-t);
    int side = (int)(p->from_side + (p->target_side-p->from_side)*ease + .5f);
    int x = shot_clamp(p->focus.x - side/2, monitor.left, monitor.right-side);
    int y = shot_clamp(p->focus.y - side/2, monitor.top, monitor.bottom-side);
    p->grid = (RECT){x, y, x+side, y+side};
    p->origin = (POINT){p->focus.x - picker_index(p->focus.x-x, side),
                        p->focus.y - picker_index(p->focus.y-y, side)};

    ShotPanel *lens = &p->lens;
    shot_release_surface(&lens->image);
    *lens = (ShotPanel){0};
    NativePalette pal = s->ui.palette;
    if (!shot_panel(lens, side+2*pad, side+2*pad, u, 2*u, pal.card, pal.deep, pal.rim, pal.accent, 0))
        return false;
    int stride = lens->w+2*lens->pad, start = pad+lens->pad;
    for (int i = 0; i < PICKER_CELLS; ++i) {
        const uint32_t *src = s->original.pixels + (size_t)(p->origin.y+i)*s->w + p->origin.x;
        int top = picker_edge(i, side), bottom = picker_edge(i+1, side);
        uint32_t *row = lens->image.pixels + (start+top)*stride + start;
        for (int j = 0; j < PICKER_CELLS; ++j) {
            uint32_t rgb = src[j] & 0xffffff;
            int light = 3*(rgb>>16) + 6*((rgb>>8)&255) + (rgb&255);
            int mid = PICKER_CELLS/2;
            int edge = abs(i-mid) > abs(j-mid) ? abs(i-mid) : abs(j-mid);
            float opacity = (.11f + .16f*native_clamp((mid-edge)/8.f)) * native_clamp((side-100)/155.f);
            uint32_t line = native_mix(rgb, light > 1280 ? pal.deep : pal.text, opacity);
            int left = picker_edge(j, side), right = picker_edge(j+1, side);
            for (int k = left; k < right; ++k) {
                row[k] = 0xff000000u | line;
                row[stride+k] = 0xff000000u | (k == left ? line : rgb);
            }
        }
        for (int k = 2; k < bottom-top; ++k) memcpy(row+k*stride, row+stride, side*sizeof(*row));
    }
    return true;
}

static void picker_border(Screenshot *s, RECT r, uint32_t color) {
    RECT bounds = {0,0,s->w,s->h}, clipped;
    if (!IntersectRect(&clipped, &bounds, &r)) return;
    for (int y = clipped.top; y < clipped.bottom; ++y) {
        uint32_t *row = s->frame.pixels + (size_t)y*s->w;
        if (y == r.top || y == r.bottom-1) {
            for (int x = clipped.left; x < clipped.right; ++x) row[x] = 0xff000000u | color;
        } else {
            if (r.left >= 0) row[r.left] = 0xff000000u | color;
            if (r.right <= s->w) row[r.right-1] = 0xff000000u | color;
        }
    }
}

static void picker_clear(Screenshot *s) {
    RECT r = s->picker.drawn;
    GdiFlush();
    for (int y = r.top; y < r.bottom; ++y)
        memset(s->frame.pixels + (size_t)y*s->w + r.left, 0, (r.right-r.left)*sizeof(uint32_t));
}

static bool picker_present(HWND hwnd, Screenshot *s, RECT next) {
    ShotPicker *p = &s->picker;
    RECT bounds = {0,0,s->w,s->h}, dirty;
    IntersectRect(&next, &next, &bounds);
    UnionRect(&dirty, &next, &p->drawn);
    SIZE size = {s->w,s->h};
    POINT zero = {0};
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UPDATELAYEREDWINDOWINFO info = {.cbSize=sizeof(info), .psize=&size, .hdcSrc=s->frame.dc,
        .pptSrc=&zero, .pblend=&blend, .dwFlags=ULW_ALPHA, .prcDirty=p->valid ? &dirty : NULL};
    GdiFlush();
    if (!UpdateLayeredWindowIndirect(hwnd, &info)) return false;
    p->drawn = next;
    return true;
}

static RECT picker_patch(const Screenshot *s, POINT at, int radius) {
    RECT box = {at.x-radius, at.y-radius, at.x+radius+1, at.y+radius+1};
    RECT bounds = {0,0,s->w,s->h};
    IntersectRect(&box, &box, &bounds);
    return box;
}

// Read one pixel while hovering, even over moving video. Keep the overlay
// recordable. Only flush the compositor when our own pixels could be sampled.
static bool picker_read(HWND hwnd, Screenshot *s, RECT box) {
    ShotPicker *p = &s->picker;
    POINT at = s->pointer;
    bool patch = box.right-box.left > 1 || box.bottom-box.top > 1;
    RECT overlap;
    if ((patch && IntersectRect(&overlap, &box, &p->drawn)) ||
        (p->valid && s->frame.pixels[(size_t)at.y*s->w+at.x])) {
        picker_clear(s);
        // Crossing the old swatch must not make it blink off for a frame.
        // Move the cached card clear of the sample before asking DWM to flush.
        RECT moved = {0};
        if (!patch && p->card.image.dc) {
            moved = picker_card_bounds(at, shot_monitor(s), s->ui.unit);
            shot_place(s->frame.dc, &p->card, moved.left, moved.top);
            InflateRect(&moved, p->card.pad, p->card.pad);
        }
        if (!picker_present(hwnd, s, moved)) return false;
        DwmFlush();
        p->badge = moved;
        p->previous = (RECT){0};
    } else if (IntersectRect(&overlap, &box, &p->previous)) {
        DwmFlush();
        p->previous = (RECT){0};
    }
    HDC dc = GetDC(NULL);
    if (!dc) return false;
    bool ok = shot_read_pixels(s, dc, box.left, box.top, box.right-box.left, box.bottom-box.top);
    ReleaseDC(NULL, dc);
    return ok;
}

static uint32_t picker_average(const Screenshot *s, RECT r) {
    uint64_t red = 0, green = 0, blue = 0;
    for (int y = r.top; y < r.bottom; ++y) {
        const uint32_t *row = s->original.pixels + (size_t)y*s->w;
        for (int x = r.left; x < r.right; ++x) {
            red += (row[x]>>16)&255;
            green += (row[x]>>8)&255;
            blue += row[x]&255;
        }
    }
    uint64_t n = (r.right-r.left)*(r.bottom-r.top);
    return (uint32_t)((red/n)<<16 | (green/n)<<8 | blue/n);
}

static bool picker_draw(HWND hwnd, Screenshot *s, bool force) {
    ShotPicker *p = &s->picker;
    POINT pixel = picker_pixel(s);
    p->updated = GetTickCount64();
    if (!p->level && !s->pressed && !picker_read(hwnd, s, picker_patch(s, pixel, 0))) return false;
    uint32_t rgb = s->original.pixels[(size_t)pixel.y*s->w+pixel.x] & 0xffffff;
    RECT area = s->dragging ? shot_selection(s) : (RECT){0};
    if (!IsRectEmpty(&area)) rgb = picker_average(s, area);
    if (!force && p->valid && p->sampled.x == s->pointer.x && p->sampled.y == s->pointer.y &&
        p->card.stamp == rgb+1 && !IsRectEmpty(&p->drawn)) return true;
    if (!picker_card(s, rgb)) return false;
    picker_clear(s);
    int u = s->ui.unit;
    RECT monitor = shot_monitor(s);
    RECT card = picker_card_bounds(s->pointer, monitor, u), next = card;
    InflateRect(&next, p->card.pad, p->card.pad);
    p->previous = p->badge;
    p->badge = next;
    if (p->level) {
        RECT box = p->grid;
        InflateRect(&box, u/2, u/2);
        shot_place(s->frame.dc, &p->lens, box.left, box.top);
        InflateRect(&box, p->lens.pad, p->lens.pad);
        UnionRect(&next, &next, &box);
        GdiFlush();
        int side = p->grid.right-p->grid.left;
        int x = pixel.x-p->origin.x, y = pixel.y-p->origin.y;
        RECT selected = {picker_edge(x, side), picker_edge(y, side),
                         picker_edge(x+1, side), picker_edge(y+1, side)};
        OffsetRect(&selected, p->grid.left, p->grid.top);
        picker_border(s, selected, 0xffffff);
        InflateRect(&selected, 1, 1);
        picker_border(s, selected, s->ui.palette.deep);
    } else if (!IsRectEmpty(&area)) {
        picker_border(s, area, s->ui.palette.accent);
        InflateRect(&area, 1, 1);
        picker_border(s, area, s->ui.palette.deep);
        UnionRect(&next, &next, &area);
    }
    if (s->help == SHOT_SHORTCUTS) {
        RECT help = shot_help(NULL, s, monitor, u);
        if (!IsRectEmpty(&help)) {
            shot_place(s->frame.dc, &s->ui.shortcuts, help.left, help.top);
            InflateRect(&help, 2*u, 2*u);
            UnionRect(&next, &next, &help);
        }
    }
    shot_place(s->frame.dc, &p->card, card.left, card.top);
    if (!picker_present(hwnd, s, next)) return false;
    p->valid = true;
    p->sampled = s->pointer;
    return true;
}

static void picker_fail(HWND hwnd, Screenshot *s) {
    if (s->closing) return;
    s->closing = true;
    shot_result.kind = PP_EV_SHOT_FAILED;
    DestroyWindow(hwnd);
}

static void picker_cursor(HWND hwnd, const ShotPicker *p) {
    if (GetForegroundWindow() == hwnd)
        SetCursor(LoadCursorW(NULL, p->level ? IDC_ARROW : IDC_CROSS));
}

static void picker_animate(HWND hwnd, Screenshot *s) {
    ShotPicker *p = &s->picker;
    if (p->level) {
        if (!picker_grid(s, shot_monitor(s), GetTickCount64())) { picker_fail(hwnd, s); return; }
        if (!PtInRect(&p->grid, s->pointer)) p->level = 0;
    }
    picker_cursor(hwnd, p);
    if (!picker_draw(hwnd, s, true)) picker_fail(hwnd, s);
}

static void picker_zoom(HWND hwnd, Screenshot *s, int level) {
    ShotPicker *p = &s->picker;
    level = shot_clamp(level, 0, PICKER_LEVELS);
    if (level == p->level || s->pressed) return;
    RECT m = shot_monitor(s);
    int limit = m.right-m.left < m.bottom-m.top ? m.right-m.left : m.bottom-m.top;
    if (limit < 3*PICKER_CELLS) return;
    p->from_side = p->grid.right-p->grid.left;
    if (!p->level) {
        // Leave room for both edge clamping and Shift+Tab at the outermost cell.
        RECT patch = picker_patch(s, s->pointer, PICKER_CELLS-1 + PICKER_TEXT_RADIUS);
        if (!picker_read(hwnd, s, patch)) { picker_fail(hwnd, s); return; }
        p->focus = s->pointer;
        p->from_side = 3*PICKER_CELLS;
        s->help = SHOT_QUIET;
    }
    int cell = MulDiv(s->ui.unit, 2+2*level, 10);
    p->target_side = shot_clamp(cell*PICKER_CELLS, 3*PICKER_CELLS, limit);
    p->zoom_start = GetTickCount64();
    p->level = level;
    picker_animate(hwnd, s);
}

static void picker_pick(HWND hwnd, Screenshot *s, bool text) {
    POINT pixel = picker_pixel(s);
    RECT r = picker_patch(s, pixel, text ? PICKER_TEXT_RADIUS : 0);
    if (text) {
        if (!s->picker.level && !s->dragging && !picker_read(hwnd, s, r)) {
            picker_fail(hwnd, s);
            return;
        }
        s->action = SHOT_TEXT_COLOR;
    }
    shot_finish(hwnd, s, &r);
}

static void picker_motion(HWND hwnd, Screenshot *s, POINT at, WPARAM keys) {
    ShotPicker *p = &s->picker;
    if (p->level && !PtInRect(&p->grid, at)) {
        if (s->pressed) return;
        p->level = 0;
        p->wheel = 0;
        picker_cursor(hwnd, p);
    }
    if (s->pressed && !p->level) {
        if (!s->dragging && abs(at.x-s->anchor.x) < 3 && abs(at.y-s->anchor.y) < 3) return;
        if (!s->dragging && !picker_read(hwnd, s, (RECT){0,0,s->w,s->h})) { picker_fail(hwnd, s); return; }
        if (s->dragging && (keys & MK_CONTROL)) {
            int dx = shot_clamp(at.x-s->pointer.x, -s->anchor.x, s->w-1-s->anchor.x);
            int dy = shot_clamp(at.y-s->pointer.y, -s->anchor.y, s->h-1-s->anchor.y);
            s->anchor.x += dx;
            s->anchor.y += dy;
            at = (POINT){s->pointer.x+dx, s->pointer.y+dy};
        }
        s->dragging = true;
        s->square = (keys & MK_SHIFT) != 0;
        s->help = SHOT_QUIET;
    }
    s->pointer = at;
}

// Even a successful SetCapture does not guarantee mouse moves over the
// transparent desktop. Sample the physical position on each display tick.
static void picker_sync_position(HWND hwnd, Screenshot *s) {
    POINT screen;
    if (!GetPhysicalCursorPos(&screen)) return;
    POINT at = shot_point(s, (POINT){screen.x-s->x, screen.y-s->y});
    if (s->pointer.x != at.x || s->pointer.y != at.y)
        picker_motion(hwnd, s, at, s->pressed ? picker_modifiers() : 0);
}

static bool picker_dispatch(HWND hwnd, Screenshot *s, UINT msg, WPARAM wp, LPARAM lp) {
    ShotPicker *p = &s->picker;
    POINT at = shot_point(s, (POINT){(short)LOWORD(lp), (short)HIWORD(lp)});
    switch (msg) {
    case PICKER_START:
        s->ui.shortcuts.h = 29*s->ui.unit;
        if (!picker_draw(hwnd, s, true) || !SetTimer(hwnd, PICKER_TIMER, 16, NULL) ||
            !picker_input_start(&p->input, hwnd, s->x, s->y)) {
            picker_fail(hwnd, s);
            return true;
        }
        ShowWindow(hwnd, SW_SHOW);
        if (!s->closing) SetForegroundWindow(hwnd);
        if (!s->closing && GetForegroundWindow() != hwnd)
            RegisterHotKey(hwnd, PICKER_START, MOD_NOREPEAT, VK_ESCAPE);
        return true;
    case WM_HOTKEY:
        if (wp == PICKER_START) shot_finish(hwnd, s, NULL);
        return true;
    case WM_PAINT:
        ValidateRect(hwnd, NULL);
        return true;
    case WM_SETCURSOR:
        picker_cursor(hwnd, p);
        return true;
    case PICKER_MOVED:
    case WM_TIMER:
        if (msg == PICKER_MOVED) {
            InterlockedExchange(&p->input.motion_pending, 0);
            if (GetTickCount64()-p->updated < 8) return true;
        } else if (wp != PICKER_TIMER) return true;
        picker_sync_position(hwnd, s);
        if (s->closing) return true;
        if (p->level && !s->pressed && p->grid.right-p->grid.left != p->target_side) {
            picker_animate(hwnd, s);
        } else if ((!p->level && !s->pressed) ||
            s->pointer.x != p->sampled.x || s->pointer.y != p->sampled.y) {
            if (!picker_draw(hwnd, s, false)) picker_fail(hwnd, s);
        }
        return true;
    case WM_MOUSEMOVE:
        picker_motion(hwnd, s, at, wp);
        if (!s->closing && GetTickCount64()-p->updated >= 8 && !picker_draw(hwnd, s, false))
            picker_fail(hwnd, s);
        return true;
    case WM_MOUSEWHEEL:
        if (!s->pressed) {
            POINT screen = {(short)LOWORD(lp), (short)HIWORD(lp)};
            at = shot_point(s, (POINT){screen.x-s->x, screen.y-s->y});
            picker_motion(hwnd, s, at, wp);
            p->wheel += GET_WHEEL_DELTA_WPARAM(wp);
            int steps = p->wheel / WHEEL_DELTA;
            p->wheel %= WHEEL_DELTA;
            if (steps) {
                p->temporary = false;
                picker_zoom(hwnd, s, p->level+steps);
            }
        }
        return true;
    case WM_LBUTTONDBLCLK:
    case WM_LBUTTONDOWN:
        if (!s->pressed) {
            s->pointer = at;
            if (p->level && !PtInRect(&p->grid, at)) p->level = 0;
            // Lock the value the user actually saw, even on a moving video.
            if ((at.x != p->sampled.x || at.y != p->sampled.y) && !picker_draw(hwnd, s, false)) {
                picker_fail(hwnd, s);
                return true;
            }
            s->anchor = at;
            s->pressed = true;
        }
        return true;
    case WM_LBUTTONUP:
        if (s->pressed) {
            picker_motion(hwnd, s, at, wp);
            if (s->closing) return true;
            RECT r = s->dragging ? shot_selection(s) : (RECT){0};
            if (!IsRectEmpty(&r)) shot_finish(hwnd, s, &r);
            else picker_pick(hwnd, s, (wp & MK_SHIFT) != 0);
        }
        return true;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (wp == 'Z' && p->temporary) {
            p->temporary = false;
            picker_zoom(hwnd, s, 0);
        }
        return true;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        if (wp == VK_ESCAPE || (msg == WM_SYSKEYDOWN && wp == VK_F4)) return false;
        if (s->pressed) return true;
        picker_sync_position(hwnd, s);
        int dx = (wp == VK_RIGHT || wp == 'D') - (wp == VK_LEFT || wp == 'A');
        int dy = (wp == VK_DOWN || wp == 'S') - (wp == VK_UP || wp == 'W');
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (dx || dy) {
            int step = shift ? 10 : 1;
            RECT r = p->level ? p->grid : (RECT){0,0,s->w,s->h};
            if (p->level) {
                POINT pixel = picker_pixel(s);
                int side = r.right-r.left;
                int col = shot_clamp(pixel.x-p->origin.x+dx*step, 0, PICKER_CELLS-1);
                int row = shot_clamp(pixel.y-p->origin.y+dy*step, 0, PICKER_CELLS-1);
                s->pointer.x = r.left + (picker_edge(col,side)+picker_edge(col+1,side))/2;
                s->pointer.y = r.top + (picker_edge(row,side)+picker_edge(row+1,side))/2;
                p->target_side = side;
            } else {
                s->pointer.x = shot_clamp(s->pointer.x+dx*step, r.left, r.right-1);
                s->pointer.y = shot_clamp(s->pointer.y+dy*step, r.top, r.bottom-1);
            }
            shot_sync_pointer(hwnd, s);
            picker_cursor(hwnd, p);
            if (!picker_draw(hwnd, s, true)) picker_fail(hwnd, s);
        } else if (!(lp & (1L << 30))) {
            if (wp == VK_TAB) {
                if ((p->sampled.x != s->pointer.x || p->sampled.y != s->pointer.y) &&
                    !picker_draw(hwnd, s, false)) picker_fail(hwnd, s);
                else picker_pick(hwnd, s, shift);
            } else if (wp == 'L' || (wp == 'Z' && !p->level)) {
                p->temporary = wp == 'Z';
                picker_zoom(hwnd, s, p->level ? 0 : PICKER_LEVELS);
            } else if (wp == VK_F1) {
                s->help = s->help == SHOT_SHORTCUTS ? SHOT_QUIET : SHOT_SHORTCUTS;
                if (!picker_draw(hwnd, s, true)) picker_fail(hwnd, s);
            } else if (wp == VK_SPACE || wp == VK_RETURN) {
                RECT r = wp == VK_SPACE ? shot_monitor(s) : (RECT){0,0,s->w,s->h};
                if (!picker_read(hwnd, s, r)) picker_fail(hwnd, s);
                else shot_finish(hwnd, s, &r);
            }
        }
        return true;
    }
    default: return false; // Share cancellation, deactivation and teardown.
    }
}
