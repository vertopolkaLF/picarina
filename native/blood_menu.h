#pragma once
#include "blood_paint.h"
#include "ui_theme.h"
#include <commctrl.h>
#include <wchar.h>

// Windows tracks the popup (keyboard, accessibility, focus, monitor bounds).
// Keep the original strings on HMENU for screen readers. The owner draws each
// row using the same Blood scene renderer as the viewer and capture HUD.
typedef struct {
    const NativePalette *palette;
    const BYTE *check, *glyph;
    HFONT font;
    UINT danger;
    const wchar_t *title, *detail;
} BloodMenuStyle;

typedef struct {
    wchar_t text[128];
    const BYTE *icon;
    bool divider, header, last;
    UINT dpi, id, state;
    int width, height, top;
    const BloodMenuStyle *style;
} BloodMenuRow;

typedef struct {
    bool rounded;
    int count, height;
    HDC cached[2];
    HBITMAP bitmaps[2];
    BloodMenuRow rows[32];
} BloodPopup;

static inline int bm_px(const BloodMenuRow *row, int logical) {
    return MulDiv(logical, row->dpi, 96);
}

static inline void bm_keycap(BloodPaint *paint, RECT box, const wchar_t *shortcut, const NativePalette *p, UINT dpi) {
    native_panel(paint, box, p->key_top, p->key_bottom, p->key_rim, MulDiv(5, dpi, 96));
    bp_label(paint, box, shortcut, native_color(p->key_text), MulDiv(11, dpi, 96),
             BP_CAP | BP_SEMIBOLD | DT_CENTER);
}

// Clip the native popup's square non-client frame to the same round card
// drawn by the owner. Never touch other threads or a system/text-input menu.
static inline bool bm_round(HWND popup, const BloodMenuRow *row) {
    wchar_t name[16];
    RECT win, client;
    if (!popup || GetWindowThreadProcessId(popup, NULL) != GetCurrentThreadId() ||
        !GetClassNameW(popup, name, ARRAYSIZE(name)) || wcscmp(name, L"#32768") ||
        !GetWindowRect(popup, &win) || !GetClientRect(popup, &client) || IsRectEmpty(&client)) return false;
    MapWindowPoints(popup, NULL, (POINT *)&client, 2);
    OffsetRect(&client, -win.left, -win.top);
    int d = bm_px(row, 24);
    HRGN shape = CreateRoundRectRgn(client.left, client.top, client.right + 1, client.bottom + 1, d, d);
    if (!shape) return false;
    if (SetWindowRgn(popup, shape, TRUE)) return true; // Windows owns shape.
    DeleteObject(shape);
    return false;
}

