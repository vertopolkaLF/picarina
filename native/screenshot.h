#pragma once
#include "screenshot_targets.h"
#include "blood_paint.h"

// Owned by the UI thread. Its regular message pump drives selection,
// so the converter and tray keep processing events while a drag is in progress.
typedef struct {
    HDC dc;
    HBITMAP bitmap;
    uint32_t *pixels;
} ShotSurface;

#include "screenshot_style.h"
#include "screenshot_markup.h"
#include "screenshot_picker_input.h"

// Only the tray opts in. Keep reusable UI assets separate from the two
// desktop DIBs and the lens samples, which always die with the selector.
static HWND shot_anchor;
static HWND shot_active;
static ShotStyle shot_style;

// Only the selector's controls need an offscreen surface. The first one
// can be created while priming the shortcut or on a cold capture.
bool pp_win_capture_active(void) { return shot_anchor || shot_active; }

typedef struct ShotTool ShotTool;

typedef enum { SHOT_QUIET, SHOT_HINT, SHOT_SHORTCUTS } ShotHelp;

typedef struct {
    PickerInput input;
    ShotPanel card, lens;
    RECT grid, drawn, previous, badge;
    POINT origin, focus, sampled;
    int level, wheel, from_side, target_side;
    bool valid, temporary;
    ULONGLONG updated, zoom_start;
} ShotPicker;

typedef struct {
    ShotSurface original, frame;
    HRGN dirty;
    PTP_WORK prefill;
    RECT prefill_selection;
    volatile LONG prefill_row;
    uint32_t *lens_pixels;
    HPEN guides;
    int x, y, w, h;
    POINT anchor, pointer;
    bool pressed, dragging, closing, whole;
    bool adjust, auto_detect, workflow, cursor, hide_lens, fixed, square, zoomed, precise;
    unsigned action, grip;
    const ShotTool *tool;
    int mode;
    RECT region, original_region;
    POINT zoom_anchor, precision_anchor;
    ShotWindows windows;
    ShotPath path, native;
    RECT pressed_rect;
    ShotProbe *probe;
    unsigned level;
    bool level_locked, probe_queued;
    ShotHelp help;
    unsigned dispatch_depth;
    bool style_ready, destroyed;
    ShotStyle ui;
    ShotMarkup mark;
    ShotPicker picker;
} Screenshot;

// Only the thumbnail crosses the UI event boundary. Never read the clipboard
// back for the notification, since another application may have changed it.
enum { SHOT_PREVIEW = 96 };
static struct {
    unsigned kind, width, height, pw, ph;
    uint8_t rgba[SHOT_PREVIEW * SHOT_PREVIEW * 4];
} shot_result;

static int64_t shot_poll(uint64_t *meta, uint8_t *buf, size_t cap) {
    size_t n = shot_result.pw * shot_result.ph * 4;
    if (n && (!buf || cap < n)) return -(int64_t)n;
    meta[0] = shot_result.kind;
    meta[1] = shot_result.width;
    meta[2] = shot_result.height;
    meta[3] = shot_result.pw;
    meta[4] = shot_result.ph;
    if (n) memcpy(buf, shot_result.rgba, n);
    memset(&shot_result, 0, sizeof(shot_result));
    return (int64_t)n;
}

static bool shot_surface(ShotSurface *s, HDC screen, int w, int h) {
    BITMAPINFO info = {0};
    info.bmiHeader = (BITMAPINFOHEADER){ .biSize = sizeof(BITMAPINFOHEADER), .biWidth = w,
        .biHeight = -h, .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB };
    s->dc = CreateCompatibleDC(screen);
    s->bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, (void **)&s->pixels, NULL, 0);
    return s->dc && s->bitmap && SelectObject(s->dc, s->bitmap);
}

static bool shot_read_pixels(Screenshot *s, HDC screen, int x, int y, int w, int h) {
    return BitBlt(s->original.dc, x, y, w, h, screen, s->x+x, s->y+y, SRCCOPY | CAPTUREBLT) && GdiFlush();
}

static bool shot_finish_prefill(Screenshot *s, const RECT *selection);

static void shot_free(Screenshot *s) {
    picker_input_stop(&s->picker.input);
    shot_finish_prefill(s, NULL);
    mark_release(&s->mark);
    if (s->probe) shot_probe_send(s->probe, NULL);
    shot_release_surface(&s->original);
    shot_release_surface(&s->frame);
    shot_release_surface(&s->picker.card.image);
    shot_release_surface(&s->picker.lens.image);
    if (s->dirty) DeleteObject(s->dirty);
    if (s->guides) DeleteObject(s->guides);
    free(s->lens_pixels);
    if (shot_anchor && s->style_ready && !shot_style.unit) {
        // F1 can be much larger than the regular hint at high DPI.
        shot_release_surface(&s->ui.shortcuts.image);
        s->ui.shortcuts.image = (ShotSurface){0};
        s->ui.shortcuts.stamp = 0;
        s->ui.shortcuts.w = s->ui.hint.w;
        s->ui.shortcuts.h = 45*s->ui.unit;
        shot_style = s->ui;
    } else shot_release_style(&s->ui);
    free(s);
}

static RECT shot_area(POINT a, POINT b, int w, int h) {
    RECT raw = { a.x < b.x ? a.x : b.x, a.y < b.y ? a.y : b.y,
                 a.x > b.x ? a.x : b.x, a.y > b.y ? a.y : b.y };
    RECT bounds = {0, 0, w, h}, area;
    IntersectRect(&area, &raw, &bounds);
    // The pointer cannot move past the last screen pixel. Allow an edge-to-edge
    // drag to include the bottom row and rightmost column.
    if (!IsRectEmpty(&area)) {
        if (area.right == w - 1) area.right = w;
        if (area.bottom == h - 1) area.bottom = h;
    }
    return area;
}

// Standard bottom-up CF_DIB. GDI's fourth byte is undefined on screen captures,
// so use opaque pixels even for apps that treat BI_RGB as BGRA.
static HGLOBAL shot_dib(const Screenshot *s, RECT area) {
    int w = area.right - area.left, h = area.bottom - area.top;
    if (w <= 0 || h <= 0 || area.left < 0 || area.top < 0 ||
        area.right > s->w || area.bottom > s->h) return NULL;
    size_t bytes = (size_t)w * h * 4;
    if (bytes > PP_MAX_CLIP_BYTES - sizeof(BITMAPINFOHEADER)) return NULL;
    HGLOBAL mem = GlobalAlloc(GHND, sizeof(BITMAPINFOHEADER) + bytes);
    if (!mem) return NULL;
    BITMAPINFOHEADER *header = GlobalLock(mem);
    if (!header) { GlobalFree(mem); return NULL; }
    *header = (BITMAPINFOHEADER){ .biSize = sizeof(*header), .biWidth = w, .biHeight = h,
        .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB, .biSizeImage = (DWORD)bytes };
    uint32_t *dst = (uint32_t *)(header + 1);
    for (int y = area.bottom - 1; y >= area.top; --y) {
        const uint32_t *src = s->original.pixels + y * s->w + area.left;
        for (int x = 0; x < w; ++x) *dst++ = src[x] | 0xff000000u;
    }
    GlobalUnlock(mem);
    return mem;
}

