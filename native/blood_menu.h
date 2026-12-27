#pragma once
#include "blood_paint.h"
#include <commctrl.h>
#include <wchar.h>

// Windows tracks the popup (keyboard, accessibility, focus, monitor bounds).
// Keep the original strings on HMENU for screen readers. The owner draws each
// row using the same Blood scene renderer as the viewer and capture HUD.
typedef struct {
    wchar_t text[128];
    bool divider;
    UINT dpi;
    int width;
} BloodMenuRow;

static inline int bm_px(const BloodMenuRow *row, int logical) {
    return MulDiv(logical, row->dpi, 96);
}

static inline bool bm_draw(const BloodMenuRow *row, DRAWITEMSTRUCT *item) {
    RECT r = item->rcItem;
    bool disabled = (item->itemState & (ODS_DISABLED | ODS_GRAYED)) != 0;
    bool active = !disabled && (item->itemState & ODS_SELECTED);
    BloodPaint paint;
    bp_begin(&paint, r, RGB(21,24,31));
    if (row->divider) {
        InflateRect(&r, -bm_px(row, 12), 0);
        r.top = (r.top+r.bottom)/2;
        r.bottom = r.top + 1;
        bp_rect(&paint, r, RGB(56,62,75), 0);
    } else {
        if (active) {
            RECT hover = r;
            InflateRect(&hover, -bm_px(row, 4), -bm_px(row, 2));
            bp_rect(&paint, hover, RGB(44,68,106), bm_px(row, 8));
        }
        if (item->itemState & ODS_CHECKED) {
            int d = bm_px(row, 4), x = r.left + bm_px(row, 15), y = (r.top+r.bottom)/2;
            bp_rect(&paint, (RECT){x-d,y-d,x+d,y+d}, RGB(120,168,255), d);
        }
        r.left += bm_px(row, 29);
        r.right -= bm_px(row, 15);
        int font = bm_px(row, 14);
        COLORREF secondary = disabled ? RGB(105,110,122) : RGB(176,184,201);
        const wchar_t *shortcut = row->text + wcslen(row->text) + 1;
        if (shortcut < row->text + ARRAYSIZE(row->text) && *shortcut) {
            bp_text(&paint, r, shortcut, secondary, bm_px(row, 13), false, DT_RIGHT);
            r.right -= bm_px(row, row->width > 220 ? 96 : 62);
        }
        bp_text(&paint, r, row->text, disabled ? secondary : RGB(244,244,245), font, false, DT_LEFT);
    }
    return bp_finish(&paint, item->hDC);
}

static LRESULT CALLBACK bm_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR count) {
    if (!wp && lp && (msg == WM_MEASUREITEM || msg == WM_DRAWITEM)) {
        MEASUREITEMSTRUCT *measure = (MEASUREITEMSTRUCT *)lp;
        DRAWITEMSTRUCT *draw = (DRAWITEMSTRUCT *)lp;
        ULONG_PTR addr = msg == WM_MEASUREITEM ? measure->itemData : draw->itemData;
        if (addr >= id && addr-id < count*sizeof(BloodMenuRow) && (addr-id)%sizeof(BloodMenuRow) == 0) {
            const BloodMenuRow *row = (const BloodMenuRow *)addr;
            if (msg == WM_DRAWITEM) return bm_draw(row, draw);
            measure->itemWidth = bm_px(row, row->width);
            measure->itemHeight = bm_px(row, row->divider ? 9 : 36);
            return TRUE;
        }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// Caller destroys this single-use menu immediately after tracking returns.
static inline UINT blood_popup_width(HMENU menu, UINT flags, int x, int y, HWND owner, int width) {
    BloodMenuRow rows[24] = {0};
    int count = GetMenuItemCount(menu);
    if (count <= 0 || count > (int)ARRAYSIZE(rows)) return 0;
    UINT dpi = GetDpiForWindow(owner);
    if (!SetWindowSubclass(owner, bm_proc, (UINT_PTR)rows, count)) return 0;
    HBRUSH bg = CreateSolidBrush(RGB(21,24,31));
    MENUINFO info = {.cbSize=sizeof(info), .fMask=MIM_BACKGROUND|MIM_STYLE,
                     .dwStyle=MNS_NOCHECK, .hbrBack=bg};
    SetMenuInfo(menu, &info);
    for (int i=0; i<count; ++i) {
        BloodMenuRow *row = &rows[i];
        row->dpi = dpi ? dpi : 96;
        row->width = width;
        MENUITEMINFOW item = {.cbSize=sizeof(item), .fMask=MIIM_FTYPE|MIIM_STRING,
            .dwTypeData=row->text, .cch=ARRAYSIZE(row->text)-1};
        if (!GetMenuItemInfoW(menu, i, TRUE, &item)) continue;
        row->divider = (item.fType & MFT_SEPARATOR) != 0;
        wchar_t *tab = wcschr(row->text, L'\t');
        if (tab) *tab = 0;
        item.fMask = MIIM_FTYPE|MIIM_DATA;
        item.fType = MFT_OWNERDRAW | (row->divider ? MFT_SEPARATOR : 0);
        item.dwItemData = (ULONG_PTR)row;
        SetMenuItemInfoW(menu, i, TRUE, &item);
    }
    UINT command = TrackPopupMenuEx(menu, flags, x, y, owner, NULL);
    RemoveWindowSubclass(owner, bm_proc, (UINT_PTR)rows);
    info.hbrBack = NULL;
    SetMenuInfo(menu, &info);
    DeleteObject(bg);
    return command;
}

static inline UINT blood_popup(HMENU menu, UINT flags, int x, int y, HWND owner) {
    return blood_popup_width(menu, flags, x, y, owner, 220);
}