static inline void bm_row(BloodPaint *paint, const BloodMenuRow *row, DRAWITEMSTRUCT *item) {
    RECT r = item->rcItem;
    bool disabled = (item->itemState & (ODS_DISABLED | ODS_GRAYED)) != 0;
    bool active = !disabled && (item->itemState & ODS_SELECTED);
    const NativePalette *p = row->style ? row->style->palette : NULL;
    if (row->last) r.bottom -= bm_px(row, 6);
    if (row->header) {
        int x = r.left + bm_px(row, 22), y = (r.top + r.bottom)/2, d = bm_px(row, 9);
        bp_icon(paint, (RECT){x-d,y-d,x+d,y+d}, row->style->glyph, 40, native_color(p->tint));
        r.left += bm_px(row, 39);
        r.right -= bm_px(row, 16);
        bp_label(paint, r, row->style->title, native_color(p->text), bm_px(row, 13), BP_SEMIBOLD);
        bp_label(paint, r, row->style->detail, native_color(p->secondary), bm_px(row, 12), DT_RIGHT);
        r.left = item->rcItem.left + bm_px(row, 12);
        r.right = item->rcItem.right - bm_px(row, 12);
        r.top = r.bottom - bm_px(row, 4);
        r.bottom = r.top + 1;
        bp_rect(paint, r, native_color(p->divider), 0);
    } else if (row->divider) {
        InflateRect(&r, -bm_px(row, 12), 0);
        r.top = (r.top+r.bottom)/2;
        r.bottom = r.top + 1;
        bp_rect(paint, r, p ? native_color(p->divider) : RGB(56,62,75), 0);
    } else {
        bool checked = (item->itemState & ODS_CHECKED) != 0;
        bool danger = p && row->style->danger && item->itemID == row->style->danger;
        int y = (r.top + r.bottom) / 2;
        if (active || (checked && p)) {
            RECT hover = r;
            InflateRect(&hover, -bm_px(row, p ? 6 : 4), -bm_px(row, p ? 1 : 2));
            if (p && checked)
                native_panel(paint, hover, active ? p->tile_rim : p->tile_top,
                             p->tile_bottom, p->tile_rim, bm_px(row, 7));
            else bp_rect(paint, hover, p ? native_color(danger ? native_mix(p->floating, p->danger, .14f) : p->hover)
                                          : RGB(44,68,106), bm_px(row, p ? 7 : 8));
        }
        COLORREF secondary = p ? native_color(disabled ? p->muted : p->secondary) :
                                  disabled ? RGB(105,110,122) : RGB(176,184,201);
        if (p && (checked || row->icon)) {
            int x = r.left + bm_px(row, 22), d = bm_px(row, 8);
            bp_icon(paint, (RECT){x-d,y-d,x+d,y+d}, checked ? row->style->check : row->icon, 40,
                    disabled ? secondary : native_color(danger ? p->danger : checked ? p->tint :
                                                          active ? p->text : p->secondary));
        } else if (checked) {
            int x = r.left + bm_px(row, 17), d = bm_px(row, 4);
            bp_rect(paint, (RECT){x-d,y-d,x+d,y+d}, RGB(120,168,255), d);
        }
        r.left += bm_px(row, p ? 39 : 29);
        r.right -= bm_px(row, p ? 16 : 15);
        int font = bm_px(row, p ? 12 : 14);
        const wchar_t *shortcut = row->text + wcslen(row->text) + 1;
        if (shortcut < row->text + ARRAYSIZE(row->text) && *shortcut) {
            if (p) {
                SIZE extent = {0};
                HGDIOBJ old = SelectObject(item->hDC, row->style->font);
                GetTextExtentPoint32W(item->hDC, shortcut, (int)wcslen(shortcut), &extent);
                SelectObject(item->hDC, old);
                int half = bm_px(row, 9), w = extent.cx + bm_px(row, 12);
                RECT key = {r.right - w, y - half, r.right, y + half};
                bm_keycap(paint, key, shortcut, p, row->dpi);
                r.right = key.left - bm_px(row, 10);
            } else {
                bp_text(paint, r, shortcut, secondary, bm_px(row, 13), false, DT_RIGHT);
                r.right -= bm_px(row, row->width > 220 ? 96 : 62);
            }
        }
        COLORREF ink = p ? native_color(danger ? p->danger : checked ? p->tint : p->text) : RGB(244,244,245);
        bp_text(paint, r, row->text, disabled ? secondary : ink, font, false, DT_LEFT);
    }
}

// The Win32 menu loop requests one row at a time. Render the card and all
// rows in a single scene for each of the two possible hover states, then
// copy just the requested slice. Both surfaces live only during tracking.
static inline HDC bm_surface(BloodPopup *popup, HDC dc, int width, int hot) {
    if (popup->cached[hot]) return popup->cached[hot];
    HDC cache = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateCompatibleBitmap(dc, width, popup->height);
    if (cache && bitmap && SelectObject(cache, bitmap)) {
        const BloodMenuRow *first = popup->rows;
        const NativePalette *p = first->style->palette;
        RECT panel = {0, 0, width, popup->height};
        BloodPaint paint;
        bp_begin(&paint, panel, native_color(p->floating));
        native_panel(&paint, panel, p->card, p->floating, p->rim, bm_px(first, 12));
        for (int i = 0; i < popup->count; ++i) {
            BloodMenuRow *row = &popup->rows[i];
            DRAWITEMSTRUCT item = {.itemID = row->id, .hDC = cache,
                .itemState = row->state | (hot ? ODS_SELECTED : 0),
                .rcItem = {0, row->top, width, row->top + row->height}};
            bm_row(&paint, row, &item);
        }
        if (bp_finish(&paint, cache)) {
            popup->bitmaps[hot] = bitmap;
            return popup->cached[hot] = cache;
        }
    }
    if (cache) DeleteDC(cache);
    if (bitmap) DeleteObject(bitmap);
    return NULL;
}

static inline bool bm_draw(BloodPopup *popup, const BloodMenuRow *row, DRAWITEMSTRUCT *item) {
    RECT r = item->rcItem;
    if (row->style) {
        int hot = (item->itemState & ODS_SELECTED) != 0;
        HDC cache = bm_surface(popup, item->hDC, r.right - r.left, hot);
        if (cache && BitBlt(item->hDC, r.left, r.top, r.right - r.left, r.bottom - r.top,
                            cache, 0, row->top, SRCCOPY)) return true;
    }
    BloodPaint paint;
    bp_begin(&paint, r, row->style ? native_color(row->style->palette->floating) : RGB(21,24,31));
    bm_row(&paint, row, item);
    return bp_finish(&paint, item->hDC);
}