static void shot_preview(const Screenshot *s, RECT area) {
    unsigned w = area.right - area.left, h = area.bottom - area.top;
    unsigned side = w > h ? w : h;
    if (side < SHOT_PREVIEW) side = SHOT_PREVIEW;
    unsigned pw = (w * SHOT_PREVIEW + side - 1) / side;
    unsigned ph = (h * SHOT_PREVIEW + side - 1) / side;
    shot_result.width = w;
    shot_result.height = h;
    shot_result.pw = pw;
    shot_result.ph = ph;
    uint8_t *dst = shot_result.rgba;
    for (unsigned y = 0; y < ph; ++y) {
        unsigned row = (area.top + y * h / ph) * s->w + area.left;
        for (unsigned x = 0; x < pw; ++x) {
            uint32_t p = s->original.pixels[row + x * w / pw];
            *dst++ = (uint8_t)(p >> 16);
            *dst++ = (uint8_t)(p >> 8);
            *dst++ = (uint8_t)p;
            *dst++ = 255;
        }
    }
}

#include "screenshot_cards.h"

static void shot_copy(HWND owner, const Screenshot *s, RECT area) {
    shot_result.kind = PP_EV_SHOT_FAILED;
    HGLOBAL dib = shot_dib(s, area);
    if (!dib) return;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (OpenClipboard(owner)) {
            bool ok = EmptyClipboard() && SetClipboardData(CF_DIB, dib);
            CloseClipboard();
            if (ok) {
                shot_card_keep(s, area);
                shot_preview(s, area);
                shot_result.kind = PP_EV_SCREENSHOT;
                return; // Windows owns the DIB.
            }
            break;
        }
        Sleep(20);
    }
    GlobalFree(dib);
}

#include "screenshot_output.h"

static RECT shot_monitor(const Screenshot *s) {
    POINT pt = {s->pointer.x + s->x, s->pointer.y + s->y};
    MONITORINFO mi = { .cbSize = sizeof(mi) };
    if (!GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi)) return (RECT){0};
    OffsetRect(&mi.rcMonitor, -s->x, -s->y);
    return mi.rcMonitor;
}

static bool shot_monitor_fallback(const Screenshot *s) {
    return s->mode == 0 || (s->mode >= 5 && s->mode <= 8);
}

static bool shot_target_bounds(const Screenshot *s, RECT *r) {
    if (s->auto_detect) {
        if (!s->path.count) return false;
        *r = s->path.levels[s->whole ? 0 : s->level].rect;
    } else {
        POINT point = {s->x + s->pointer.x, s->y + s->pointer.y};
        RECT screen = {s->x, s->y, s->x + s->w, s->y + s->h};
        if (!shot_window_at(&s->windows, point, screen, r)) return false;
    }
    OffsetRect(r, -s->x, -s->y);
    return true;
}

static RECT shot_selection(const Screenshot *s) {
    if (s->fixed) return s->region;
    if (s->mark.active) return (RECT){0, 0, s->w, s->h};
    if (s->dragging) {
        POINT p = s->pointer;
        if (s->square) {
            int dx = p.x-s->anchor.x, dy = p.y-s->anchor.y;
            int side = abs(dx) < abs(dy) ? abs(dx) : abs(dy);
            p = (POINT){s->anchor.x+(dx < 0 ? -side : side), s->anchor.y+(dy < 0 ? -side : side)};
        }
        return shot_area(s->anchor, p, s->w, s->h);
    }
    if (s->pressed) return s->pressed_rect;
    RECT r;
    if (shot_target_bounds(s, &r)) return r;
    return shot_monitor_fallback(s) ? shot_monitor(s) : (RECT){0};
}

enum { SHOT_PROBE_TIMER = 1, SHOT_HINT_TIMER, SHOT_CELLS = 17, SHOT_MAX_ZOOM = 21 };

// Keep an odd number of pixels per cell so its center is unambiguous.
static int shot_zoom(RECT m) {
    int side = m.bottom - m.top;
    if (m.right - m.left < side) side = m.right - m.left;
    int scale = (side / 96) | 1;
    return scale < 5 ? 5 : scale > SHOT_MAX_ZOOM ? SHOT_MAX_ZOOM : scale;
}

// Do not repaint every monitor just to move a pair of one-pixel lines.
static void shot_dirty_pointer(HWND hwnd, const Screenshot *s, RECT monitor, int u) {
    int x = s->pointer.x, y = s->pointer.y;
    // Include the readout and the clearance around small targets.
    int pad = SHOT_CELLS * shot_zoom(monitor) + 21*u;
    if (pad < 36*u) pad = 36*u;
    RECT lens = {x-pad, y-pad, x+pad, y+pad};
    RECT row = {0, y, s->w, y+1}, column = {x, 0, x+1, s->h};
    InvalidateRect(hwnd, &lens, FALSE);
    InvalidateRect(hwnd, &row, FALSE);
    InvalidateRect(hwnd, &column, FALSE);
}

// The anchor stays fixed during a drag. Only two bands change between
// successive rectangles, including when the pointer crosses the anchor.
static void shot_dirty_drag(HWND hwnd, POINT from, POINT to, int width, int height) {
    RECT x = {from.x < to.x ? from.x : to.x, 0, from.x > to.x ? from.x : to.x, height};
    RECT y = {0, from.y < to.y ? from.y : to.y, width, from.y > to.y ? from.y : to.y};
    InflateRect(&x, 2, 0);
    InflateRect(&y, 0, 2);
    InvalidateRect(hwnd, &x, FALSE);
    InvalidateRect(hwnd, &y, FALSE);
}

static int shot_help_height(const Screenshot *s) {
    return s->help == SHOT_SHORTCUTS ? s->ui.shortcuts.h : s->help == SHOT_HINT ? s->ui.hint.h : 0;
}

static void shot_detect_target(HWND hwnd, Screenshot *s, POINT p) {
    POINT physical = {s->x + p.x, s->y + p.y};
    RECT screen = {s->x, s->y, s->x + s->w, s->y + s->h};
    ShotPath next = shot_native_path(&s->windows, physical, screen);
    // Keep a refined hit and the user's chosen level while inside that control.
    bool keep = s->path.count && next.window == s->native.window && next.count && next.count == s->native.count &&
        EqualRect(&s->native.levels[next.count - 1].rect, &next.levels[next.count - 1].rect) &&
        PtInRect(&s->path.levels[s->path.count - 1].rect, physical) &&
        s->path.window == next.window;
    s->native = next;
    if (!keep) {
        s->path = s->native;
        s->level = s->path.count ? s->path.count - 1 : 0;
        s->level_locked = false;
    }
    // Sample the latest position at most once per interval, even during
    // continuous mouse motion. A known leaf cannot reveal a deeper control.
    if (s->probe && s->native.count && !s->level_locked && !s->probe_queued &&
        !(keep && shot_leaf(s->path.levels[s->level].type)))
        s->probe_queued = SetTimer(hwnd, SHOT_PROBE_TIMER, 35, NULL) != 0;
}

