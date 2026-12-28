#pragma once
#include "studio_launch.h"

// The regular fast path stays native. Only explicit workflows and editor
// commands launch a worker. --grab is a private, redirected-stdout transaction.
static HANDLE shot_pipe;
static int shot_mode;
static bool shot_sent;

static bool shot_ini(wchar_t *path, size_t cap) {
#ifdef PP_SHOT_TEST
    return test_ini[0] && !wcscpy_s(path, cap, test_ini);
#else
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", path, (DWORD)cap);
    if (!n || n + 30 >= cap) return false;
    wcscat_s(path, cap, L"\\Picarina");
    CreateDirectoryW(path, NULL);
    return !wcscat_s(path, cap, L"\\Capture.ini");
#endif
}

static void shot_options(Screenshot *s) {
    wchar_t ini[4096];
    if (!shot_ini(ini, ARRAYSIZE(ini))) return;
    s->auto_detect = GetPrivateProfileIntW(L"Capture", L"AutoDetect", 0, ini) != 0;
    s->adjust = GetPrivateProfileIntW(L"Capture", L"Adjust", 0, ini) != 0;
    s->workflow = GetPrivateProfileIntW(L"Capture", L"Workflow", 0, ini) != 0;
    s->cursor = GetPrivateProfileIntW(L"Capture", L"Cursor", 0, ini) != 0;
    s->hide_lens = GetPrivateProfileIntW(L"Capture", L"HideLens", 0, ini) != 0;
}

static void shot_cursor(Screenshot *s) {
    CURSORINFO ci = {.cbSize = sizeof(ci)};
    ICONINFO icon;
    if (!s->cursor || !GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || !GetIconInfo(ci.hCursor, &icon))
        return;
    DrawIconEx(s->original.dc, ci.ptScreenPos.x - s->x - (int)icon.xHotspot,
               ci.ptScreenPos.y - s->y - (int)icon.yHotspot, ci.hCursor, 0, 0, 0, NULL, DI_NORMAL);
    GdiFlush();
    if (icon.hbmMask) DeleteObject(icon.hbmMask);
    if (icon.hbmColor) DeleteObject(icon.hbmColor);
}

static bool shot_write(const void *data, DWORD size) {
    DWORD written;
    return WriteFile(shot_pipe, data, size, &written, NULL) && written == size;
}

enum { SHOT_NORMAL, SHOT_EDIT, SHOT_PIN, SHOT_OCR, SHOT_QR, SHOT_COLOR, SHOT_QUICK, SHOT_SAVE, SHOT_TEXT_COLOR, SHOT_ANNOTATE };

// Keep the task separate from the temporary keyboard override. Mode zero
// still enables the selector's full set of shortcuts for Quick and Save.
struct ShotTool { unsigned task; int mode; const wchar_t *command; };

static const ShotTool *shot_tool(unsigned task) {
    static const ShotTool tools[] = {
        {1, 5, L"capture-edit"}, {13, 0, L"quick"}, {14, 0, L"capture-save"},
        {15, 8, L"capture-pin"}, {16, 6, L"ocr"}, {17, 7, L"qr"},
        {18, 1, L"color"}, {60, 0, L"area"}
    };
    for (size_t i = 0; i < ARRAYSIZE(tools); ++i)
        if (tools[i].task == task) return &tools[i];
    return NULL;
}

static const wchar_t *shot_command(const Screenshot *s, bool remember) {
    static const wchar_t *actions[] = {
        L"area", L"capture-edit", L"capture-pin", L"ocr", L"qr", L"color", L"quick", L"capture-save", L"text-color", L"annotate"
    };
    if (s->action >= ARRAYSIZE(actions)) return NULL;
    if (!remember) return L"desktop";
    if (s->tool && !s->action) return s->tool->command;
    return actions[s->action];
}

static void shot_output(HWND owner, const Screenshot *s, RECT area, bool remember) {
    const wchar_t *command = shot_command(s, remember);
    int x = area.left+s->x, y = area.top+s->y, w = area.right-area.left, h = area.bottom-area.top;
    shot_result.kind = PP_EV_SHOT_FAILED;
    if (w <= 0 || h <= 0 || area.left < 0 || area.top < 0 || area.right > s->w || area.bottom > s->h ||
        !command) return;
    bool remember_area = s->mode != 1 && s->mode != 3 && s->mode != 4;
    if (remember && remember_area && s->action != SHOT_ANNOTATE && s->action != SHOT_COLOR && s->action != SHOT_TEXT_COLOR) {
        wchar_t ini[4096], value[80];
        if (shot_ini(ini, ARRAYSIZE(ini))) {
            swprintf(value, ARRAYSIZE(value), L"%d,%d,%d,%d", x, y, w, h);
            WritePrivateProfileStringW(L"Capture", L"LastRegion", value, ini);
        }
    }
    const uint32_t *src = s->original.pixels + (size_t)area.top*s->w + area.left;
    if (s->mark.copy_only) {
        // Explicit Copy completes here. A waiting workflow sees a canceled
        // selector and must not save, pin or publish the image a second time.
        shot_copy(owner, s, area);
        if (shot_pipe && shot_result.kind == PP_EV_SCREENSHOT) shot_result.kind = PP_EV_SHOT_CANCELLED;
    } else if (shot_pipe) {
        int32_t header[] = {x,y,w,h,(int32_t)s->action};
        if (!shot_write(header, sizeof(header))) return;
        for (int row = 0; row < h; ++row)
            if (!shot_write(src + (size_t)row*s->w, (DWORD)w*4)) return;
        shot_sent = true;
        shot_result.kind = PP_EV_SHOT_CANCELLED;
    } else if (s->tool || s->action || s->workflow) {
        if (studio_frame(command, src, s->w, x, y, w, h, true))
            shot_result.kind = PP_EV_SHOT_CANCELLED;
    } else
        shot_copy(owner, s, area);
}