static LRESULT CALLBACK bm_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR count) {
    BloodPopup *popup = (BloodPopup *)id;
    BloodMenuRow *rows = popup->rows;
    if (msg == WM_ENTERIDLE && wp == MSGF_MENU && rows[0].style && !popup->rounded)
        popup->rounded = bm_round((HWND)lp, rows);
    if (!wp && lp && (msg == WM_MEASUREITEM || msg == WM_DRAWITEM)) {
        MEASUREITEMSTRUCT *measure = (MEASUREITEMSTRUCT *)lp;
        DRAWITEMSTRUCT *draw = (DRAWITEMSTRUCT *)lp;
        ULONG_PTR addr = msg == WM_MEASUREITEM ? measure->itemData : draw->itemData;
        UINT_PTR base = (UINT_PTR)rows;
        if (addr >= base && addr-base < count*sizeof(BloodMenuRow) && (addr-base)%sizeof(BloodMenuRow) == 0) {
            const BloodMenuRow *row = (const BloodMenuRow *)addr;
            if (msg == WM_DRAWITEM) {
                if (row->style && !popup->rounded) {
                    popup->rounded = true;
                    popup->rounded = bm_round(WindowFromDC(draw->hDC), row);
                }
                return bm_draw(popup, row, draw);
            }
            measure->itemWidth = bm_px(row, row->width);
            measure->itemHeight = row->height;
            return TRUE;
        }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// Caller destroys this single-use menu immediately after tracking returns.
static inline UINT blood_popup_width(HMENU menu, UINT flags, int x, int y, HWND owner, int width,
                                     const BloodMenuStyle *style) {
    BloodPopup popup = {0};
    bool title = style && style->title && InsertMenuW(menu, 0, MF_BYPOSITION | MF_SEPARATOR, 0, NULL);
    int count = GetMenuItemCount(menu);
    if (count <= 0 || count > (int)ARRAYSIZE(popup.rows)) return 0;
    UINT dpi = GetDpiForWindow(owner);
    if (!SetWindowSubclass(owner, bm_proc, (UINT_PTR)&popup, count)) return 0;
    HBRUSH bg = CreateSolidBrush(style ? native_color(style->palette->floating) : RGB(21,24,31));
    MENUINFO info = {.cbSize=sizeof(info), .fMask=MIM_BACKGROUND|MIM_STYLE,
                     .dwStyle=MNS_NOCHECK, .hbrBack=bg};
    SetMenuInfo(menu, &info);
    int total = 0;
    for (int i=0; i<count; ++i) {
        BloodMenuRow *row = &popup.rows[i];
        row->dpi = dpi ? dpi : 96;
        row->width = width;
        row->style = style;
        MENUITEMINFOW item = {.cbSize=sizeof(item), .fMask=MIIM_FTYPE|MIIM_STRING|MIIM_DATA|MIIM_STATE|MIIM_ID,
            .dwTypeData=row->text, .cch=ARRAYSIZE(row->text)-1};
        if (!GetMenuItemInfoW(menu, i, TRUE, &item)) continue;
        row->id = item.wID;
        if (item.fState & MFS_CHECKED) row->state |= ODS_CHECKED;
        if (item.fState & MFS_DISABLED) row->state |= ODS_DISABLED;
        row->divider = (item.fType & MFT_SEPARATOR) != 0;
        row->header = title && i == 0;
        row->last = style && i == count - 1;
        row->icon = style ? (const BYTE *)item.dwItemData : NULL;
        row->top = total;
        row->height = bm_px(row, row->header ? 42 : row->divider ? 9 : style ? 30 : 36);
        if (row->last) row->height += bm_px(row, 6);
        total += row->height;
        wchar_t *tab = wcschr(row->text, L'\t');
        if (tab) *tab = 0;
        item.fMask = MIIM_FTYPE|MIIM_DATA;
        item.fType = MFT_OWNERDRAW | (row->divider ? MFT_SEPARATOR : 0);
        item.dwItemData = (ULONG_PTR)row;
        SetMenuItemInfoW(menu, i, TRUE, &item);
    }
    popup.count = count;
    popup.height = total;
    UINT command = TrackPopupMenuEx(menu, flags, x, y, owner, NULL);
    RemoveWindowSubclass(owner, bm_proc, (UINT_PTR)&popup);
    for (int i = 0; i < 2; ++i) {
        if (popup.cached[i]) DeleteDC(popup.cached[i]);
        if (popup.bitmaps[i]) DeleteObject(popup.bitmaps[i]);
    }
    info.hbrBack = NULL;
    SetMenuInfo(menu, &info);
    DeleteObject(bg);
    return command;
}

static inline UINT blood_popup(HMENU menu, UINT flags, int x, int y, HWND owner) {
    return blood_popup_width(menu, flags, x, y, owner, 220, NULL);
}