static void shot_hover(HWND hwnd, Screenshot *s, POINT p) {
    RECT before = shot_selection(s), monitor = shot_monitor(s);
    bool same_monitor = PtInRect(&monitor, p);
    int u = s->ui.unit;
    int help_edge = monitor.top + shot_help_height(s) + 5*u;
    bool move_help = s->help != SHOT_QUIET && (p.y < help_edge) != (s->pointer.y < help_edge);
    POINT previous = s->pointer;
    if (same_monitor) shot_dirty_pointer(hwnd, s, monitor, u);
    s->pointer = p;
    if (s->pressed) {
        bool was_dragging = s->dragging;
        if (abs(p.x - s->anchor.x) >= 3 || abs(p.y - s->anchor.y) >= 3) s->dragging = true;
        if (s->dragging) s->help = SHOT_QUIET;
        if (s->dragging != was_dragging || !same_monitor || move_help) InvalidateRect(hwnd, NULL, FALSE);
        else {
            shot_dirty_pointer(hwnd, s, monitor, u);
            if (s->dragging) shot_dirty_drag(hwnd, previous, p, s->w, s->h);
        }
        return;
    }
    if (s->auto_detect) shot_detect_target(hwnd, s, p);
    RECT after = shot_selection(s);
    if (!same_monitor || move_help || !EqualRect(&before, &after)) InvalidateRect(hwnd, NULL, FALSE);
    else shot_dirty_pointer(hwnd, s, monitor, u);
}

static void shot_refine(HWND hwnd, Screenshot *s, LONG serial) {
    if (!s->probe || s->pressed || s->level_locked || s->mark.active) return;
    AcquireSRWLockShared(&s->probe->lock);
    ShotPath result = s->probe->reply;
    bool current = s->probe->serial == serial;
    ReleaseSRWLockShared(&s->probe->lock);
    if (!current || !result.count || result.window != s->path.window ||
        !PtInRect(&result.levels[result.count - 1].rect, s->native.point)) return;
    if ((result.point.x != s->native.point.x || result.point.y != s->native.point.y) &&
        !shot_leaf(result.levels[result.count - 1].type)) return;
    if (result.count == s->path.count && !memcmp(s->path.levels, result.levels, result.count * sizeof(ShotTarget))) return;
    s->path = result;
    s->level = result.count - 1;
    InvalidateRect(hwnd, NULL, FALSE);
}

static const wchar_t *shot_label(const Screenshot *s) {
    const PpLang lang = pp_ui_lang();
    if (s->dragging || s->fixed) return tr_capture_overlay_area(lang);
    RECT target;
    if (shot_monitor_fallback(s) && !shot_target_bounds(s, &target)) return tr_capture_overlay_monitor(lang);
    if (s->whole || !s->level) return tr_capture_overlay_window(lang);
    int type = s->path.levels[s->level].type;
    if (type == UIA_ButtonControlTypeId || type == UIA_SplitButtonControlTypeId) return tr_capture_overlay_button(lang);
    if (type == UIA_EditControlTypeId) return tr_capture_overlay_text_field(lang);
    if (type == UIA_TextControlTypeId) return tr_capture_overlay_text(lang);
    if (type == UIA_ImageControlTypeId) return tr_capture_overlay_image(lang);
    if (type == UIA_HyperlinkControlTypeId) return tr_capture_overlay_link(lang);
    if (type == UIA_TabItemControlTypeId) return tr_capture_overlay_tab(lang);
    if (type == UIA_ToolBarControlTypeId) return tr_capture_overlay_toolbar(lang);
    if (type == UIA_MenuItemControlTypeId) return tr_capture_overlay_menu_item(lang);
    if (type == UIA_ListItemControlTypeId || type == UIA_TreeItemControlTypeId) return tr_capture_overlay_item(lang);
    if (type == UIA_PaneControlTypeId || type == UIA_GroupControlTypeId) return tr_capture_overlay_panel(lang);
    return tr_capture_overlay_element(lang);
}

static int shot_width(HDC dc, const wchar_t *text) {
    SIZE size = {0};
    GetTextExtentPoint32W(dc, text, (int)wcslen(text), &size);
    return size.cx;
}

// The cached panel carries the antialiased edge and shadow. Render the
// interior and every control in a single offscreen Blood scene.
static void shot_ui_begin(BloodPaint *paint, HDC dc, const ShotStyle *style, const ShotPanel *panel, int x, int y) {
    if (dc) shot_place(dc, panel, x, y);
    const NativePalette *p = &style->palette;
    RECT box = {x, y, x + panel->w, y + panel->h};
    bp_begin(paint, box, native_color(p->floating));
    bp_add(paint, 3, box, native_color(native_mix(p->card, p->accent, .034f)), 0, p->floating, 0);
}

static bool shot_ui_submit(BloodPaint *paint, HDC dc, const ShotStyle *style, ShotPanel *fallback) {
    int saved = SaveDC(dc);
    RECT r = paint->bounds;
    int d = MulDiv(style->palette.radius, style->unit, 4);
    HRGN inside = CreateRoundRectRgn(r.left+1, r.top+1, r.right, r.bottom, d, d);
    if (inside) {
        ExtSelectClipRgn(dc, inside, RGN_AND);
        DeleteObject(inside);
    }
    bool ok = !paint->failed && paint->count && dc && bp_submit(paint, dc);
    if (!ok && !paint->failed && fallback) {
        shot_panel_fallback(paint, fallback, style);
        ok = true;
    }
    bp_clear(paint);
    RestoreDC(dc, saved);
    return ok;
}

static bool shot_ui_end(BloodPaint *paint, HDC dc, const ShotStyle *style) {
    return shot_ui_submit(paint, dc, style, NULL);
}

static void shot_ui_tile(BloodPaint *paint, const ShotStyle *style, int x, int y) {
    int side = style->tile.w, u = style->unit;
    int glyph = MulDiv(17, u, 8), inset = (side-glyph)/2;
    RECT box = {x, y, x+side, y+side};
    bp_rect(paint, box, native_color(style->palette.tile_rim), u);
    InflateRect(&box, -1, -1);
    bp_add(paint, 3, box, native_color(style->palette.tile_top), u, style->palette.tile_bottom, 0);
    bp_icon(paint, (RECT){x+inset, y+inset, x+inset+glyph, y+inset+glyph}, style->glyph, 48, native_color(style->palette.glyph));
}

static void shot_text(BloodPaint *paint, HFONT font, RECT r, const wchar_t *text, uint32_t color, UINT align) {
    LOGFONTW face = {0};
    GetObjectW(font, sizeof(face), &face);
    bp_text(paint, r, text, native_color(color), face.lfHeight ? abs(face.lfHeight) : 13,
            face.lfWeight >= FW_SEMIBOLD, (int)align);
}

static void shot_key(BloodPaint *paint, const ShotStyle *ui, const ShotPanel *cap, int x, int y, const wchar_t *key) {
    RECT r = {x, y, x+cap->w, y+cap->h};
    bp_rect(paint, r, native_color(ui->palette.key_rim), cap->h / 4);
    InflateRect(&r, -1, -1);
    bp_add(paint, 3, r, native_color(ui->palette.key_top), cap->h / 4, ui->palette.key_bottom, 0);
    bp_text(paint, r, key, native_color(ui->palette.key_text), MulDiv(23, cap->h, 48), true, DT_CENTER);
}

// Match Studio's SVGs with a consistent light colour for each group. The
// selected key is cobalt in every group, distinct even without the tint.
static uint32_t mark_hue(const NativePalette *p, int icon) {
    if (icon == MARK_DELETE) return 0xff8e87;
    if (icon == MARK_HIGHLIGHT) return 0xffd36b;
    if (icon >= MARK_UNDO) return p->secondary;
    if (icon >= MARK_HIGHLIGHT) return 0x6cdecb;
    if (icon >= MARK_TEXT) return 0xb69aff;
    return p->accent;
}

static void mark_keycap(BloodPaint *paint, const ShotStyle *ui, RECT r, const wchar_t *key, int icon, bool active) {
    uint32_t hue = mark_hue(&ui->palette, icon);
    shot_face(paint, r, SHOT_KEY, hue, active ? SHOT_ON : 0);
    int h = r.bottom - r.top;
    r.bottom -= MulDiv(h, 1, 16);
    bp_text(paint, r, key, native_color(active ? 0xffffff : ui->palette.key_text), MulDiv(23, h, 48), true, DT_CENTER);
}

static const wchar_t *shot_hint_title(const Screenshot *s) {
    const PpLang lang = s->ui.lang;
    if (s->fixed) return tr_capture_overlay_adjust_area(lang);
    // Keyboard overrides take precedence over the original tray command.
    switch (s->action) {
    case SHOT_EDIT: return tr_capture_overlay_capture_and_edit(lang);
    case SHOT_PIN: return tr_capture_overlay_pin_area(lang);
    case SHOT_OCR: return tr_capture_overlay_recognize_text(lang);
    case SHOT_QR: return tr_capture_overlay_scan_qr_code(lang);
    case SHOT_QUICK: return tr_tray_task_13(lang);
    case SHOT_SAVE: return tr_tray_task_14(lang);
    }
    switch (s->mode) {
    case 2: return tr_capture_overlay_scrolling_capture(lang);
    case 3: return tr_capture_overlay_record_screen(lang);
    case 4: return tr_capture_overlay_record_gif(lang);
    case 5: return tr_capture_overlay_capture_and_edit(lang);
    case 6: return tr_capture_overlay_recognize_text(lang);
    case 7: return tr_capture_overlay_scan_qr_code(lang);
    case 8: return tr_capture_overlay_pin_area(lang);
    }
    if (s->tool && s->tool->task == 13) return tr_tray_task_13(lang);
    if (s->tool && s->tool->task == 14) return tr_tray_task_14(lang);
    return tr_capture_overlay_capture_area(lang);
}

static unsigned shot_help_stamp(const Screenshot *s) {
    // Quick actions and Save both use mode zero but have different titles.
    return 1u + s->mode + (s->action << 4) + (s->fixed << 8) + (s->adjust << 9) + (s->auto_detect << 10) +
           (s->workflow << 11) + ((shot_pipe || s->tool) << 12) + ((unsigned)s->ui.lang << 13) +
           (s->tool ? s->tool->task << 16 : 0u) + ((s->mark.buttons != NULL) << 24) +
           ((unsigned)s->mark.active << 25);
}

static RECT shot_help(HDC dc, Screenshot *s, RECT m, int u) {
    const PpLang lang = s->ui.lang;
    if (s->help == SHOT_QUIET || s->dragging) return (RECT){0};
    typedef struct { const wchar_t *key, *action; } Shortcut;
    const Shortcut capture_keys[] = {
        {tr_capture_overlay_click(lang), s->auto_detect || shot_monitor_fallback(s) ? tr_capture_overlay_select_target(lang) : tr_capture_overlay_select_window(lang)}, {tr_capture_overlay_space(lang), tr_capture_overlay_this_monitor(lang)},
        {tr_capture_overlay_drag(lang), tr_capture_overlay_select_area(lang)}, {L"Enter", tr_capture_overlay_all_screens(lang)},
        {s->auto_detect ? tr_capture_overlay_wheel(lang) : NULL, tr_capture_overlay_change_level(lang)}, {L"Esc", tr_capture_overlay_cancel(lang)},
        {L"Shift", tr_capture_overlay_window_square(lang)}, {L"F1", tr_capture_overlay_hide_shortcuts(lang)},
        {L"F2", tr_capture_overlay_adjust_area(lang)}, {tr_capture_overlay_arrows(lang), tr_capture_overlay_move_by_1_px(lang)},
        {L"E", tr_capture_overlay_edit(lang)}, {L"P", tr_capture_overlay_pin(lang)},
        {L"O", tr_capture_overlay_copy_text(lang)}, {L"Q", tr_capture_overlay_read_qr(lang)},
        {L"L / Z", tr_capture_overlay_lens_zoom(lang)}, {L"Tab", tr_capture_overlay_copy_color(lang)},
        {L"F3", tr_capture_overlay_annotate_first(lang)}, {L"Ctrl", tr_capture_overlay_slow_move(lang)}
    };
    const Shortcut picker_keys[] = {
        {tr_capture_overlay_click(lang), tr_capture_overlay_pick_color(lang)}, {tr_capture_overlay_wheel(lang), tr_capture_overlay_lens_zoom(lang)},
        {tr_capture_overlay_drag(lang), tr_capture_overlay_average_color(lang)}, {L"Z", tr_capture_overlay_hold_zoom(lang)},
        {L"Tab", tr_capture_overlay_copy_color(lang)}, {tr_capture_overlay_arrows(lang), tr_capture_overlay_move_by_1_px(lang)},
        {L"Shift+Tab", tr_capture_overlay_text_color(lang)}, {L"Esc", tr_capture_overlay_cancel(lang)},
        {tr_capture_overlay_space(lang), tr_capture_overlay_this_monitor(lang)}, {L"Enter", tr_capture_overlay_all_screens(lang)}
    };
    const Shortcut markup_keys[] = {{L"Enter", tr_editor_bar_done(lang)},
                                    {L"Ctrl+H", tr_capture_overlay_toggle_toolbar(lang)},
                                    {L"Space", tr_capture_overlay_all_screens(lang)},
                                    {L"~", tr_capture_overlay_this_monitor(lang)},
                                    {L"F2", tr_capture_overlay_adjust_area(lang)},
                                    {L"F3", tr_capture_overlay_capture_and_edit(lang)},
                                    {L"Ctrl+E", tr_capture_overlay_edit(lang)},
                                    {L"Ctrl+P", tr_capture_overlay_pin(lang)},
                                    {L"Ctrl+O", tr_capture_overlay_copy_text(lang)},
                                    {L"Q", tr_capture_overlay_read_qr(lang)},
                                    {L"Ctrl+L / Z", tr_capture_overlay_lens_zoom(lang)},
                                    {L"Ctrl+Tab", tr_capture_overlay_copy_color(lang)},
                                    {L"Ctrl+Z", tr_editor_bar_undo(lang)},
                                    {L"Ctrl+Y", tr_editor_bar_redo(lang)},
                                    {L"Ctrl+D", tr_editor_layer_duplicate(lang)},
                                    {L"Del", tr_editor_layer_delete(lang)},
                                    {L"Ctrl+S", tr_editor_bar_save(lang)},
                                    {L"Esc", tr_capture_overlay_cancel(lang)},
                                    {L"Shift", tr_capture_overlay_window_square(lang)},
                                    {L"F1", tr_capture_overlay_hide_shortcuts(lang)}};
    bool picker = s->mode == 1;
    bool markup = s->mark.buttons != NULL;
    const Shortcut *keys = picker ? picker_keys : markup ? markup_keys : capture_keys;
    int key_count = picker ? ARRAYSIZE(picker_keys) : markup ? ARRAYSIZE(markup_keys) : ARRAYSIZE(capture_keys);
    ShotStyle *ui = &s->ui;
    const NativePalette *p = &ui->palette;
    bool compact = s->help == SHOT_HINT;
    ShotPanel *panel = compact ? &ui->hint : &ui->shortcuts;
    int w = panel->w, h = panel->h;
    int tool_width = 0, rows = 10;
    bool stacked = false;
    if (markup) {
        // Tools and commands share a single centered card. On portrait
        // displays put the annotation shortcuts below the commands.
        int width = m.right - m.left, height = m.bottom - m.top;
        int base = lang == PP_LANG_RU ? 68 : 60, extra = lang == PP_LANG_RU ? 62 : 52;
        int wide = width / (base + extra + 2), tall = width / (base + 2);
        if (wide > height / 55) wide = height / 55;
        if (tall > height / 95) tall = height / 95;
        stacked = wide < u && tall > wide;
        if (u > (stacked ? tall : wide)) u = stacked ? tall : wide;
        if (u < 4) return (RECT){0};
        w = (stacked ? base : base + extra) * u;
        h = (stacked ? 89 : 49) * u;
        tool_width = stacked ? w : extra * u;
        if (panel->w != w || panel->h != h) {
            shot_release_surface(&panel->image);
            *panel = (ShotPanel){.w = w, .h = h, .pad = 2 * u};
        }
    }
    if (w > m.right-m.left || h + 6*u > m.bottom-m.top) return (RECT){0};
    if (!shot_prepare_card(panel, ui)) return (RECT){0};
    int x = (m.left + m.right - w)/2;
    int y = s->pointer.y < m.top + h + 5*u ? m.bottom - h - 3*u : m.top + 3*u;
    if (markup) y = (m.top + m.bottom - h) / 2;
    RECT placed = {x, y, x+w, y+h};
    // Both help panels are static during pointer motion. Paint the opaque
    // interior into the panel once, keeping the premultiplied shadow intact.
    unsigned stamp = shot_help_stamp(s);
    if (panel->stamp == stamp) {
        if (dc) shot_place(dc, panel, x, y);
        return placed;
    }
    x = y = panel->pad;
    BloodPaint paint;
    shot_ui_begin(&paint, NULL, ui, panel, x, y);
    int left = x + 2*u;
    if (ui->tile.w && u != ui->unit) {
        bp_icon(&paint, (RECT){left, y + 2 * u, left + 3 * u, y + 5 * u}, ui->glyph, 48, native_color(p->glyph));
        left += 4 * u;
    } else if (ui->tile.w) {
        shot_ui_tile(&paint, ui, left, y + 3*u/2);
        left += ui->tile.w + 3*u/2;
    }
    if (compact) {
        shot_text(&paint, ui->title, (RECT){left, y+u, x+w-14*u, y+7*u/2},
                  shot_hint_title(s), p->text, DT_LEFT);
        shot_text(&paint, ui->body, (RECT){left, y+7*u/2, x+w-14*u, y+6*u},
                  s->fixed ? tr_capture_overlay_drag_to_adjust_enter_to_finish(lang) :
                  s->adjust ? tr_capture_overlay_select_an_area_then_press_enter(lang) :
                  shot_monitor_fallback(s) && !s->auto_detect ? tr_capture_overlay_click_window_or_screen_or_drag(lang) :
                  !s->auto_detect ? tr_capture_overlay_click_a_window_or_drag_an_area(lang) :
                  s->action || shot_pipe || s->tool || s->workflow ? tr_capture_overlay_click_a_target_or_drag_to_select(lang) :
                  tr_capture_overlay_click_to_copy_or_drag_to_select(lang), p->secondary, DT_LEFT);
        shot_key(&paint, ui, &ui->micro, x+w-14*u, y+2*u, L"F1");
        shot_text(&paint, ui->body, (RECT){x+w-9*u, y, x+w-u, y+h}, tr_capture_overlay_shortcuts(lang), p->secondary, DT_LEFT);
    } else {
        bp_text(&paint, (RECT){left, y, x + w - 2 * u, y + 7 * u},
                picker ? tr_capture_overlay_pick_a_color(lang) : tr_capture_overlay_capture_shortcuts(lang),
                native_color(p->text), MulDiv(27, u, 16), true, DT_LEFT);
        RECT divider = {x+2*u, y+7*u, x+w-2*u, y+7*u+1};
        bp_rect(&paint, divider, native_color(p->rim), 0);
        int slot = 0;
        int stride = (stacked ? w : w - tool_width) / 2;
        for (int i = 0; i < key_count; ++i) {
            if (!keys[i].key) continue;
            int col = x + 2 * u + (slot % 2) * stride, top = y + 8 * u + (slot / 2) * 4 * u;
            ++slot;
            ShotPanel cap = {.w = (markup ? 9 : 7) * u, .h = 3 * u};
            shot_key(&paint, ui, &cap, col, top + u / 2, keys[i].key);
            bp_text(&paint, (RECT){col + cap.w + u, top, col + stride - 3 * u, top + 4 * u}, keys[i].action,
                    native_color(p->secondary), MulDiv(25, u, 16), false, DT_LEFT);
        }
        if (tool_width) {
            int tx = x + w - tool_width, ty = y + 8 * u + (stacked ? rows * 4 * u : 0);
            if (!stacked) bp_rect(&paint, (RECT){tx, ty, tx + 1, y + h - u}, native_color(p->rim), 0);
            for (int i = 0; i < MARK_UNDO; ++i) {
                int col = tx + 2 * u + (i / rows) * tool_width / 2, top = ty + (i % rows) * 4 * u;
                const MarkButton *b = &s->mark.buttons[i];
                wchar_t key[] = {(wchar_t)b->key, 0};
                bool active = i == s->mark.active;
                RECT cap = {col, top + u / 2, col + 4 * u, top + u / 2 + 3 * u};
                mark_keycap(&paint, ui, cap, i ? key : L"Tab", i, active);
                bp_icon(&paint, (RECT){col + 5 * u, top + u, col + 7 * u, top + 3 * u}, b->mask, 48,
                        native_color(native_mix(mark_hue(p, i), p->text, .38f)));
                bp_text(&paint, (RECT){col + 8 * u, top, col + tool_width / 2 - 3 * u, top + 4 * u}, b->label,
                        native_color(active ? p->text : p->secondary), MulDiv(25, u, 16), active, DT_LEFT);
            }
        }
    }
    if (shot_ui_submit(&paint, panel->image.dc, ui, markup ? panel : NULL)) {
        panel->stamp = stamp;
    } else if (panel->stamp) {
        // Never show instructions for the previous mode on GPU failure.
        panel->stamp = 0;
        shot_release_surface(&panel->image);
        panel->image = (ShotSurface){0};
        if (!shot_prepare_card(panel, ui)) return (RECT){0};
    }
    if (dc) shot_place(dc, panel, placed.left, placed.top);
    return placed;
}

static void shot_frame(HDC dc, RECT r, const NativePalette *p) {
    InflateRect(&r, 1, 1);
    SetDCBrushColor(dc, native_color(p->deep));
    FrameRect(dc, &r, GetStockObject(DC_BRUSH));
    InflateRect(&r, -1, -1);
    SetDCBrushColor(dc, native_color(p->accent));
    FrameRect(dc, &r, GetStockObject(DC_BRUSH));
}

#include "screenshot_loupe.h"
#include "screenshot_adjust.h"

#include "screenshot_backdrop.h"
#include "screenshot_toolbar.h"

// Restore the frozen pixels and compose all decorations offscreen.
static void shot_compose(Screenshot *s, HRGN dirty) {
    HDC dc = s->frame.dc;
    RECT r = shot_selection(s);
    bool selected = !IsRectEmpty(&r);
    // Zoom stretches the original across the entire clip.
    if (!shot_finish_prefill(s, &r) && !s->zoomed) dirty = shot_backdrop(s, dirty, r);
    SelectClipRgn(dc, dirty);
    int unit = s->ui.unit;
    RECT monitor = shot_monitor(s);
    HGDIOBJ old = SelectObject(dc, s->ui.body);
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(DC_PEN));
    SetBkMode(dc, TRANSPARENT);
    if (s->zoomed) shot_zoom_frame(dc, s, r);
    else {
        bool over = s->mark.buttons && s->mark.hot != MARK_OUTSIDE;
        bool shortcuts = s->mark.buttons && s->help == SHOT_SHORTCUTS;
        if (!s->mark.active && !over && !shortcuts) shot_guides(dc, s);
        if (selected && (!s->mark.active || s->fixed)) shot_frame(dc, r, &s->ui.palette);
        if (s->fixed && !s->mark.active) shot_handles(dc, r, s);
        RECT help = shortcuts ? (RECT){0} : shot_help(dc, s, monitor, unit);
        if (!s->mark.active && !over && !shortcuts) {
            if (IsRectEmpty(&help) && !s->mark.hidden) help = s->mark.bar;
            shot_readout(dc, s, monitor, help, r, unit);
        }
        if (s->mark.buttons) mark_paint(s);
        if (shortcuts) shot_help(dc, s, monitor, unit);
    }
    SelectObject(dc, old);
    SelectClipRgn(dc, NULL);
}

static void shot_paint(HWND hwnd, Screenshot *s) {
    // BeginPaint validates the update region. Save it first: the two guides
    // alone can give a few dirty lines a desktop-sized bounding rectangle.
    int region = GetUpdateRgn(hwnd, s->dirty, FALSE);
    PAINTSTRUCT ps;
    HDC window = BeginPaint(hwnd, &ps);
    RECT r = ps.rcPaint;
    if (window && !s->destroyed && !IsRectEmpty(&r)) {
        if (!s->mark.busy) shot_compose(s, region > NULLREGION ? s->dirty : NULL);
        // The window DC retains the system clip for this single presentation.
        if (!s->destroyed)
            BitBlt(window, r.left, r.top, r.right-r.left, r.bottom-r.top,
                   s->frame.dc, r.left, r.top, SRCCOPY);
    }
    EndPaint(hwnd, &ps);
}

// A menu or a previous selector can disappear just before the next hotkey.
// Only those transitions need a compositor barrier on an otherwise idle tray.
static ULONGLONG shot_hidden_at;

static void shot_finish(HWND hwnd, Screenshot *s, const RECT *area) {
    if (s->closing) return;
    if (area && s->mark.failed) {
        mark_tip(hwnd, s, s->mark.bar, tr_capture_overlay_annotation_failed(s->ui.lang), NULL);
        return;
    }
    s->closing = true;
    if (area) shot_output(hwnd, s, *area, true);
    else shot_result.kind = PP_EV_SHOT_CANCELLED;
    if (!s->destroyed) DestroyWindow(hwnd);
}

#include "screenshot_picker.h"
#include "screenshot_markup_input.h"

static LRESULT shot_dispatch(HWND hwnd, Screenshot *s, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCDESTROY) {
        if (s->mode == 1) UnregisterHotKey(hwnd, PICKER_START);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        shot_active = NULL;
        shot_hidden_at = GetTickCount64();
        s->destroyed = true;
        if (!s->closing) shot_result.kind = PP_EV_SHOT_CANCELLED;
        s->closing = true;
        // A sent button-up can close the standalone selector inside GetMessage.
        // Wake that private loop even if no more input is queued. Never post
        // WM_QUIT to the main UI session.
        if (shot_pipe) PostQuitMessage(0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (s->closing) return DefWindowProcW(hwnd, msg, wp, lp);
    if (s->mode == 1 && picker_dispatch(hwnd, s, msg, wp, lp)) return 0;
    POINT p = shot_point(s, (POINT){(short)LOWORD(lp), (short)HIWORD(lp)});
    if (s->mark.buttons) {
        if (msg == WM_CTLCOLOREDIT && (HWND)lp == s->mark.input) {
            SetTextColor((HDC)wp, native_color(s->ui.palette.text));
            SetBkColor((HDC)wp, native_color(s->ui.palette.card));
            return (LRESULT)s->mark.brush;
        }
        if (mark_dispatch(hwnd, s, msg, wp, lp, p)) return msg == WM_SETCURSOR || msg == WM_XBUTTONUP;
    }
    switch (msg) {
    case WM_TIMER:
        if (wp == SHOT_HINT_TIMER) {
            KillTimer(hwnd, SHOT_HINT_TIMER);
            if (s->help == SHOT_HINT) {
                s->help = SHOT_QUIET;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        if (wp == SHOT_PROBE_TIMER) {
            KillTimer(hwnd, SHOT_PROBE_TIMER);
            s->probe_queued = false;
            if (!s->pressed && !s->level_locked && s->probe && s->path.count)
                shot_probe_send(s->probe, &s->native);
        }
        return 0;
    case SHOT_HIT_READY: shot_refine(hwnd, s, (LONG)wp); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: shot_paint(hwnd, s); return 0;
    case WM_SETCURSOR:
        if (s->precise) { SetCursor(NULL); return TRUE; }
        break;
    case WM_MBUTTONUP:
        if (!s->pressed && !s->fixed && !s->mode) {
            s->action = SHOT_ANNOTATE;
            RECT all = {0, 0, s->w, s->h};
            shot_finish(hwnd, s, &all);
        }
        return 0;
    case WM_LBUTTONDBLCLK:
        if (s->fixed && PtInRect(&s->region, p)) {
            shot_finish(hwnd, s, &s->region);
            return 0;
        }
        // fall through
    case WM_LBUTTONDOWN:
        if (s->fixed) {
            s->grip = shot_grip(s->region, p, s->ui.unit);
            if (s->grip) {
                s->original_region = s->region;
                s->anchor = p;
                SetCapture(hwnd);
                return 0;
            }
            s->fixed = false;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        if (p.x != s->pointer.x || p.y != s->pointer.y) shot_hover(hwnd, s, p);
        s->anchor = p;
        s->pressed_rect = shot_selection(s);
        s->pressed = true;
        s->dragging = false;
        KillTimer(hwnd, SHOT_PROBE_TIMER);
        s->probe_queued = false;
        SetCapture(hwnd);
        return 0;
    case WM_MOUSEMOVE:
        if (p.x != s->pointer.x || p.y != s->pointer.y) shot_motion(hwnd, s, p, wp);
        return 0;
    case WM_MOUSEWHEEL:
        if (!s->fixed && !s->pressed && !s->whole && s->path.count) {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (delta > 0 && s->level) --s->level;
            if (delta < 0 && s->level + 1 < s->path.count) ++s->level;
            s->level_locked = s->level + 1 < s->path.count;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (s->fixed && s->grip) {
            shot_motion(hwnd, s, p, wp);
            s->grip = 0;
            ReleaseCapture();
        } else if (s->pressed) {
            shot_motion(hwnd, s, p, wp);
            RECT r = shot_selection(s);
            s->pressed = s->dragging = s->square = false;
            ReleaseCapture();
            if (IsRectEmpty(&r)) { shot_hover(hwnd, s, p); InvalidateRect(hwnd, NULL, FALSE); }
            else if (s->adjust) {
                KillTimer(hwnd, SHOT_HINT_TIMER);
                s->fixed = true;
                s->region = r;
                s->help = s->mark.buttons ? SHOT_QUIET : SHOT_HINT;
                InvalidateRect(hwnd, NULL, FALSE);
            } else shot_finish(hwnd, s, &r);
        }
        return 0;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if ((wp == 'Z' && s->zoomed) || (wp == VK_CONTROL && s->precise)) {
            s->zoomed = s->precise = false;
            shot_sync_pointer(hwnd, s);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (wp == VK_SHIFT && (s->whole || s->square)) {
            s->square = false;
            s->whole = false;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (shot_nudge(hwnd, s, wp)) return 0;
        if (wp == VK_CONTROL && !s->pressed && !s->fixed && !s->zoomed && !(lp & (1L << 30))) {
            // Keep raw mouse acceleration and system settings untouched. The
            // capture crosshair moves at one quarter speed until Ctrl is up.
            s->precise = true;
            s->precision_anchor = s->pointer;
            SetCursor(NULL);
            return 0;
        }
        if (wp == 'Z' && !s->zoomed && !s->precise) {
            s->zoomed = true;
            s->zoom_anchor = s->pointer;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (!(lp & (1L << 30))) {
            if (wp == VK_F3 && !s->pressed && !s->mode) {
                s->action = SHOT_ANNOTATE;
                RECT all = {0, 0, s->w, s->h};
                shot_finish(hwnd, s, &all);
                return 0;
            }
            if (wp == 'L') {
                s->hide_lens = !s->hide_lens;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (wp == VK_F2 || wp == VK_DELETE) {
                if (wp == VK_F2) s->adjust = !s->adjust;
                s->fixed = false;
                s->grip = 0;
                s->help = s->mark.buttons ? SHOT_QUIET : SHOT_HINT;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (wp == VK_TAB) {
                bool text = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                int x = s->pointer.x, y = s->pointer.y;
                RECT r = {x,y,x+1,y+1};
                if (text) {
                    InflateRect(&r, 8, 8);
                    RECT bounds = {0,0,s->w,s->h};
                    IntersectRect(&r, &r, &bounds);
                }
                s->action = text ? SHOT_TEXT_COLOR : SHOT_COLOR;
                shot_finish(hwnd, s, &r);
                return 0;
            }
            unsigned action = wp == 'E' ? SHOT_EDIT : wp == 'P' ? SHOT_PIN :
                              wp == 'O' ? SHOT_OCR : wp == 'Q' ? SHOT_QR :
                              wp == VK_APPS ? SHOT_QUICK : 0;
            if (action) {
                s->action = action == s->action ? SHOT_NORMAL : action;
                if (s->fixed) shot_finish(hwnd, s, &s->region);
                else { s->help = SHOT_HINT; InvalidateRect(hwnd, NULL, FALSE); }
                return 0;
            }
        }
        if (wp == VK_F1) {
            if (!s->pressed && !(lp & (1L << 30))) {
                KillTimer(hwnd, SHOT_HINT_TIMER);
                s->help = s->help == SHOT_SHORTCUTS ? SHOT_QUIET : SHOT_SHORTCUTS;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        if (wp == VK_SHIFT && !s->whole && !s->pressed) {
            s->whole = true;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (wp == VK_ESCAPE) { shot_finish(hwnd, s, NULL); return 0; }
        if ((wp == VK_SPACE || wp == VK_RETURN) && !(lp & (1L << 30))) {
            RECT r = wp == VK_SPACE ? shot_monitor(s) : s->fixed ? s->region : (RECT){0, 0, s->w, s->h};
            shot_finish(hwnd, s, &r);
            return 0;
        }
        break;
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE) break;
        shot_finish(hwnd, s, NULL);
        return 0;
    case WM_CAPTURECHANGED:
        if (!s->pressed && !s->grip) break;
        // fall through
    case WM_CANCELMODE:
    case WM_RBUTTONDOWN:
    case WM_DISPLAYCHANGE:
    case WM_CLOSE:
        shot_finish(hwnd, s, NULL);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Win32 may synchronously dispatch cancellation or destruction from inside
// paint, activation or mouse capture. Keep the DIBs until the outer call exits.
static LRESULT CALLBACK shot_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Screenshot *s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!s) return DefWindowProcW(hwnd, msg, wp, lp);
    ++s->dispatch_depth;
    LRESULT result = shot_dispatch(hwnd, s, msg, wp, lp);
    if (!--s->dispatch_depth && s->destroyed) shot_free(s);
    return result;
}

// Hide our transient result cards only for the screen read. A card still
// waiting for its first paint is already cloaked and must stay that way.
static BOOL CALLBACK shot_cloak_card(HWND hwnd, LPARAM param) {
    if (!GetPropW(hwnd, L"Picarina.Card") && !GetPropW(hwnd, L"Picarina.TrayMenu")) return TRUE;
    BOOL cloak = param != 0;
    if (cloak) {
        DWORD cloaked;
        if (!IsWindowVisible(hwnd) ||
            FAILED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) ||
            cloaked || !SetPropW(hwnd, L"Picarina.ShotHidden", (HANDLE)(uintptr_t)1)) return TRUE;
    } else if (!RemovePropW(hwnd, L"Picarina.ShotHidden")) return TRUE;
    HRESULT hr = DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
    if (cloak) {
        if (SUCCEEDED(hr)) *(bool *)param = true;
        else RemovePropW(hwnd, L"Picarina.ShotHidden");
    }
    return TRUE;
}

void pp_win_release_capture(void) {
    if (shot_active) DestroyWindow(shot_active);
    shot_release_style(&shot_style);
    shot_style = (ShotStyle){0};
    if (shot_anchor) DestroyWindow(shot_anchor);
    shot_anchor = NULL;
}

// Windows tears down text input when the last window on a GUI thread dies.
// Keep a hidden, non-interactive window on this thread across captures. It
// also gives us the expected DPI for the first headless render. No desktop
// pixels, input handles or timers are needed to prime the selector.
void pp_win_prepare_capture(const uint32_t *theme, size_t count, const uint8_t *icon, size_t icon_len,
                            const uint8_t *fonts, size_t fonts_len) {
    if (shot_active || !theme || count != sizeof(NativePalette)/sizeof(*theme) || theme[0] < 750 || theme[0] > 1600) return;
    DPI_AWARENESS_CONTEXT old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!shot_anchor) shot_anchor = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"",
        WS_POPUP, 0, 0, 1, 1, NULL, NULL, GetModuleHandleW(NULL), NULL);
    int dpi = shot_anchor ? GetDpiForWindow(shot_anchor) : 0;
    int primary_width = GetSystemMetrics(SM_CXSCREEN);
    if (old) SetThreadDpiAwarenessContext(old);
    if (!dpi) return;
    shot_release_style(&shot_style);
    shot_style = (ShotStyle){0};
    Screenshot *s = calloc(1, sizeof(*s));
    if (!s) return;
    memcpy(&s->ui.palette, theme, sizeof(NativePalette));
    if (shot_init_style(&s->ui, dpi, icon, icon_len, fonts, fonts_len)) {
        s->style_ready = true;
        shot_options(s);
        int u = s->ui.unit;
        s->hide_lens = true;
        s->w = primary_width;
        s->h = 24*u;
        s->pointer = (POINT){2*u, 12*u};
        RECT bounds = {0, 0, s->w, s->h};
        if (shot_surface(&s->frame, NULL, s->w, s->h)) {
            mark_start(s);
            if (s->mark.buttons)
                mark_paint_bar(s);
            else
                s->help = SHOT_HINT;
            RECT avoid = s->mark.buttons ? s->mark.bar : shot_help(s->frame.dc, s, bounds, u);
            shot_readout(s->frame.dc, s, bounds, avoid, bounds, u);
        }
    }
    shot_free(s);
}

static int32_t shot_start(const ShotTool *tool, int32_t desktop, const uint32_t *theme, size_t count,
                          const uint8_t *icon, size_t icon_len, const uint8_t *fonts, size_t fonts_len) {
    if (shot_active) return 0;
    if (!desktop && (!theme || count != sizeof(NativePalette)/sizeof(*theme))) return 0;
    static const wchar_t name[] = L"PicarinaScreenshot";
    WNDCLASSW wc = { .style = CS_DBLCLKS, .lpfnWndProc = shot_proc, .hInstance = GetModuleHandleW(NULL),
                     .hCursor = LoadCursorW(NULL, IDC_CROSS), .lpszClassName = name };
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 0;
    Screenshot *s = calloc(1, sizeof(*s));
    if (!s) return 0;
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    shot_options(s);
    s->tool = tool;
    s->mode = tool ? tool->mode : shot_mode;
    s->windows.taskbar_is_desktop = shot_monitor_fallback(s);
    bool picker = !desktop && s->mode == 1;
    if (picker) {
        s->auto_detect = s->adjust = s->cursor = false;
        s->action = SHOT_COLOR;
    }
    s->x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    s->y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    s->w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    s->h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    bool ok = s->w > 0 && s->h > 0 && s->w <= 32767 && s->h <= 32767 &&
              (size_t)s->w * s->h * 4 <= PP_MAX_CLIP_BYTES - sizeof(BITMAPINFOHEADER);
    bool cloaked = false;
    EnumThreadWindows(GetCurrentThreadId(), shot_cloak_card, (LPARAM)&cloaked);
    if (cloaked || shot_pipe || (shot_hidden_at && GetTickCount64() - shot_hidden_at < 100)) DwmFlush();
    shot_hidden_at = 0;
    HDC screen = GetDC(NULL);
    ok = ok && screen && shot_surface(&s->original, screen, s->w, s->h) &&
         (picker || shot_read_pixels(s, screen, 0, 0, s->w, s->h));
    if (ok) shot_cursor(s);
    if (ok && !desktop) {
        s->dirty = CreateRectRgn(0, 0, 0, 0);
        ok = s->dirty && shot_surface(&s->frame, screen, s->w, s->h);
    }
    if (screen) ReleaseDC(NULL, screen);
    if (cloaked) EnumThreadWindows(GetCurrentThreadId(), shot_cloak_card, 0);
    if (ok && !desktop && s->mode != 1) EnumWindows(shot_window, (LPARAM)&s->windows);
    HWND hwnd = ok ? CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | (picker ? WS_EX_LAYERED : 0), name,
                                     L"Picarina Screenshot", WS_POPUP | WS_CLIPCHILDREN, s->x, s->y, s->w, s->h, NULL,
                                     NULL, wc.hInstance, NULL)
                   : NULL;
    if (hwnd && !desktop) {
        BOOL disable = TRUE;
        DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable));
        GetCursorPos(&s->pointer);
        ScreenToClient(hwnd, &s->pointer);
        s->pointer = shot_point(s, s->pointer);
    }
    if (previous) SetThreadDpiAwarenessContext(previous);
    if (!hwnd) { shot_free(s); return 0; }
    if (desktop) {
        shot_output(hwnd, s, (RECT){0, 0, s->w, s->h}, false);
        DestroyWindow(hwnd);
        shot_free(s);
        return 1;
    }
    int dpi = GetDpiForWindow(hwnd);
    if (shot_style.unit && shot_style.unit == MulDiv(8*dpi, theme[0], 96000) &&
        shot_style.lang == pp_ui_lang() && !memcmp(&shot_style.palette, theme, sizeof(NativePalette))) {
        s->ui = shot_style;
        shot_style = (ShotStyle){0};
        // The picker and area selector share cached paint, but use different glyphs.
        shot_set_glyph(&s->ui, icon, icon_len);
    } else {
        shot_release_style(&shot_style);
        shot_style = (ShotStyle){0};
        memcpy(&s->ui.palette, theme, sizeof(s->ui.palette));
        if (s->ui.palette.scale < 750 || s->ui.palette.scale > 1600 ||
            !shot_init_style(&s->ui, dpi, icon, icon_len, fonts, fonts_len)) {
            DestroyWindow(hwnd);
            shot_free(s);
            return 0;
        }
    }
    s->style_ready = true;
    if (!picker) shot_init_loupe(s);
    SetLastError(ERROR_SUCCESS);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)s);
    if (GetLastError() != ERROR_SUCCESS) {
        DestroyWindow(hwnd);
        shot_free(s);
        return 0;
    }
    shot_active = hwnd;
    if (picker) {
        SendMessageW(hwnd, PICKER_START, 0, 0);
        return 1;
    }
    mark_start(s);
    if (!s->mark.buttons && SetTimer(hwnd, SHOT_HINT_TIMER, 2200, NULL)) s->help = SHOT_HINT;
    if (s->auto_detect) s->probe = shot_probe_start(hwnd);
    shot_hover(hwnd, s, s->pointer);
    shot_start_prefill(s);
    ShowWindow(hwnd, SW_SHOW);
    if (shot_active == hwnd) SetForegroundWindow(hwnd);
    if (shot_active == hwnd) UpdateWindow(hwnd);
    return 1;
}

int32_t pp_win_screenshot(int32_t desktop, const uint32_t *theme, size_t count,
    const uint8_t *icon, size_t icon_len, const uint8_t *fonts, size_t fonts_len) {
    return shot_start(NULL, desktop, theme, count, icon, icon_len, fonts, fonts_len);
}

int32_t pp_win_capture_tool(uint32_t task, const uint32_t *theme, size_t count,
    const uint8_t *icon, size_t icon_len, const uint8_t *fonts, size_t fonts_len) {
    const ShotTool *tool = shot_tool(task);
    if (!tool || shot_pipe) return 0;
    return shot_start(tool, 0, theme, count, icon, icon_len, fonts, fonts_len);
}

int32_t pp_win_grab(int32_t mode, const uint32_t *theme, size_t count, const uint8_t *icon, size_t icon_len,
                    const uint8_t *fonts, size_t fonts_len) {
    HANDLE pipe = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!pipe || GetFileType(pipe) != FILE_TYPE_PIPE) return 0;
    shot_mode = mode;
    shot_pipe = pipe;
    shot_sent = false;
    if (pp_win_screenshot(0, theme, count, icon, icon_len, fonts, fonts_len)) {
        MSG msg;
        while (!shot_result.kind && GetMessageW(&msg, NULL, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (!shot_sent && shot_result.kind != PP_EV_SHOT_CANCELLED) {
        const int32_t failure[] = {0,0,0,0,-1};
        shot_write(failure,sizeof(failure));
    }
    shot_mode = 0;
    shot_pipe = NULL;
    return shot_sent;
}
