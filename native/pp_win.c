#include "pp_win.h"
// Blood's Windows linker reads COFF directives. Keep main(argc, argv) for
// Explorer commands but let Windows start the process without a console.
#if !defined(PP_SESSION_TEST)
__asm__(".section .drectve\n"
        ".ascii \" -subsystem:windows -entry:mainCRTStartup -defaultlib:app.res \"\n"
        ".text");
#endif
#include "pp_icon_data.h"

#include <windows.h>
#include <shellapi.h>
#include <commdlg.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shlguid.h>
#include <dwmapi.h>
#include <stdbool.h>
#include <wchar.h>
#include "updates.h"
#include <stdlib.h>
#include <string.h>
#include "explorer.h"
#include "associations.h"
#include "previews.h"
#include "thumbnail_refresh.h"
#include "codecs.h"
#include "record_frame.h"

// Synthetic input marker stamped on SendInput events so LL hooks ignore our own Ctrl+V.
#define PP_SYNTHETIC_TAG 0x50504153ULL

// Modifier bitmask matching src/config.blood.
#define PP_MOD_CTRL  1u
#define PP_MOD_ALT   2u
#define PP_MOD_SHIFT 4u
#define PP_MOD_WIN   8u

// Mouse button bitmask matching src/config.blood.
#define PP_MOUSE_L  1u
#define PP_MOUSE_R  2u
#define PP_MOUSE_M  4u
#define PP_MOUSE_X1 8u
#define PP_MOUSE_X2 16u

// Window messages and timer IDs for the hidden tray/IPC/hook window.
#define PP_WM_TRAY        (WM_APP + 1)
#define PP_WM_SET_HOTKEYS (WM_APP + 2)
#define PP_WM_SET_RECORD  (WM_APP + 3)
#define PP_WM_SHUTDOWN    (WM_APP + 4)
#define PP_WM_SYNC_MOUSE  (WM_APP + 5)

#define PP_TIMER_MOD_RECORD 1u
#define PP_TIMER_TRAY_LEFT  2u

// Shared with tray_click_mask in Blood. Zero always requests the menu.
enum { TRAY_LEFT = 1, TRAY_DOUBLE = 2, TRAY_MIDDLE = 4, TRAY_RIGHT = 8 };
static LONG tray_clicks = TRAY_DOUBLE | TRAY_RIGHT;
static bool tray_left_pending, tray_skip_left_up;
static POINT tray_left_point;

#define PP_COPYDATA_CMD 0x5050434DuLL

#define PP_MAX_HOTKEYS 128u
#define PP_EV_QUEUE_CAP 128u
#include "studio.h"
#include "studio_ui.h"
#include "blood_paint_host.h"
#include "blood_menu.h"
#include "screenshot.h"

static const wchar_t *kMutexName = L"Local\\Picarina_SingleInstance_v1";
static const wchar_t *kWindowClass = L"PicarinaIpcWindow";
static const wchar_t *kRunKeyPath = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t *kRunValueName = L"Picarina";
static const wchar_t *kUserShellFolders = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders";
static const wchar_t *kDownloadsGuid = L"{374DE290-123F-4565-9164-39C4925E467B}";
static const wchar_t *kCurrentVersionKey = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";

enum { PP_SHORTCUT_CHOOSER = 1, PP_SHORTCUT_SCREENSHOT = 2 };

typedef struct {
    uint64_t id;
    uint8_t mods;
    uint8_t mouse_mask;
    uint8_t modifiers_only;
    uint8_t shortcut_mode;
    uint16_t vk;
    bool registered;
} pp_hotkey_t;

typedef struct {
    uint64_t kind;
    uint64_t a;
    uint64_t b;
    uint64_t c;
    uint64_t d;
    uint8_t *payload;
    size_t payload_len;
} pp_event_t;

static HANDLE g_single_mutex = NULL;

static CRITICAL_SECTION g_lock;
static bool g_lock_ready = false;

static HANDLE g_thread = NULL;
static HANDLE g_ready_evt = NULL;
static HWND g_hwnd = NULL;
static HHOOK g_kbd_hook = NULL;
static HHOOK g_mouse_hook = NULL;
static HICON g_tray_icon = NULL;
static HICON g_win_icon_small = NULL;
static HICON g_win_icon_big = NULL;
static HWND g_settings_hwnd = NULL;
// The settings window and event poller share the UI thread. Keep only the
// latest drop, and retain the handle if Blood needs a larger UTF-8 buffer.
static HDROP g_image_drop = NULL;
#include "drop_target.h"
static WNDPROC g_orig_settings_wndproc = NULL;
// Updated on the settings window thread after layout. Button x bounds
// are relative to the right edge so they follow live resizing.
static float g_drag_bottom;
static float g_drag_buttons[5][4];
static size_t g_drag_count;
static bool g_tray_added = false;
static bool g_inited = false;

static pp_event_t g_queue[PP_EV_QUEUE_CAP];
static size_t g_q_head = 0u;
static size_t g_q_tail = 0u;
static size_t g_q_count = 0u;

static pp_hotkey_t g_hotkeys[PP_MAX_HOTKEYS];
static size_t g_hotkey_count = 0u;

// Hook-thread-only input state.
static uint8_t g_mods = 0u;
static uint8_t g_mouse_mask = 0u;
static uint64_t g_active_binding_id = 0u;
static uint16_t g_active_vk = 0u;
static uint8_t g_active_mouse = 0u;
static uint8_t g_mod_only_candidate = 0u;
static uint16_t g_last_fired_vk = 0u;
static volatile LONG g_last_fired_vk_shared = 0;

// Hook-thread-only recording state.
static bool g_recording = false;
static bool g_mod_timer_running = false;
static ULONGLONG g_mod_hold_start_tick = 0uLL;
static uint8_t g_mod_hold_mods = 0u;
static uint8_t g_record_mouse_peak = 0u;
static uint8_t g_record_mouse_mods = 0u;

// ---- UTF-8 / UTF-16 helpers ----

static wchar_t *utf8_to_wide_alloc(const uint8_t *src, size_t len) {
    if (!src || len == 0u) {
        wchar_t *empty = (wchar_t *)calloc(1u, sizeof(wchar_t));
        return empty;
    }
    int needed = MultiByteToWideChar(CP_UTF8, 0u, (const char *)src, (int)len, NULL, 0);
    if (needed <= 0) {
        return NULL;
    }
    wchar_t *out = (wchar_t *)malloc(((size_t)needed + 1u) * sizeof(wchar_t));
    if (!out) {
        return NULL;
    }
    MultiByteToWideChar(CP_UTF8, 0u, (const char *)src, (int)len, out, needed);
    out[needed] = L'\0';
    return out;
}

static int64_t copy_wide_to_utf8_buf(const wchar_t *src, uint8_t *buf, size_t buf_cap) {
    if (!src || src[0] == L'\0') {
        return 0;
    }
    int needed = WideCharToMultiByte(CP_UTF8, 0u, src, -1, NULL, 0, NULL, NULL);
    if (needed <= 1) {
        return 0;
    }
    size_t byte_len = (size_t)(needed - 1);
    if (!buf || buf_cap < byte_len) {
        return -(int64_t)byte_len;
    }
    WideCharToMultiByte(CP_UTF8, 0u, src, (int)wcslen(src), (char *)buf, (int)buf_cap, NULL, NULL);
    return (int64_t)byte_len;
}

static int64_t copy_bytes_to_buf(const uint8_t *src, size_t len, uint8_t *buf, size_t buf_cap) {
    if (len == 0u) {
        return 0;
    }
    if (!buf || buf_cap < len) {
        return -(int64_t)len;
    }
    memcpy(buf, src, len);
    return (int64_t)len;
}

#include "session.h"

// ---- Event ring buffer ----

static void push_event(uint64_t kind, uint64_t a, uint64_t b, uint64_t c, uint64_t d, const uint8_t *payload, size_t len) {
    if (!g_lock_ready || len > PP_SESSION_CAP) {
        return;
    }
    uint8_t *copy = NULL;
    if (payload && len > 0u) {
        copy = (uint8_t *)malloc(len);
        if (!copy) {
            return;
        }
        memcpy(copy, payload, len);
    }
    EnterCriticalSection(&g_lock);
    if (g_q_count == PP_EV_QUEUE_CAP) {
        // Drop oldest event to avoid blocking hook thread.
        free(g_queue[g_q_head].payload);
        g_queue[g_q_head].payload = NULL;
        g_q_head = (g_q_head + 1u) % PP_EV_QUEUE_CAP;
        g_q_count--;
    }
    pp_event_t *slot = &g_queue[g_q_tail];
    slot->kind = kind;
    slot->a = a;
    slot->b = b;
    slot->c = c;
    slot->d = d;
    slot->payload = copy;
    slot->payload_len = len;
    g_q_tail = (g_q_tail + 1u) % PP_EV_QUEUE_CAP;
    g_q_count++;
    SetEvent(queue_ready);
    LeaveCriticalSection(&g_lock);
}

static void clear_queue(void) {
    if (!g_lock_ready) {
        return;
    }
    EnterCriticalSection(&g_lock);
    for (size_t i = 0u; i < PP_EV_QUEUE_CAP; i++) {
        free(g_queue[i].payload);
        g_queue[i].payload = NULL;
        g_queue[i].payload_len = 0u;
    }
    g_q_head = 0u;
    g_q_tail = 0u;
    g_q_count = 0u;
    LeaveCriticalSection(&g_lock);
}

// ---- Real Picarina HICON generator (embedded from assets) ----

static HICON create_icon_from_bgra(const uint8_t *bgra, int dim) {
    BITMAPV5HEADER bi;
    memset(&bi, 0, sizeof(bi));
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = dim;
    bi.bV5Height = -dim;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000u;
    bi.bV5GreenMask = 0x0000FF00u;
    bi.bV5BlueMask = 0x000000FFu;
    bi.bV5AlphaMask = 0xFF000000u;

    void *bits = NULL;
    HDC hdc = GetDC(NULL);
    HBITMAP hbm_color = CreateDIBSection(hdc, (BITMAPINFO *)&bi, DIB_RGB_COLORS, &bits, NULL, 0u);
    ReleaseDC(NULL, hdc);
    if (!hbm_color || !bits) {
        if (hbm_color) {
            DeleteObject(hbm_color);
        }
        return LoadIconW(NULL, IDI_APPLICATION);
    }
    memcpy(bits, bgra, (size_t)dim * (size_t)dim * 4u);
    HBITMAP hbm_mask = CreateBitmap(dim, dim, 1u, 1u, NULL);
    ICONINFO ii;
    memset(&ii, 0, sizeof(ii));
    ii.fIcon = TRUE;
    ii.hbmMask = hbm_mask;
    ii.hbmColor = hbm_color;
    HICON icon = CreateIconIndirect(&ii);
    if (hbm_mask) DeleteObject(hbm_mask);
    DeleteObject(hbm_color);
    return icon ? icon : LoadIconW(NULL, IDI_APPLICATION);
}

static HICON app_icon(int size) {
    HICON icon = (HICON)LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1),
                                   IMAGE_ICON, size, size, LR_DEFAULTCOLOR);
    if (icon) return icon;
    return size > 32 ? create_icon_from_bgra(PP_ICON_64_BGRA, 64)
                     : create_icon_from_bgra(PP_ICON_32_BGRA, 32);
}

// Keep a single Explorer icon group. The tray has its own full-bleed artwork.
static HICON tray_icon(int size) {
    HMODULE module = GetModuleHandleW(NULL);
    HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(size), RT_RCDATA);
    if (!resource) resource = FindResourceW(module, MAKEINTRESOURCEW(80), RT_RCDATA);
    if (resource) {
        HGLOBAL data = LoadResource(module, resource);
        BYTE *png = data ? LockResource(data) : NULL;
        if (png) {
            HICON icon = CreateIconFromResourceEx(png, SizeofResource(module, resource),
                                                  TRUE, 0x00030000, size, size, LR_DEFAULTCOLOR);
            if (icon) return icon;
        }
    }
    return app_icon(size);
}

static void set_window_icons(HWND hwnd) {
    UINT dpi = GetDpiForWindow(hwnd);
    if (!g_win_icon_small) g_win_icon_small = app_icon(GetSystemMetricsForDpi(SM_CXSMICON, dpi));
    if (!g_win_icon_big) g_win_icon_big = app_icon(GetSystemMetricsForDpi(SM_CXICON, dpi));
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_win_icon_small);
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_win_icon_big);
}

// ---- Hotkey & recording logic (runs on hook thread) ----

// Only real hook presses add modifiers. Recheck held keys to recover from
// missed releases, including while recording with no new keyboard events.
// The current hook event precedes the GetAsyncKeyState update for its key.
static uint8_t refresh_mods_with_event(DWORD vk, bool is_down) {
    static const struct { uint8_t bit, left, right, generic; } keys[] = {
        {PP_MOD_CTRL, VK_LCONTROL, VK_RCONTROL, VK_CONTROL},
        {PP_MOD_ALT, VK_LMENU, VK_RMENU, VK_MENU},
        {PP_MOD_SHIFT, VK_LSHIFT, VK_RSHIFT, VK_SHIFT},
        {PP_MOD_WIN, VK_LWIN, VK_RWIN, 0},
    };
    uint8_t event_bit = 0;
    for (size_t i = 0; i < ARRAYSIZE(keys); ++i) {
        uint8_t bit = keys[i].bit;
        DWORD left = keys[i].left, right = keys[i].right;
        bool current = vk == left || vk == right || (vk && vk == keys[i].generic);
        if (current) {
            event_bit = bit;
            if (is_down) {
                g_mods |= bit;
                continue;
            }
        }
        if (!(g_mods & bit)) continue;
        if (vk != left && GetAsyncKeyState(left) < 0) continue;
        if (vk != right && GetAsyncKeyState(right) < 0) continue;
        g_mods &= (uint8_t)~bit;
        if (!current) g_mod_only_candidate = 0;
    }
    return event_bit;
}

static void stop_mod_timer(void) {
    if (g_mod_timer_running && g_hwnd) {
        KillTimer(g_hwnd, PP_TIMER_MOD_RECORD);
    }
    g_mod_timer_running = false;
    g_mod_hold_start_tick = 0uLL;
    g_mod_hold_mods = 0u;
}

static void update_mod_record_timer(void) {
    if (!g_recording || g_mouse_mask != 0u || g_record_mouse_peak != 0u) {
        stop_mod_timer();
        return;
    }
    if (g_mods == 0u) {
        if (g_mod_timer_running) {
            stop_mod_timer();
            push_event(PP_EV_RECORD_LIVE, 0uLL, 0uLL, 0uLL, 0uLL, NULL, 0u);
        }
        return;
    }
    if (!g_mod_timer_running || g_mod_hold_mods != g_mods) {
        g_mod_hold_mods = g_mods;
        g_mod_hold_start_tick = GetTickCount64();
        if (!g_mod_timer_running && g_hwnd) {
            SetTimer(g_hwnd, PP_TIMER_MOD_RECORD, 50u, NULL);
            g_mod_timer_running = true;
        }
        push_event(PP_EV_RECORD_LIVE, (uint64_t)g_mods, 0uLL, 0uLL, 0uLL, NULL, 0u);
    }
}

static int count_bits(uint8_t v) {
    int c = 0;
    while (v != 0u) {
        c += (int)(v & 1u);
        v = (uint8_t)(v >> 1u);
    }
    return c;
}

static void end_shortcut_recording(void) {
    g_recording = false;
    // Finish the current hook callback first. A new recording or binding
    // change can arrive before this message, so recheck on the tray thread.
    if (g_hwnd) PostMessageW(g_hwnd, PP_WM_SYNC_MOUSE, 0, 0);
}

static LRESULT CALLBACK kbd_hook_proc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode < 0) {
        return CallNextHookEx(g_kbd_hook, nCode, wParam, lParam);
    }
    const KBDLLHOOKSTRUCT *kb = (const KBDLLHOOKSTRUCT *)lParam;
    if ((kb->flags & LLKHF_INJECTED) != 0u || kb->dwExtraInfo == PP_SYNTHETIC_TAG) {
        return CallNextHookEx(g_kbd_hook, nCode, wParam, lParam);
    }
    bool is_down = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
    bool is_up = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
    if (!is_down && !is_up) {
        return CallNextHookEx(g_kbd_hook, nCode, wParam, lParam);
    }

    uint8_t mod_bit = refresh_mods_with_event(kb->vkCode, is_down);

    if (g_recording) {
        if (mod_bit != 0u) {
            update_mod_record_timer();
            return CallNextHookEx(g_kbd_hook, nCode, wParam, lParam);
        }
        if (is_down) {
            stop_mod_timer();
            g_record_mouse_peak = 0u;
            if (kb->vkCode == VK_ESCAPE && g_mods == 0u) {
                end_shortcut_recording();
                push_event(PP_EV_RECORD_CANCELLED, 0uLL, 0uLL, 0uLL, 0uLL, NULL, 0u);
                return 1;
            }
            uint8_t captured_mods = g_mods;
            uint16_t captured_vk = (uint16_t)kb->vkCode;
            end_shortcut_recording();
            push_event(PP_EV_RECORD_CAPTURED, (uint64_t)captured_mods, (uint64_t)captured_vk, 0uLL, 0uLL, NULL, 0u);
            return 1;
        }
        return CallNextHookEx(g_kbd_hook, nCode, wParam, lParam);
    }

    // Normal mode.
    if (mod_bit != 0u) {
        if (is_down) {
            if (g_mouse_mask == 0u) {
                g_mod_only_candidate = g_mods;
            }
        } else {
            if (g_mods == 0u && g_mod_only_candidate != 0u) {
                uint8_t rel_mods = g_mod_only_candidate;
                g_mod_only_candidate = 0u;
                for (size_t i = 0u; i < g_hotkey_count; i++) {
                    const pp_hotkey_t *hk = &g_hotkeys[i];
                    if (hk->modifiers_only != 0u && hk->mods == rel_mods) {
                        g_last_fired_vk = 0u;
                        InterlockedExchange(&g_last_fired_vk_shared, 0);
                        push_event(PP_EV_HOTKEY_FIRED, hk->id, 0uLL, 0uLL, 0uLL, NULL, 0u);
                        break;
                    }
                }
            }
        }
        return CallNextHookEx(g_kbd_hook, nCode, wParam, lParam);
    }

    // Non-modifier key: cancel any modifier-only chord candidate.
    if (is_down) {
        g_mod_only_candidate = 0u;
        uint16_t vk = (uint16_t)kb->vkCode;
        for (size_t i = 0u; i < g_hotkey_count; i++) {
            const pp_hotkey_t *hk = &g_hotkeys[i];
            if (hk->modifiers_only == 0u && hk->mouse_mask == 0u && hk->vk == vk && hk->mods == g_mods) {
                if (hk->registered) break; // WM_HOTKEY owns this chord.
                bool is_repeat = (g_active_binding_id == hk->id && g_active_vk == vk);
                if (!is_repeat || hk->shortcut_mode == PP_SHORTCUT_CHOOSER) {
                    g_active_binding_id = hk->id;
                    g_active_vk = vk;
                    g_active_mouse = 0u;
                    g_last_fired_vk = vk;
                    InterlockedExchange(&g_last_fired_vk_shared, (LONG)vk);
                    push_event(PP_EV_HOTKEY_FIRED, hk->id, 0uLL, 0uLL, 0uLL, NULL, 0u);
                }
                // A user-assigned Print Screen must not also replace our image
                // with the Windows screenshot when RegisterHotKey was unavailable.
                if (vk == VK_SNAPSHOT && hk->shortcut_mode == PP_SHORTCUT_SCREENSHOT) return 1;
                // Swallow Alt+Space so the Windows system menu does not pop up.
                if (hk->mods == PP_MOD_ALT && hk->vk == VK_SPACE) {
                    return 1;
                }
                break;
            }
        }
    } else if (is_up) {
        uint16_t vk = (uint16_t)kb->vkCode;
        if (g_active_vk == vk) {
            g_active_binding_id = 0u;
            g_active_vk = 0u;
        }
    }

    return CallNextHookEx(g_kbd_hook, nCode, wParam, lParam);
}

static uint8_t mouse_msg_to_bit(WPARAM wParam, DWORD mouseData, bool *out_down) {
    switch (wParam) {
        case WM_LBUTTONDOWN: *out_down = true; return PP_MOUSE_L;
        case WM_LBUTTONUP:   *out_down = false; return PP_MOUSE_L;
        case WM_RBUTTONDOWN: *out_down = true; return PP_MOUSE_R;
        case WM_RBUTTONUP:   *out_down = false; return PP_MOUSE_R;
        case WM_MBUTTONDOWN: *out_down = true; return PP_MOUSE_M;
        case WM_MBUTTONUP:   *out_down = false; return PP_MOUSE_M;
        case WM_XBUTTONDOWN:
            *out_down = true;
            return (HIWORD(mouseData) == XBUTTON1) ? PP_MOUSE_X1 :
                   ((HIWORD(mouseData) == XBUTTON2) ? PP_MOUSE_X2 : 0u);
        case WM_XBUTTONUP:
            *out_down = false;
            return (HIWORD(mouseData) == XBUTTON1) ? PP_MOUSE_X1 :
                   ((HIWORD(mouseData) == XBUTTON2) ? PP_MOUSE_X2 : 0u);
        default:
            return 0u;
    }
}

static LRESULT CALLBACK mouse_hook_proc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode < 0) {
        return CallNextHookEx(g_mouse_hook, nCode, wParam, lParam);
    }
    const MSLLHOOKSTRUCT *ms = (const MSLLHOOKSTRUCT *)lParam;
    if ((ms->flags & LLMHF_INJECTED) != 0u || ms->dwExtraInfo == PP_SYNTHETIC_TAG) {
        return CallNextHookEx(g_mouse_hook, nCode, wParam, lParam);
    }
    bool is_down = false;
    uint8_t bit = mouse_msg_to_bit(wParam, ms->mouseData, &is_down);
    if (bit == 0u) {
        return CallNextHookEx(g_mouse_hook, nCode, wParam, lParam);
    }

    refresh_mods_with_event(0, false);
    if (is_down) {
        g_mouse_mask |= bit;
    } else {
        g_mouse_mask &= (uint8_t)(~bit);
    }

    if (g_recording) {
        // The recorder and settings live in separate processes. Let plain
        // clicks reach the editor controls without capturing Mouse L.
        if (bit == PP_MOUSE_L && !g_mods && !g_record_mouse_peak) {
            HWND root = GetAncestor(WindowFromPoint(ms->pt), GA_ROOT);
            if (root && GetPropW(root, L"Picarina.Settings"))
                return CallNextHookEx(g_mouse_hook, nCode, wParam, lParam);
        }
        // Ignore releases from before arming without delaying new presses.
        if (!is_down && !g_record_mouse_peak) {
            return CallNextHookEx(g_mouse_hook, nCode, wParam, lParam);
        }
        stop_mod_timer();
        if (is_down) {
            if (g_record_mouse_peak == 0u) {
                g_record_mouse_mods = g_mods;
            }
            if ((g_record_mouse_peak & bit) == 0u && count_bits(g_record_mouse_peak) < 2) {
                g_record_mouse_peak |= bit;
            }
            push_event(PP_EV_RECORD_LIVE, (uint64_t)g_record_mouse_mods, 0uLL, (uint64_t)g_record_mouse_peak, 0uLL, NULL, 0u);
        } else {
            if (g_mouse_mask == 0u && g_record_mouse_peak != 0u) {
                uint8_t captured_mods = g_record_mouse_mods;
                uint8_t captured_mouse = g_record_mouse_peak;
                g_record_mouse_peak = 0u;
                g_record_mouse_mods = 0u;
                end_shortcut_recording();
                push_event(PP_EV_RECORD_CAPTURED, (uint64_t)captured_mods, 0uLL, (uint64_t)captured_mouse, 0uLL, NULL, 0u);
            }
        }
        return CallNextHookEx(g_mouse_hook, nCode, wParam, lParam);
    }

    // Normal mode.
    if (is_down) {
        g_mod_only_candidate = 0u;
        for (size_t i = 0u; i < g_hotkey_count; i++) {
            const pp_hotkey_t *hk = &g_hotkeys[i];
            if (hk->modifiers_only == 0u && hk->mouse_mask != 0u && hk->mouse_mask == g_mouse_mask && hk->mods == g_mods) {
                bool is_repeat = (g_active_binding_id == hk->id && g_active_mouse == g_mouse_mask);
                if (!is_repeat || hk->shortcut_mode == PP_SHORTCUT_CHOOSER) {
                    g_active_binding_id = hk->id;
                    g_active_vk = 0u;
                    g_active_mouse = g_mouse_mask;
                    g_last_fired_vk = 0u;
                    InterlockedExchange(&g_last_fired_vk_shared, 0);
                    push_event(PP_EV_HOTKEY_FIRED, hk->id, 0uLL, 0uLL, 0uLL, NULL, 0u);
                }
                break;
            }
        }
    } else {
        if (g_active_mouse != 0u && (g_mouse_mask & g_active_mouse) != g_active_mouse) {
            g_active_binding_id = 0u;
            g_active_mouse = 0u;
        }
    }

    return CallNextHookEx(g_mouse_hook, nCode, wParam, lParam);
}

// ---- Hidden tray / IPC window procedure ----

// WH_MOUSE_LL wakes the tray thread on every pointer movement, even if we
// only care about clicks. A click also cancels a modifier-only candidate.
static void sync_mouse_hook(void) {
    bool need = g_recording;
    for (size_t i = 0; !need && i < g_hotkey_count; ++i)
        need = g_hotkeys[i].mouse_mask || g_hotkeys[i].modifiers_only;
    if (need && !g_mouse_hook) {
        g_mouse_hook = SetWindowsHookExW(WH_MOUSE_LL, mouse_hook_proc, GetModuleHandleW(NULL), 0);
    } else if (!need && g_mouse_hook && UnhookWindowsHookEx(g_mouse_hook)) {
        g_mouse_hook = NULL;
        g_mouse_mask = 0;
        if (g_active_mouse) {
            g_active_binding_id = 0;
            g_active_mouse = 0;
        }
    }
}

// A registered shortcut lets the chooser or capture overlay take focus.
// Keep hook dispatch for mouse chords, modifier-only triggers and unavailable shortcuts.
static void unregister_shortcuts(HWND hwnd) {
    for (size_t i = 0; i < g_hotkey_count; ++i) {
        if (g_hotkeys[i].registered) UnregisterHotKey(hwnd, (int)i);
    }
}

static UINT win_hotkey_mods(uint8_t mods) {
    return ((mods & PP_MOD_CTRL) ? MOD_CONTROL : 0u) |
           ((mods & PP_MOD_ALT) ? MOD_ALT : 0u) |
           ((mods & PP_MOD_SHIFT) ? MOD_SHIFT : 0u) |
           ((mods & PP_MOD_WIN) ? MOD_WIN : 0u);
}

int32_t pp_win_set_tray_clicks(uint32_t mask) {
    if (in_session) return session_call(SESSION_TRAY_CLICKS, (int)mask) && session->result;
    InterlockedExchange(&tray_clicks, (LONG)mask);
    return 1;
}

static void emit_tray_click(unsigned click, POINT pt) {
    push_event(PP_EV_TRAY_CLICK, (uint32_t)pt.x, (uint32_t)pt.y, 0, click, NULL, 0);
}

static void tray_mouse(HWND hwnd, LPARAM message, POINT pt, bool shift) {
    LONG enabled = InterlockedCompareExchange(&tray_clicks, 0, 0);
    switch (message) {
    case WM_LBUTTONDOWN:
        tray_skip_left_up = false;
        break;
    case WM_LBUTTONDBLCLK:
        if (enabled & TRAY_DOUBLE) {
            KillTimer(hwnd, PP_TIMER_TRAY_LEFT);
            tray_left_pending = false;
            tray_skip_left_up = true;
            emit_tray_click(TRAY_DOUBLE, pt);
        }
        break;
    case WM_LBUTTONUP:
        if (tray_skip_left_up) { tray_skip_left_up = false; break; }
        if (!(enabled & TRAY_LEFT)) break;
        // Only wait for a second press when it has a distinct binding.
        if ((enabled & TRAY_DOUBLE) && SetTimer(hwnd, PP_TIMER_TRAY_LEFT, GetDoubleClickTime(), NULL)) {
            tray_left_pending = true;
            tray_left_point = pt;
        } else emit_tray_click(TRAY_LEFT, pt);
        break;
    case WM_MBUTTONUP:
        if (enabled & TRAY_MIDDLE) emit_tray_click(TRAY_MIDDLE, pt);
        break;
    case WM_RBUTTONUP:
        if (shift || (enabled & TRAY_RIGHT)) emit_tray_click(shift ? 0 : TRAY_RIGHT, pt);
        break;
    case WM_CONTEXTMENU:
        emit_tray_click(0, pt);
        break;
    }
}

static LRESULT CALLBACK tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_HOTKEY: {
            if (g_recording || wParam >= g_hotkey_count) return 0;
            const pp_hotkey_t *hk = &g_hotkeys[wParam];
            if (!hk->registered || hk->vk != HIWORD(lParam) || win_hotkey_mods(hk->mods) != LOWORD(lParam)) return 0;
            InterlockedExchange(&g_last_fired_vk_shared, hk->vk);
            push_event(PP_EV_HOTKEY_FIRED, hk->id, 0uLL, 0uLL, 0uLL, NULL, 0u);
            return 0;
        }
        case PP_WM_TRAY: {
            if (lParam == WM_MOUSEMOVE) return 0;
            POINT pt = {0};
            GetCursorPos(&pt);
            tray_mouse(hwnd, lParam, pt, GetAsyncKeyState(VK_SHIFT) < 0);
            return 0;
        }

        case WM_COPYDATA: {
            const COPYDATASTRUCT *cds = (const COPYDATASTRUCT *)lParam;
            if (cds && cds->dwData == PP_COPYDATA_CMD && cds->lpData &&
                cds->cbData > 0u && cds->cbData <= PP_SESSION_CAP) {
                push_event(PP_EV_IPC_COMMAND, 0uLL, 0uLL, 0uLL, 0uLL, (const uint8_t *)cds->lpData, (size_t)cds->cbData);
                return TRUE;
            }
            return FALSE;
        }

        case WM_TIMER:
            if (wParam == PP_TIMER_TRAY_LEFT) {
                KillTimer(hwnd, PP_TIMER_TRAY_LEFT);
                if (tray_left_pending) emit_tray_click(TRAY_LEFT, tray_left_point);
                tray_left_pending = false;
                return 0;
            }
            if (wParam == PP_TIMER_MOD_RECORD && g_recording && g_mod_timer_running) {
                refresh_mods_with_event(0, false);
                if (g_mods != g_mod_hold_mods) {
                    update_mod_record_timer();
                    return 0;
                }
                ULONGLONG elapsed = GetTickCount64() - g_mod_hold_start_tick;
                if (elapsed >= 1000uLL) {
                    uint8_t captured_mods = g_mod_hold_mods;
                    stop_mod_timer();
                    end_shortcut_recording();
                    push_event(PP_EV_RECORD_CAPTURED, (uint64_t)captured_mods, 0uLL, 0uLL, 1uLL, NULL, 0u);
                } else {
                    push_event(PP_EV_RECORD_LIVE, (uint64_t)g_mod_hold_mods, 0uLL, 0uLL, (uint64_t)elapsed, NULL, 0u);
                }
            }
            return 0;

        case PP_WM_SET_HOTKEYS: {
            pp_hotkey_t *arr = (pp_hotkey_t *)lParam;
            size_t cnt = (size_t)wParam;
            if (cnt > PP_MAX_HOTKEYS) cnt = PP_MAX_HOTKEYS;
            unregister_shortcuts(hwnd);
            g_hotkey_count = cnt;
            if (arr && cnt > 0u) {
                memcpy(g_hotkeys, arr, cnt * sizeof(pp_hotkey_t));
                for (size_t i = 0; i < cnt; ++i) {
                    pp_hotkey_t *hk = &g_hotkeys[i];
                    if (!hk->shortcut_mode || hk->modifiers_only || hk->mouse_mask || !hk->vk) continue;
                    if (!hk->mods && !(hk->shortcut_mode == PP_SHORTCUT_SCREENSHOT && hk->vk == VK_SNAPSHOT)) continue;
                    // Never register the app's own synthetic paste chord.
                    if (hk->mods == PP_MOD_CTRL && hk->vk == 'V') continue;
                    UINT mods = win_hotkey_mods(hk->mods);
                    if (hk->shortcut_mode == PP_SHORTCUT_SCREENSHOT) mods |= MOD_NOREPEAT;
                    hk->registered = RegisterHotKey(hwnd, (int)i, mods, hk->vk) != FALSE;
                }
            }
            free(arr);
            sync_mouse_hook();
            return 0;
        }

        case PP_WM_SYNC_MOUSE:
            sync_mouse_hook();
            return 0;

        case PP_WM_SET_RECORD: {
            bool en = (wParam != 0u);
            if (en) refresh_mods_with_event(0, false);
            g_recording = en;
            g_record_mouse_peak = 0u;
            g_record_mouse_mods = 0u;
            g_mod_only_candidate = 0u;
            g_active_binding_id = 0u;
            g_active_vk = 0u;
            g_active_mouse = 0u;
            stop_mod_timer();
            sync_mouse_hook();
            return 0;
        }

        case PP_WM_SHUTDOWN:
            PostQuitMessage(0);
            return 0;

        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

static DWORD WINAPI win_thread_proc(LPVOID param) {
    (void)param;
    HINSTANCE hinst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = tray_wnd_proc;
    wc.hInstance = hinst;
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);

    g_hwnd = CreateWindowExW(
        0u,
        kWindowClass,
        L"PicarinaIpc",
        WS_OVERLAPPED,
        0, 0, 0, 0,
        NULL,
        NULL,
        hinst,
        NULL
    );

    if (g_hwnd) {
        g_tray_icon = tray_icon(GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem()));
        NOTIFYICONDATAW nid;
        memset(&nid, 0, sizeof(nid));
        nid.cbSize = sizeof(nid);
        nid.hWnd = g_hwnd;
        nid.uID = 1u;
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = PP_WM_TRAY;
        nid.hIcon = g_tray_icon;
        wcscpy_s(nid.szTip, sizeof(nid.szTip) / sizeof(nid.szTip[0]), L"Picarina");
        g_tray_added = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;

        g_kbd_hook = SetWindowsHookExW(WH_KEYBOARD_LL, kbd_hook_proc, hinst, 0u);
    }

    if (g_ready_evt) {
        SetEvent(g_ready_evt);
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0u, 0u) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_kbd_hook) {
        UnhookWindowsHookEx(g_kbd_hook);
        g_kbd_hook = NULL;
    }
    if (g_mouse_hook) {
        UnhookWindowsHookEx(g_mouse_hook);
        g_mouse_hook = NULL;
    }
    if (g_tray_added && g_hwnd) {
        NOTIFYICONDATAW nid;
        memset(&nid, 0, sizeof(nid));
        nid.cbSize = sizeof(nid);
        nid.hWnd = g_hwnd;
        nid.uID = 1u;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        g_tray_added = false;
    }
    if (g_tray_icon) {
        DestroyIcon(g_tray_icon);
        g_tray_icon = NULL;
    }
    if (g_hwnd) {
        unregister_shortcuts(g_hwnd);
        DestroyWindow(g_hwnd);
        g_hwnd = NULL;
    }
    UnregisterClassW(kWindowClass, hinst);
    return 0u;
}

// ---- Public FFI functions ----

int32_t pp_win_try_become_primary(void) {
    if (g_single_mutex) {
        return 1;
    }
    HANDLE h = CreateMutexW(NULL, FALSE, kMutexName);
    if (!h) {
        return 0;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(h);
        return 0;
    }
    g_single_mutex = h;
    return 1;
}

int32_t pp_win_tool_worker(void) {
    // The parent only sees CreateProcess succeed. Report a startup failure
    // through the tray even if the tool DLL or its dialog service is unavailable.
    int32_t status = -1;
    if (InitOnceExecuteOnce(&codec_once, load_codecs, NULL, NULL) && tool_run)
        status = tool_run(pp_win_send_ipc);
    if (status < 0) {
        static const uint8_t failure[] = "tool-failed";
        pp_win_send_ipc(failure, sizeof(failure) - 1);
    }
    return status > 0;
}

int32_t pp_win_send_ipc(const uint8_t *msg, size_t len) {
    if (!msg || len == 0u || len > PP_SESSION_CAP) {
        return 0;
    }
    if (g_inited) {
        push_event(PP_EV_IPC_COMMAND, 0, 0, 0, 0, msg, len);
        return 1;
    }
    HWND target = FindWindowW(kWindowClass, NULL);
    // Explorer may start several clients before the first one creates the tray window.
    for (int i = 0; !target && i < 50 && (len >= 13 && !memcmp(msg, "convert-file\t", 13)); ++i) {
        Sleep(20);
        target = FindWindowW(kWindowClass, NULL);
    }
    if (!target) {
        return 0;
    }
    COPYDATASTRUCT cds;
    cds.dwData = PP_COPYDATA_CMD;
    cds.cbData = (DWORD)len;
    cds.lpData = (PVOID)msg;
    DWORD_PTR result = 0u;
    LRESULT ok = SendMessageTimeoutW(
        target,
        WM_COPYDATA,
        0u,
        (LPARAM)&cds,
        SMTO_ABORTIFHUNG,
        3000u,
        &result
    );
    return ok != 0 ? 1 : 0;
}

int32_t pp_win_init(void) {
    if (g_inited) {
        return 1;
    }
    if (!session_init()) {
        session_close();
        return 0;
    }
    InitializeCriticalSection(&g_lock);
    g_lock_ready = true;
    g_ready_evt = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_thread = CreateThread(NULL, 0u, win_thread_proc, NULL, 0u, NULL);
    if (!g_thread) {
        if (g_ready_evt) {
            CloseHandle(g_ready_evt);
            g_ready_evt = NULL;
        }
        DeleteCriticalSection(&g_lock);
        g_lock_ready = false;
        session_close();
        return 0;
    }
    if (g_ready_evt) {
        WaitForSingleObject(g_ready_evt, 5000u);
        CloseHandle(g_ready_evt);
        g_ready_evt = NULL;
    }
    g_inited = true;
    return g_hwnd ? 1 : 0;
}

int32_t pp_win_shutdown(void) {
    if (!g_inited) {
        return 1;
    }
    if (g_hwnd) {
        PostMessageW(g_hwnd, PP_WM_SHUTDOWN, 0u, 0);
    }
    if (g_thread) {
        WaitForSingleObject(g_thread, 3000u);
        CloseHandle(g_thread);
        g_thread = NULL;
    }
    clear_queue();
    session_close();
    if (g_lock_ready) {
        DeleteCriticalSection(&g_lock);
        g_lock_ready = false;
    }
    if (g_single_mutex) {
        CloseHandle(g_single_mutex);
        g_single_mutex = NULL;
    }
    if (g_win_icon_small) {
        DestroyIcon(g_win_icon_small);
        g_win_icon_small = NULL;
    }
    if (g_win_icon_big) {
        DestroyIcon(g_win_icon_big);
        g_win_icon_big = NULL;
    }
    g_inited = false;
    return 1;
}

int32_t pp_win_set_hotkeys(const uint8_t *packed, size_t len, uint32_t count) {
    if (count > PP_MAX_HOTKEYS) {
        count = PP_MAX_HOTKEYS;
    }
    if (count > 0u && (!packed || len < (size_t)count * 16u)) {
        return 0;
    }
    if (in_session) {
        if (count) memcpy(session->data, packed, (size_t)count * 16);
        return session_call(SESSION_KEYS, (int)count) && session->result;
    }
    if (!g_hwnd) return 0;
    pp_hotkey_t *arr = NULL;
    if (count > 0u) {
        arr = (pp_hotkey_t *)calloc((size_t)count, sizeof(pp_hotkey_t));
        if (!arr) {
            return 0;
        }
        for (uint32_t i = 0u; i < count; i++) {
            const uint8_t *r = packed + (size_t)i * 16u;
            uint64_t id = 0uLL;
            for (int b = 0; b < 8; b++) {
                id |= ((uint64_t)r[b]) << (uint64_t)(b * 8);
            }
            arr[i].id = id;
            arr[i].mods = r[8];
            arr[i].mouse_mask = r[9];
            arr[i].modifiers_only = r[10];
            arr[i].shortcut_mode = r[11];
            arr[i].vk = (uint16_t)r[12] | ((uint16_t)r[13] << 8u);
        }
    }
    if (!PostMessageW(g_hwnd, PP_WM_SET_HOTKEYS, (WPARAM)count, (LPARAM)arr)) {
        free(arr);
        return 0;
    }
    return 1;
}

int32_t pp_win_set_recording(int32_t enabled) {
    if (in_session) return session_call(SESSION_RECORD, enabled) && session->result;
    if (!g_hwnd) {
        return 0;
    }
    return PostMessageW(g_hwnd, PP_WM_SET_RECORD, enabled ? 1u : 0u, 0) ? 1 : 0;
}

// Tabs cannot occur in Win32 filenames. Count the full UTF-8 size even when
// the caller needs to retry with a larger buffer.
static bool append_file_path(uint8_t *buf, size_t cap, int64_t *used, const wchar_t *path) {
    if (*used) {
        if ((size_t)*used < cap) buf[*used] = '\t';
        ++*used;
    }
    size_t offset = (size_t)*used;
    int64_t n = offset < cap ? copy_wide_to_utf8_buf(path, buf + offset, cap - offset)
                             : copy_wide_to_utf8_buf(path, NULL, 0);
    *used += n < 0 ? -n : n;
    return n != 0;
}

// Only reserve unmodified navigation keys while the visible picker owns them.
// RegisterHotKey delivers WM_HOTKEY directly to the panel's UI thread.
enum { PICK_PREV = 1, PICK_NEXT, PICK_ACCEPT, PICK_CANCEL, PICK_RENAME, PICK_BASE = 0x6100 };
static const struct { UINT vk, mods, action; } picker_keys[] = {
    {VK_LEFT, 0, PICK_PREV}, {VK_UP, 0, PICK_PREV}, {VK_TAB, MOD_SHIFT, PICK_PREV},
    {VK_RIGHT, 0, PICK_NEXT}, {VK_DOWN, 0, PICK_NEXT}, {VK_TAB, 0, PICK_NEXT},
    {VK_RETURN, 0, PICK_ACCEPT}, {VK_SPACE, 0, PICK_ACCEPT},
    {VK_ESCAPE, 0, PICK_CANCEL}, {VK_F2, 0, PICK_RENAME}
};
static HWND picker_window;
static int picker_steps;
static UINT picker_action;
static uint64_t picker_target;

int32_t pp_win_chooser_keys(uint64_t handle, int32_t enabled) {
    HWND hwnd = (HWND)(uintptr_t)handle;
    if (!hwnd) return 0;
    if (!enabled) {
        if (picker_window == hwnd) {
            for (int i = 0; i < (int)ARRAYSIZE(picker_keys); ++i)
                UnregisterHotKey(hwnd, PICK_BASE + i);
            picker_window = NULL;
            picker_steps = picker_action = 0;
            picker_target = 0;
        }
        return 1;
    }
    if (picker_window) return picker_window == hwnd;
    if (!IsWindowVisible(hwnd) || !GetPropW(hwnd, L"Picarina.Card")) return 0;
    for (int i = 0; i < (int)ARRAYSIZE(picker_keys); ++i) {
        UINT mods = picker_keys[i].mods;
        if (picker_keys[i].action >= PICK_ACCEPT) mods |= MOD_NOREPEAT;
        if (!RegisterHotKey(hwnd, PICK_BASE + i, mods, picker_keys[i].vk)) {
            while (i > 0) UnregisterHotKey(hwnd, PICK_BASE + --i);
            return 0;
        }
    }
    picker_window = hwnd;
    return 1;
}

static void picker_key(UINT action) {
    if (picker_action) return;
    if (action == PICK_PREV) --picker_steps;
    else if (action == PICK_NEXT) ++picker_steps;
    else {
        picker_target = pp_win_foreground();
        picker_action = action;
    }
}

int64_t pp_win_poll_event(uint64_t *meta, size_t meta_cap, uint8_t *buf, size_t buf_cap) {
    if (shot_result.kind && meta && meta_cap >= 5) return shot_poll(meta, buf, buf_cap);
    if (picker_window && (picker_steps || picker_action) && meta && meta_cap >= 5) {
        meta[0] = PP_EV_CHOOSER_KEY;
        meta[1] = (uintptr_t)picker_window;
        if (picker_steps) {
            meta[2] = picker_steps < 0 ? PICK_PREV : PICK_NEXT;
            picker_steps += picker_steps < 0 ? 1 : -1;
        } else {
            meta[2] = picker_action;
            meta[3] = picker_target;
            picker_action = 0;
        }
        return 0;
    }
    if (g_image_drop && meta && meta_cap >= 5) {
        meta[0] = PP_EV_IMAGE_DROP;
        int64_t n = 0;
        UINT count = DragQueryFileW(g_image_drop, 0xFFFFFFFF, NULL, 0);
        for (UINT i = 0; i < count; ++i) {
            UINT len = DragQueryFileW(g_image_drop, i, NULL, 0);
            wchar_t *path = len && len < 32768 ? malloc((len + 1) * sizeof(wchar_t)) : NULL;
            bool ok = path && DragQueryFileW(g_image_drop, i, path, len + 1) == len &&
                      append_file_path(buf, buf_cap, &n, path);
            free(path);
            if (!ok) { n = 0; break; }
        }
        if ((size_t)n > buf_cap) return -n;
        DragFinish(g_image_drop);
        g_image_drop = NULL;
        return n;
    }
    if (!meta || meta_cap < 5u) return 0;
    int64_t length = in_session ? session_poll(meta, buf, buf_cap) : poll_queued_event(meta, buf, buf_cap);
    if (length >= 0 && meta[0] == PP_EV_TRAY_CLICK) {
        HWND fg = GetForegroundWindow();
        if (fg && GetPropW(fg, L"Picarina.TrayMenu")) fg = NULL;
        meta[3] = (uint64_t)(uintptr_t)fg;
    }
    return length;
}

static int64_t poll_queued_event(uint64_t *meta, uint8_t *buf, size_t buf_cap) {
    if (!g_lock_ready) { meta[0] = PP_EV_NONE; return 0; }
    EnterCriticalSection(&g_lock);
    if (g_q_count == 0u) {
        LeaveCriticalSection(&g_lock);
        meta[0] = PP_EV_NONE;
        return 0;
    }
    pp_event_t *front = &g_queue[g_q_head];
    meta[0] = front->kind;
    meta[1] = front->a;
    meta[2] = front->b;
    meta[3] = front->c;
    bool menu = front->kind == PP_EV_TRAY_CLICK;
    meta[4] = menu ? (front->d << 1) | update_available : front->d;
    int64_t length = menu ? copy_wide_to_utf8_buf(update_title, buf, buf_cap)
                          : copy_bytes_to_buf(front->payload, front->payload_len, buf, buf_cap);
    if (length < 0) {
        LeaveCriticalSection(&g_lock);
        return length;
    }
    free(front->payload);
    front->payload = NULL;
    front->payload_len = 0u;
    g_q_head = (g_q_head + 1u) % PP_EV_QUEUE_CAP;
    g_q_count--;
    if (!g_q_count) ResetEvent(queue_ready);
    LeaveCriticalSection(&g_lock);
    return length;
}

// ---- Clipboard helpers ----

static bool contains_svg_ci(const uint8_t *data, size_t len) {
    if (!data || len < 10u) {
        return false;
    }
    bool found_open = false;
    size_t after = 0u;
    for (size_t i = 0u; i + 5u <= len; i++) {
        uint8_t c0 = data[i];
        uint8_t c1 = (uint8_t)(data[i + 1u] | 0x20u);
        uint8_t c2 = (uint8_t)(data[i + 2u] | 0x20u);
        uint8_t c3 = (uint8_t)(data[i + 3u] | 0x20u);
        uint8_t sep = data[i + 4u];
        if (c0 == '<' && c1 == 's' && c2 == 'v' && c3 == 'g' &&
            (sep == ' ' || sep == '\t' || sep == '\n' || sep == '\r' || sep == '>' || sep == '/')) {
            found_open = true;
            after = i + 4u;
            break;
        }
    }
    if (!found_open) {
        return false;
    }
    for (size_t i = after; i + 6u <= len; i++) {
        if (data[i] == '<' && data[i + 1u] == '/' &&
            (uint8_t)(data[i + 2u] | 0x20u) == 's' &&
            (uint8_t)(data[i + 3u] | 0x20u) == 'v' &&
            (uint8_t)(data[i + 4u] | 0x20u) == 'g' &&
            data[i + 5u] == '>') {
            return true;
        }
    }
    return false;
}

static bool open_clipboard_retry(void) {
    for (int i = 0; i < 5; i++) {
        if (OpenClipboard(NULL)) {
            return true;
        }
        Sleep(20u);
    }
    return false;
}

int64_t pp_win_clipboard_read(int32_t *out_kind, size_t kind_cap, uint8_t *buf, size_t buf_cap) {
    if (!out_kind || kind_cap < 1u) {
        return 0;
    }
    out_kind[0] = PP_CLIP_EMPTY;
    if (!open_clipboard_retry()) {
        return 0;
    }

    int64_t result = 0;
    UINT fmt_png = RegisterClipboardFormatW(L"PNG");
    UINT fmt_html = RegisterClipboardFormatW(L"HTML Format");

    // 1. Registered PNG format.
    if (fmt_png != 0u && IsClipboardFormatAvailable(fmt_png)) {
        HANDLE h = GetClipboardData(fmt_png);
        if (h) {
            SIZE_T sz = GlobalSize(h);
            const uint8_t *p = (const uint8_t *)GlobalLock(h);
            if (p && sz > 0u && sz <= PP_MAX_CLIP_BYTES) {
                out_kind[0] = PP_CLIP_PNG;
                result = copy_bytes_to_buf(p, (size_t)sz, buf, buf_cap);
            }
            if (p) GlobalUnlock(h);
            CloseClipboard();
            return result;
        }
    }

    // 2. CF_DIBV5 or CF_DIB -> prepend BITMAPFILEHEADER.
    UINT dib_fmt = IsClipboardFormatAvailable(CF_DIBV5) ? CF_DIBV5 :
                   (IsClipboardFormatAvailable(CF_DIB) ? CF_DIB : 0u);
    if (dib_fmt != 0u) {
        HANDLE h = GetClipboardData(dib_fmt);
        if (h) {
            SIZE_T dib_sz = GlobalSize(h);
            const uint8_t *p = (const uint8_t *)GlobalLock(h);
            if (p && dib_sz >= 40u && dib_sz <= PP_MAX_CLIP_BYTES) {
                uint32_t bi_size = 0u;
                uint16_t bpp = 0u;
                uint32_t compression = 0u;
                uint32_t colors_used = 0u;
                memcpy(&bi_size, p + 0, 4u);
                memcpy(&bpp, p + 14, 2u);
                memcpy(&compression, p + 16, 4u);
                memcpy(&colors_used, p + 32, 4u);
                uint32_t palette_entries = 0u;
                if (colors_used > 0u) {
                    palette_entries = colors_used;
                } else if (bpp <= 8u) {
                    palette_entries = 1u << bpp;
                }
                uint32_t masks = (bi_size == 40u && compression == 3u) ? 12u : 0u;
                uint32_t off_bits = 14u + bi_size + palette_entries * 4u + masks;
                size_t total = 14u + (size_t)dib_sz;
                out_kind[0] = PP_CLIP_BMP;
                if (!buf || buf_cap < total) {
                    result = -(int64_t)total;
                } else {
                    uint32_t total32 = (uint32_t)total;
                    uint16_t zero16 = 0u;
                    buf[0] = 'B';
                    buf[1] = 'M';
                    memcpy(buf + 2, &total32, 4u);
                    memcpy(buf + 6, &zero16, 2u);
                    memcpy(buf + 8, &zero16, 2u);
                    memcpy(buf + 10, &off_bits, 4u);
                    memcpy(buf + 14, p, (size_t)dib_sz);
                    result = (int64_t)total;
                }
            }
            if (p) GlobalUnlock(h);
            if (out_kind[0] != PP_CLIP_EMPTY) {
                CloseClipboard();
                return result;
            }
        }
    }

    // 3. HTML Format containing <svg>...</svg>.
    if (fmt_html != 0u && IsClipboardFormatAvailable(fmt_html)) {
        HANDLE h = GetClipboardData(fmt_html);
        if (h) {
            SIZE_T sz = GlobalSize(h);
            const uint8_t *p = (const uint8_t *)GlobalLock(h);
            if (p && sz > 0u && sz <= PP_MAX_CLIP_BYTES) {
                size_t actual_len = strnlen((const char *)p, (size_t)sz);
                if (contains_svg_ci(p, actual_len)) {
                    out_kind[0] = PP_CLIP_SVG;
                    result = copy_bytes_to_buf(p, actual_len, buf, buf_cap);
                }
            }
            if (p) GlobalUnlock(h);
            if (out_kind[0] != PP_CLIP_EMPTY) {
                CloseClipboard();
                return result;
            }
        }
    }

    // 4. Plain Unicode text containing <svg>...</svg>.
    if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (h) {
            const wchar_t *wp = (const wchar_t *)GlobalLock(h);
            if (wp) {
                int needed = WideCharToMultiByte(CP_UTF8, 0u, wp, -1, NULL, 0, NULL, NULL);
                if (needed > 1 && (size_t)needed <= PP_MAX_CLIP_BYTES) {
                    size_t byte_len = (size_t)(needed - 1);
                    uint8_t *tmp = (uint8_t *)malloc(byte_len);
                    if (tmp) {
                        WideCharToMultiByte(CP_UTF8, 0u, wp, (int)wcslen(wp), (char *)tmp, (int)byte_len, NULL, NULL);
                        if (contains_svg_ci(tmp, byte_len)) {
                            out_kind[0] = PP_CLIP_SVG;
                            result = copy_bytes_to_buf(tmp, byte_len, buf, buf_cap);
                        }
                        free(tmp);
                    }
                }
                GlobalUnlock(h);
            }
            if (out_kind[0] != PP_CLIP_EMPTY) {
                CloseClipboard();
                return result;
            }
        }
    }

    // 5. CF_HDROP (first dropped file path).
    if (IsClipboardFormatAvailable(CF_HDROP)) {
        HANDLE h = GetClipboardData(CF_HDROP);
        if (h) {
            HDROP hdrop = (HDROP)h;
            UINT needed_w = DragQueryFileW(hdrop, 0u, NULL, 0u);
            if (needed_w > 0u && needed_w < 32768u) {
                wchar_t *wpath = (wchar_t *)calloc((size_t)needed_w + 1u, sizeof(wchar_t));
                if (wpath) {
                    if (DragQueryFileW(hdrop, 0u, wpath, needed_w + 1u) > 0u) {
                        out_kind[0] = PP_CLIP_FILE;
                        result = copy_wide_to_utf8_buf(wpath, buf, buf_cap);
                    }
                    free(wpath);
                }
            }
        }
    }

    CloseClipboard();
    return result;
}

int32_t pp_win_clipboard_write_file(const uint8_t *path_utf8, size_t path_len) {
    if (!path_utf8 || path_len == 0u) {
        return 0;
    }
    wchar_t *wpath = utf8_to_wide_alloc(path_utf8, path_len);
    if (!wpath) {
        return 0;
    }
    size_t wchars = wcslen(wpath);
    size_t total_bytes = sizeof(DROPFILES) + (wchars + 2u) * sizeof(wchar_t);
    HGLOBAL hdrop_mem = GlobalAlloc(GHND, total_bytes);
    if (!hdrop_mem) {
        free(wpath);
        return 0;
    }
    DROPFILES *df = (DROPFILES *)GlobalLock(hdrop_mem);
    if (!df) {
        GlobalFree(hdrop_mem);
        free(wpath);
        return 0;
    }
    df->pFiles = (DWORD)sizeof(DROPFILES);
    df->fWide = TRUE;
    wchar_t *dst = (wchar_t *)((uint8_t *)df + sizeof(DROPFILES));
    memcpy(dst, wpath, wchars * sizeof(wchar_t));
    dst[wchars] = L'\0';
    dst[wchars + 1u] = L'\0';
    GlobalUnlock(hdrop_mem);
    free(wpath);

    HGLOBAL h_effect = GlobalAlloc(GHND, sizeof(DWORD));
    if (h_effect) {
        DWORD *eff = (DWORD *)GlobalLock(h_effect);
        if (eff) {
            *eff = DROPEFFECT_COPY;
            GlobalUnlock(h_effect);
        }
    }

    if (!open_clipboard_retry()) {
        GlobalFree(hdrop_mem);
        if (h_effect) GlobalFree(h_effect);
        return 0;
    }
    EmptyClipboard();
    HANDLE res = SetClipboardData(CF_HDROP, hdrop_mem);
    if (!res) {
        GlobalFree(hdrop_mem);
        if (h_effect) GlobalFree(h_effect);
        CloseClipboard();
        return 0;
    }
    if (h_effect) {
        UINT fmt_eff = RegisterClipboardFormatW(L"Preferred DropEffect");
        if (fmt_eff == 0u || !SetClipboardData(fmt_eff, h_effect)) {
            GlobalFree(h_effect);
        }
    }
    CloseClipboard();
    return 1;
}

// ---- Key release wait & synthetic Ctrl+V ----

static bool any_trigger_pressed(void) {
    const int keys[] = {
        VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN,
        VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2
    };
    for (size_t i = 0u; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if ((GetAsyncKeyState(keys[i]) & 0x8000) != 0) {
            return true;
        }
    }
    LONG last_vk = InterlockedCompareExchange(&g_last_fired_vk_shared, 0, 0);
    if (last_vk > 0 && last_vk < 256) {
        if ((GetAsyncKeyState((int)last_vk) & 0x8000) != 0) {
            return true;
        }
    }
    return false;
}

int32_t pp_win_wait_keys_released(uint32_t timeout_ms) {
    ULONGLONG start = GetTickCount64();
    while (any_trigger_pressed()) {
        if (GetTickCount64() - start >= (ULONGLONG)timeout_ms) {
            return 0;
        }
        Sleep(10u);
    }
    return 1;
}

int32_t pp_win_send_ctrl_v(void) {
    INPUT inputs[4];
    memset(inputs, 0, sizeof(inputs));

    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_CONTROL;
    inputs[0].ki.dwExtraInfo = (ULONG_PTR)PP_SYNTHETIC_TAG;

    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = 'V';
    inputs[1].ki.dwExtraInfo = (ULONG_PTR)PP_SYNTHETIC_TAG;

    inputs[2].type = INPUT_KEYBOARD;
    inputs[2].ki.wVk = 'V';
    inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[2].ki.dwExtraInfo = (ULONG_PTR)PP_SYNTHETIC_TAG;

    inputs[3].type = INPUT_KEYBOARD;
    inputs[3].ki.wVk = VK_CONTROL;
    inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[3].ki.dwExtraInfo = (ULONG_PTR)PP_SYNTHETIC_TAG;

    UINT sent = SendInput(4u, inputs, (int)sizeof(INPUT));
    return sent == 4u ? 1 : 0;
}

// ---- Registry autostart, directories, display, build, focus ----

int32_t pp_win_get_autostart(void) {
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0u, KEY_READ, &key) != ERROR_SUCCESS) {
        return 0;
    }
    DWORD size = 0u;
    DWORD type = 0u;
    LONG st = RegQueryValueExW(key, kRunValueName, NULL, &type, NULL, &size);
    RegCloseKey(key);
    return (st == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && size > 2u) ? 1 : 0;
}

int32_t pp_win_set_autostart(int32_t enabled) {
    HKEY key = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0u, NULL, 0u, KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS) {
        return 0;
    }
    LONG st = ERROR_SUCCESS;
    if (enabled) {
        wchar_t exe[MAX_PATH * 2];
        DWORD n = GetModuleFileNameW(NULL, exe, (DWORD)(sizeof(exe) / sizeof(exe[0])));
        if (n == 0u || n >= (DWORD)(sizeof(exe) / sizeof(exe[0]))) {
            RegCloseKey(key);
            return 0;
        }
        wchar_t cmd[MAX_PATH * 2 + 32];
        cmd[0] = L'"';
        wcscpy_s(cmd + 1, sizeof(cmd) / sizeof(cmd[0]) - 1u, exe);
        wcscat_s(cmd, sizeof(cmd) / sizeof(cmd[0]), L"\" --background");
        DWORD bytes = (DWORD)((wcslen(cmd) + 1u) * sizeof(wchar_t));
        st = RegSetValueExW(key, kRunValueName, 0u, REG_SZ, (const BYTE *)cmd, bytes);
    } else {
        st = RegDeleteValueW(key, kRunValueName);
        if (st == ERROR_FILE_NOT_FOUND) {
            st = ERROR_SUCCESS;
        }
    }
    RegCloseKey(key);
    return st == ERROR_SUCCESS ? 1 : 0;
}

static bool query_downloads_dir(wchar_t *out, DWORD out_chars) {
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kUserShellFolders, 0u, KEY_READ, &key) == ERROR_SUCCESS) {
        wchar_t raw[MAX_PATH * 2];
        DWORD raw_bytes = sizeof(raw);
        DWORD type = 0u;
        if (RegQueryValueExW(key, kDownloadsGuid, NULL, &type, (LPBYTE)raw, &raw_bytes) == ERROR_SUCCESS &&
            (type == REG_EXPAND_SZ || type == REG_SZ)) {
            RegCloseKey(key);
            raw[MAX_PATH * 2 - 1] = L'\0';
            DWORD expanded = ExpandEnvironmentStringsW(raw, out, out_chars);
            if (expanded > 0u && expanded < out_chars) {
                return true;
            }
        } else {
            RegCloseKey(key);
        }
    }
    wchar_t profile[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", profile, (DWORD)(sizeof(profile) / sizeof(profile[0])));
    if (n == 0u || n >= (DWORD)(sizeof(profile) / sizeof(profile[0]))) {
        return false;
    }
    wcscpy_s(out, out_chars, profile);
    wcscat_s(out, out_chars, L"\\Downloads");
    return true;
}

int64_t pp_win_get_known_dir(int32_t which, uint8_t *buf, size_t buf_cap) {
    wchar_t path[MAX_PATH * 2];
    path[0] = L'\0';
    if (which == PP_DIR_APPDATA) {
        DWORD n = GetEnvironmentVariableW(L"APPDATA", path, (DWORD)(sizeof(path) / sizeof(path[0])));
        if (n == 0u || n >= (DWORD)(sizeof(path) / sizeof(path[0]))) {
            return 0;
        }
    } else if (which == PP_DIR_DOWNLOADS) {
        if (!query_downloads_dir(path, (DWORD)(sizeof(path) / sizeof(path[0])))) {
            return 0;
        }
    } else if (which == PP_DIR_TEMP) {
        DWORD n = GetTempPathW((DWORD)(sizeof(path) / sizeof(path[0])), path);
        if (n == 0u || n >= (DWORD)(sizeof(path) / sizeof(path[0]))) {
            return 0;
        }
        while (n > 0u && (path[n - 1u] == L'\\' || path[n - 1u] == L'/')) {
            path[--n] = L'\0';
        }
    } else {
        return 0;
    }
    return copy_wide_to_utf8_buf(path, buf, buf_cap);
}

int32_t pp_win_get_work_area(int32_t *xywh_dpi, size_t cap) {
    if (!xywh_dpi || cap < 5u) {
        return 0;
    }
    RECT rc;
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0u, &rc, 0u)) {
        rc.left = 0;
        rc.top = 0;
        rc.right = 1920;
        rc.bottom = 1040;
    }
    UINT dpi = GetDpiForSystem();
    if (dpi == 0u) {
        dpi = 96u;
    }
    // Convert physical pixels to logical points for pkg/ui positioning.
    xywh_dpi[0] = (int32_t)((rc.left * 96) / (int)dpi);
    xywh_dpi[1] = (int32_t)((rc.top * 96) / (int)dpi);
    xywh_dpi[2] = (int32_t)(((rc.right - rc.left) * 96) / (int)dpi);
    xywh_dpi[3] = (int32_t)(((rc.bottom - rc.top) * 96) / (int)dpi);
    xywh_dpi[4] = (int32_t)dpi;
    return 1;
}

uint32_t pp_win_get_win_build(void) {
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kCurrentVersionKey, 0u, KEY_READ, &key) != ERROR_SUCCESS) {
        return 0u;
    }
    wchar_t val[64];
    DWORD bytes = sizeof(val);
    DWORD type = 0u;
    uint32_t build = 0u;
    if (RegQueryValueExW(key, L"CurrentBuildNumber", NULL, &type, (LPBYTE)val, &bytes) == ERROR_SUCCESS &&
        type == REG_SZ) {
        val[63] = L'\0';
        build = (uint32_t)wcstoul(val, NULL, 10);
    }
    RegCloseKey(key);
    return build;
}

#define PP_DWMWA_BORDER_COLOR        34u
#define PP_DWMWA_CAPTION_COLOR       35u
#define PP_DWMWA_SYSTEMBACKDROP_TYPE 38u
#define PP_DWMSBT_NONE               1

// Keep the window strictly opaque with dark chrome and no DWM backdrop material.
// Re-applied on WM_ACTIVATE / WM_SETTINGCHANGE because the UI shell resets
// DWMWA_SYSTEMBACKDROP_TYPE to DWMSBT_MAINWINDOW on theme changes.
static void apply_solid_dark_chrome(HWND hwnd) {
    if (!hwnd) {
        return;
    }
    int backdrop = PP_DWMSBT_NONE;
    (void)DwmSetWindowAttribute(hwnd, PP_DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, (DWORD)sizeof(backdrop));

    COLORREF border = RGB(0x24, 0x24, 0x29);
    (void)DwmSetWindowAttribute(hwnd, PP_DWMWA_BORDER_COLOR, &border, (DWORD)sizeof(border));

    COLORREF caption = RGB(0x09, 0x09, 0x0B);
    (void)DwmSetWindowAttribute(hwnd, PP_DWMWA_CAPTION_COLOR, &caption, (DWORD)sizeof(caption));
}

typedef struct {
    DWORD pid;
    const wchar_t *title;
    HWND found;
} focus_ctx_t;

static BOOL CALLBACK enum_focus_cb(HWND hwnd, LPARAM lParam) {
    focus_ctx_t *ctx = (focus_ctx_t *)lParam;
    DWORD pid = 0u;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ctx->pid) {
        return TRUE;
    }
    wchar_t buf[256];
    if (GetWindowTextW(hwnd, buf, 256) > 0 && wcscmp(buf, ctx->title) == 0) {
        ctx->found = hwnd;
        return FALSE;
    }
    return TRUE;
}

static HWND find_own_window_by_title(const uint8_t *title_utf8, size_t title_len) {
    // SETTINGS_TITLE is an internal token. After initial discovery, use the
    // existing settings handle independently of its localized caption.
    static const char settings_id[] = "Picarina Settings";
    if (title_len == sizeof(settings_id)-1 && title_utf8 && !memcmp(title_utf8, settings_id, title_len)) {
        if (g_settings_hwnd && IsWindow(g_settings_hwnd)) return g_settings_hwnd;
        focus_ctx_t ctx = {GetCurrentProcessId(), tr_shell_settings(pp_ui_lang()), NULL};
        EnumWindows(enum_focus_cb, (LPARAM)&ctx);
        return ctx.found;
    }
    wchar_t *wtitle = utf8_to_wide_alloc(title_utf8, title_len);
    if (!wtitle) {
        return NULL;
    }
    focus_ctx_t ctx;
    ctx.pid = GetCurrentProcessId();
    ctx.title = wtitle;
    ctx.found = NULL;
    EnumWindows(enum_focus_cb, (LPARAM)&ctx);
    free(wtitle);
    return ctx.found;
}

int32_t pp_win_focus_window_by_title(const uint8_t *title_utf8, size_t title_len) {
    HWND found = find_own_window_by_title(title_utf8, title_len);
    if (!found) {
        return 0;
    }
    if (IsIconic(found)) {
        ShowWindow(found, SW_RESTORE);
    } else if (!IsWindowVisible(found)) {
        // A hidden tray launch can consume the first SW_SHOW with the
        // launcher's SW_HIDE. Only reveal on an explicit user open request.
        ShowWindow(found, SW_SHOW);
    }
    if (found == g_settings_hwnd) {
        BOOL cloak = FALSE;
        DwmSetWindowAttribute(found, DWMWA_CLOAK, &cloak, sizeof(cloak));
    }
    SetForegroundWindow(found);
    return 1;
}

// DirectComposition clears to transparent, but Blood gives floating panels the
// main-window backdrop. Remove that rectangular layer behind the rounded surface.
static void clear_card_backdrop(HWND hwnd) {
    int backdrop = PP_DWMSBT_NONE;
    COLORREF border = 0xfffffffeu; // DWMWA_COLOR_NONE
    DwmSetWindowAttribute(hwnd, PP_DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
    DwmSetWindowAttribute(hwnd, PP_DWMWA_BORDER_COLOR, &border, sizeof(border));
}

// GDI rounds its region to whole pixels. An exact match to the shader's radius
// cuts through the antialiased border, especially on fractional display scales.
static bool round_card(HWND hwnd, UINT_PTR width, DWORD_PTR geometry) {
    RECT rc;
    if (!GetWindowRect(hwnd, &rc) || !width) return false;
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    int pad = MulDiv(w, HIWORD(geometry), (int)width);
    if (w <= 2 * pad || h <= 2 * pad) return false;
    int d = MulDiv(w, LOWORD(geometry) * 2, (int)width);
    if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & (WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED)) {
        // Alpha surfaces have a transparent gutter. Expand the mask into it
        // while keeping the four arc centers aligned with the painted corners.
        // Leave the neon falloff visible across DPI scales, with a pixel to spare.
        int bleed = pad > 0 ? pad - 1 : 0;
        pad -= bleed;
        d += 2 * bleed;
    } else {
        // The opaque fallback cannot expose the gutter. Ease only the arcs.
        d = d > 4 ? d - 4 : d;
    }
    HRGN region = CreateRoundRectRgn(pad, pad, w - pad + 1, h - pad + 1, d, d);
    // Ownership passes to USER32 on success.
    if (!region) return false;
    if (SetWindowRgn(hwnd, region, TRUE)) return true;
    DeleteObject(region);
    return false;
}

// The shell owns the data object, including its Unicode CF_HDROP file list
// and shell item IDs. The destination can keep it after the popup closes.
static HRESULT card_file_object(const wchar_t *path, IDataObject **data) {
    IShellItem *item = NULL;
    HRESULT hr = SHCreateItemFromParsingName(path, NULL, &IID_IShellItem, (void **)&item);
    if (FAILED(hr)) return hr;
    hr = item->lpVtbl->BindToHandler(item, NULL, &BHID_DataObject, &IID_IDataObject, (void **)data);
    item->lpVtbl->Release(item);
    return hr;
}

static void drag_card_file(HWND hwnd, const wchar_t *path) {
    if (FAILED(OleInitialize(NULL))) return;
    IDataObject *data = NULL;
    if (SUCCEEDED(card_file_object(path, &data))) {
        DWORD result = DROPEFFECT_NONE;
        SHDoDragDrop(hwnd, data, NULL, DROPEFFECT_COPY, &result);
        data->lpVtbl->Release(data);
    }
    OleUninitialize();
}

// Match the preview and metadata in draw_card_header. Leave title editing,
// action buttons and the transparent gutter to their usual input handlers.
static bool card_drag_area(HWND hwnd, UINT_PTR width, DWORD_PTR geometry, POINT p) {
    RECT rc;
    if (!width || !GetClientRect(hwnd, &rc) || !rc.right) return false;
    int x = MulDiv(p.x, (int)width, rc.right) - HIWORD(geometry) - 14;
    int y = MulDiv(p.y, (int)width, rc.right) - HIWORD(geometry) - 12;
    return x >= 0 && y >= 0 && y < 48 &&
           (x < 48 || (y >= 28 && x < (int)width - 2 * HIWORD(geometry) - 28));
}

// The host delivers only primary clicks. Defer menu handling until the scene
// can confirm the hit is a visible text editor, outside the window procedure.
static HWND edit_menu_owner;
static POINT edit_menu_pos;

// The runner has closed all its windows. Keep reusable chrome but never
// keep a result card's desktop pixels or an input target across sessions.
void pp_win_end_local_ui(void) {
    if (shot_active) DestroyWindow(shot_active);
    pp_win_set_recording(0);
    if (picker_window) pp_win_chooser_keys((uintptr_t)picker_window, 0);
    edit_menu_owner = NULL;
    if (g_image_drop) { DragFinish(g_image_drop); g_image_drop = NULL; }
    while (shot_cards) shot_card_drop(&shot_cards);
    memset(&shot_result, 0, sizeof(shot_result));
}

static void request_edit_menu(HWND hwnd, LPARAM lp) {
    edit_menu_owner = hwnd;
    edit_menu_pos = (POINT){(short)LOWORD(lp), (short)HIWORD(lp)};
}

uint64_t pp_win_take_edit_menu(int32_t *point, size_t count) {
    HWND hwnd = edit_menu_owner;
    edit_menu_owner = NULL;
    if (!hwnd || !IsWindow(hwnd) || count < 3 || !point) return 0;
    POINT p = edit_menu_pos;
    point[2] = p.x == -1 && p.y == -1;
    if (point[2]) GetCursorPos(&edit_menu_pos);
    if (!ScreenToClient(hwnd, &p)) return 0;
    UINT dpi = GetDpiForWindow(hwnd);
    point[0] = MulDiv(p.x, 96, dpi ? dpi : 96);
    point[1] = MulDiv(p.y, 96, dpi ? dpi : 96);
    return (uint64_t)(uintptr_t)hwnd;
}

int32_t pp_win_show_edit_menu(uint64_t owner, int32_t selected) {
    HWND hwnd = (HWND)(uintptr_t)owner;
    if (!IsWindow(hwnd)) return 0;
    HMENU menu = CreatePopupMenu();
    if (!menu) return 0;
    UINT sel = MF_STRING | (selected ? 0 : MF_GRAYED);
    AppendMenuW(menu, MF_STRING, 'z', tr_shell_undo(pp_ui_lang()));
    AppendMenuW(menu, MF_STRING, 'y', tr_shell_redo(pp_ui_lang()));
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, sel, 'x', tr_shell_cut(pp_ui_lang()));
    AppendMenuW(menu, sel, 'c', tr_shell_copy(pp_ui_lang()));
    AppendMenuW(menu, MF_STRING | (IsClipboardFormatAvailable(CF_UNICODETEXT) ? 0 : MF_GRAYED),
                'v', tr_shell_paste(pp_ui_lang()));
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, 'a', tr_shell_select_all(pp_ui_lang()));
    int cmd = blood_popup(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                          edit_menu_pos.x, edit_menu_pos.y, hwnd);
    DestroyMenu(menu);
    return IsWindow(hwnd) ? cmd : 0;
}

static LRESULT CALLBACK card_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                  UINT_PTR width, DWORD_PTR geometry) {
    if (msg == WM_NCDESTROY || (msg == WM_SHOWWINDOW && !wp)) shot_hidden_at = GetTickCount64();
    if (msg == WM_CONTEXTMENU) { request_edit_menu(hwnd, lp); return 0; }
    if (msg == WM_HOTKEY && wp >= PICK_BASE && wp < PICK_BASE + ARRAYSIZE(picker_keys)) {
        if (hwnd == picker_window) picker_key(picker_keys[wp - PICK_BASE].action);
        return 0;
    }
    if (hwnd == picker_window && msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (hwnd == picker_window && msg == WM_NCDESTROY)
        pp_win_chooser_keys((uintptr_t)hwnd, 0);
    if ((msg == WM_LBUTTONDOWN || msg == WM_SETCURSOR) && GetPropW(hwnd, L"Picarina.File")) {
        POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
        if (msg == WM_SETCURSOR) {
            GetCursorPos(&p);
            ScreenToClient(hwnd, &p);
        }
        if (card_drag_area(hwnd, width, geometry, p)) {
            if (msg == WM_SETCURSOR) {
                SetCursor(LoadCursorW(NULL, IDC_HAND));
                return TRUE;
            }
            // Use the OS drag threshold. Keep both mouse events out of the
            // button router so releasing a drag cannot activate a control.
            ClientToScreen(hwnd, &p);
            if (DragDetect(hwnd, p)) {
                const wchar_t *path = GetPropW(hwnd, L"Picarina.File");
                if (path) drag_card_file(hwnd, path);
            }
            if (IsWindow(hwnd)) SetPropW(hwnd, L"Picarina.DragEnded", (HANDLE)(uintptr_t)1);
            return 0;
        }
    }
    // The halo can overlap the space between neighboring panels. It is not a control.
    if (msg == WM_NCHITTEST && width) {
        RECT bounds;
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        if (GetWindowRect(hwnd, &bounds)) {
            int pad = MulDiv(bounds.right - bounds.left, HIWORD(geometry), (int)width);
            InflateRect(&bounds, -pad, -pad);
            if (!PtInRect(&bounds, pt)) return HTTRANSPARENT;
        }
    }
    if (msg == WM_NCDESTROY) {
        free(RemovePropW(hwnd, L"Picarina.File"));
        RemovePropW(hwnd, L"Picarina.DragEnded");
        RemovePropW(hwnd, L"Picarina.Card");
        RemoveWindowSubclass(hwnd, card_proc, width);
    }
    LRESULT result = DefSubclassProc(hwnd, msg, wp, lp);
    if (msg == WM_SIZE && wp != SIZE_MINIMIZED) round_card(hwnd, width, geometry);
    // Apply after the host, which reinstates its backdrop on theme changes.
    if (msg == WM_SETTINGCHANGE || msg == WM_THEMECHANGED || msg == WM_DWMCOMPOSITIONCHANGED) {
        clear_card_backdrop(hwnd);
    }
    return result;
}

uint64_t pp_win_setup_card(const uint8_t *title, size_t len, uint32_t width, uint32_t radius, uint32_t inset) {
    HWND hwnd = find_own_window_by_title(title, len);
    DWORD_PTR geometry = MAKELONG(radius, inset);
    if (!hwnd || !SetWindowSubclass(hwnd, card_proc, width, geometry)) return 0;
    set_window_icons(hwnd);
    SetPropW(hwnd, L"Picarina.Card", (HANDLE)(uintptr_t)1);
    // The host skips presents while hidden. Cloaking lets it submit the first
    // frame after ShowWindow without exposing an uninitialized swap chain.
    BOOL cloak = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
    clear_card_backdrop(hwnd);
    round_card(hwnd, width, geometry);
    return (uint64_t)(uintptr_t)hwnd;
}

uint64_t pp_win_overlay_window(const uint8_t *title, size_t len, uint32_t mode, int32_t top, int32_t smooth) {
    HWND hwnd = find_own_window_by_title(title, len);
    if (!hwnd) return 0;
    clear_card_backdrop(hwnd);
    if (mode == 1) {
        SetPropW(hwnd, L"Picarina.PinnedImage.v1", (HANDLE)(uintptr_t)1);
        // The host shows pins with SW_SHOWNOACTIVATE. Let an explicit click
        // focus one so that its movement, save and copy shortcuts can work.
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & ~WS_EX_NOACTIVATE);
        if (smooth) RemovePropW(hwnd, L"Picarina.Nearest");
        else SetPropW(hwnd, L"Picarina.Nearest", (HANDLE)(uintptr_t)1);
        SetWindowPos(hwnd, top ? HWND_TOPMOST : HWND_NOTOPMOST, 0,0,0,0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    } else if (mode == 2) {
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & ~WS_EX_NOACTIVATE);
        BOOL ok = SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE);
        if (ok) SetPropW(hwnd, L"Picarina.NoCapture", (HANDLE)(uintptr_t)1);
    }
    return (uint64_t)(uintptr_t)hwnd;
}

int32_t pp_win_overlay_state(uint64_t handle, int32_t *info, size_t count) {
    HWND hwnd = (HWND)(uintptr_t)handle;
    if (!info || count < 8 || !IsWindow(hwnd)) return 0;
    POINT p = {0};
    RECT r = {0};
    GetCursorPos(&p);
    GetWindowRect(hwnd, &r);
    info[0] = p.x;
    info[1] = p.y;
    info[2] = r.left;
    info[3] = r.top;
    info[4] = r.right;
    info[5] = r.bottom;
    info[6] = (GetAsyncKeyState(VK_LBUTTON) < 0) | ((GetAsyncKeyState(VK_RBUTTON) < 0) << 1) |
              ((GetAsyncKeyState(VK_MBUTTON) < 0) << 2);
    info[7] = GetPropW(hwnd, L"Picarina.NoCapture") != NULL;
    return 1;
}

void pp_win_reveal_card(uint64_t handle) {
    HWND hwnd = (HWND)(uintptr_t)handle;
    if (!hwnd || !GetPropW(hwnd, L"Picarina.Card")) return;
    BOOL cloak = FALSE;
    DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
}

int32_t pp_win_tray_monitor_area(int32_t px, int32_t py, int32_t use_cursor, int32_t *out, size_t cap) {
    if (!out || cap < 7u) return 0;
    POINT pt = { px, py };
    if (use_cursor) GetCursorPos(&pt);
    RECT work = { 0, 0, 1920, 1040 };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = {0};
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) {
        work = mi.rcWork;
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0u, &work, 0u);
    }
    UINT dpi = GetDpiForSystem();
    if (!dpi) dpi = 96u;
    out[0] = MulDiv(pt.x, 96, (int)dpi);
    out[1] = MulDiv(pt.y, 96, (int)dpi);
    out[2] = MulDiv(work.left, 96, (int)dpi);
    out[3] = MulDiv(work.top, 96, (int)dpi);
    out[4] = MulDiv(work.right - work.left, 96, (int)dpi);
    out[5] = MulDiv(work.bottom - work.top, 96, (int)dpi);
    out[6] = (int32_t)dpi;
    return 1;
}

static LRESULT CALLBACK tray_menu_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                       UINT_PTR width, DWORD_PTR geometry) {
    if (msg == WM_NCDESTROY || (msg == WM_SHOWWINDOW && !wp)) shot_hidden_at = GetTickCount64();
    if (msg == WM_ACTIVATE) {
        if (LOWORD(wp) != WA_INACTIVE) {
            SetPropW(hwnd, L"Picarina.TrayActive", (HANDLE)(uintptr_t)1);
        } else if (GetPropW(hwnd, L"Picarina.TrayActive")) {
            SetPropW(hwnd, L"Picarina.TrayBlur", (HANDLE)(uintptr_t)1);
        }
    }
    if (msg == WM_NCHITTEST && width) {
        RECT bounds;
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        if (GetWindowRect(hwnd, &bounds)) {
            int pad = MulDiv(bounds.right - bounds.left, HIWORD(geometry), (int)width);
            InflateRect(&bounds, -pad, -pad);
            if (!PtInRect(&bounds, pt)) return HTTRANSPARENT;
        }
    }
    if (msg == WM_NCDESTROY) {
        RemovePropW(hwnd, L"Picarina.TrayMenu");
        RemovePropW(hwnd, L"Picarina.TrayActive");
        RemovePropW(hwnd, L"Picarina.TrayBlur");
        RemovePropW(hwnd, L"Picarina.TrayButtonsUp");
        RemoveWindowSubclass(hwnd, tray_menu_proc, width);
    }
    LRESULT result = DefSubclassProc(hwnd, msg, wp, lp);
    if (msg == WM_SIZE && wp != SIZE_MINIMIZED) round_card(hwnd, width, geometry);
    if (msg == WM_SETTINGCHANGE || msg == WM_THEMECHANGED || msg == WM_DWMCOMPOSITIONCHANGED) {
        clear_card_backdrop(hwnd);
    }
    return result;
}

uint64_t pp_win_setup_tray_menu(const uint8_t *title, size_t len, uint32_t width, uint32_t radius, uint32_t inset) {
    HWND hwnd = find_own_window_by_title(title, len);
    DWORD_PTR geometry = MAKELONG(radius, inset);
    if (!hwnd || !SetWindowSubclass(hwnd, tray_menu_proc, width, geometry)) return 0;
    set_window_icons(hwnd);
    SetPropW(hwnd, L"Picarina.TrayMenu", (HANDLE)(uintptr_t)1);
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    LONG_PTR next = (ex & ~(LONG_PTR)WS_EX_NOACTIVATE) | WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
    if (ex != next) SetWindowLongPtrW(hwnd, GWL_EXSTYLE, next);
    BOOL cloak = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
    clear_card_backdrop(hwnd);
    round_card(hwnd, width, geometry);
    return (uint64_t)(uintptr_t)hwnd;
}

int32_t pp_win_reveal_tray_menu(uint64_t handle) {
    HWND hwnd = (HWND)(uintptr_t)handle;
    if (!hwnd || !IsWindow(hwnd) || !GetPropW(hwnd, L"Picarina.TrayMenu")) return 0;
    BOOL cloak = FALSE;
    DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);
    return GetForegroundWindow() == hwnd ? 1 : 0;
}

uint32_t pp_win_tray_menu_state(uint64_t handle) {
    HWND hwnd = (HWND)(uintptr_t)handle;
    if (!hwnd || !IsWindow(hwnd) || !GetPropW(hwnd, L"Picarina.TrayMenu")) return 0;
    uint32_t flags = 0;
    if (IsWindowVisible(hwnd)) flags |= 1u;
    if (GetForegroundWindow() == hwnd) flags |= 2u;
    if (GetPropW(hwnd, L"Picarina.TrayBlur")) flags |= 4u;
    bool down = (GetAsyncKeyState(VK_LBUTTON) < 0) ||
                (GetAsyncKeyState(VK_RBUTTON) < 0) ||
                (GetAsyncKeyState(VK_MBUTTON) < 0);
    if (!down) {
        SetPropW(hwnd, L"Picarina.TrayButtonsUp", (HANDLE)(uintptr_t)1);
    } else if (GetPropW(hwnd, L"Picarina.TrayButtonsUp")) {
        POINT p = {0};
        if (GetCursorPos(&p)) {
            HWND over = WindowFromPoint(p);
            if (over != hwnd && !IsChild(hwnd, over)) flags |= 8u;
        }
    }
    return flags;
}

void pp_win_close_tray_menu(uint64_t handle, uint64_t restore_foreground) {
    HWND hwnd = (HWND)(uintptr_t)handle;
    if (hwnd && IsWindow(hwnd) && GetPropW(hwnd, L"Picarina.TrayMenu")) {
        if (ShowWindow(hwnd, SW_HIDE)) shot_hidden_at = GetTickCount64();
    }
    HWND prev = (HWND)(uintptr_t)restore_foreground;
    if (prev && IsWindow(prev) && !IsIconic(prev) && prev != hwnd && !GetPropW(prev, L"Picarina.TrayMenu")) {
        SetForegroundWindow(prev);
    }
}

int32_t pp_win_card_file(uint64_t handle, const uint8_t *path, size_t len) {
    HWND hwnd = (HWND)(uintptr_t)handle;
    if (!hwnd || !GetPropW(hwnd, L"Picarina.Card")) return 0;
    free(RemovePropW(hwnd, L"Picarina.File"));
    if (!len) return 1;
    wchar_t *copy = utf8_to_wide_alloc(path, len);
    if (!copy) return 0;
    if (SetPropW(hwnd, L"Picarina.File", copy)) return 1;
    free(copy);
    return 0;
}

uint32_t pp_win_card_refresh_hz(uint64_t handle) {
    HMONITOR monitor = MonitorFromWindow((HWND)(uintptr_t)handle, MONITOR_DEFAULTTONULL);
    MONITORINFOEXW info = {.cbSize = sizeof(info)};
    DEVMODEW mode = {.dmSize = sizeof(mode)};
    if (!monitor || !GetMonitorInfoW(monitor, (MONITORINFO *)&info) ||
        !EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode)) return 0;
    return mode.dmDisplayFrequency;
}

uint32_t pp_win_card_input(uint64_t handle) {
    HWND hwnd = (HWND)(uintptr_t)handle;
    if (!hwnd || !IsWindowVisible(hwnd) || !GetPropW(hwnd, L"Picarina.Card")) return 0;
    POINT p;
    // The host consumes WM_MOUSELEAVE. Sample the actual topmost window,
    // even while the panel moves underneath a stationary cursor.
    uint32_t flags = 1;
    if (GetCursorPos(&p) && WindowFromPoint(p) == hwnd &&
        SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(p.x, p.y)) == HTCLIENT) flags |= 2;
    if (RemovePropW(hwnd, L"Picarina.DragEnded")) flags |= 4;
    return flags;
}

uint64_t pp_win_foreground(void) {
    HWND hwnd = GetForegroundWindow();
    // Repeating the shortcut while the chooser itself is active must not replace
    // the original paste destination with the popup.
    if (!hwnd || GetPropW(hwnd, L"Picarina.Card")) return 0;
    return (uint64_t)(uintptr_t)hwnd;
}

int32_t pp_win_card_focus(const uint8_t *title, size_t len, uint64_t target, int32_t activate) {
    HWND hwnd = find_own_window_by_title(title, len);
    HWND previous = (HWND)(uintptr_t)target;
    HWND current = GetForegroundWindow();
    if (!hwnd) return 0;
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    LONG_PTR next = activate ? style & ~(LONG_PTR)WS_EX_NOACTIVATE : style | WS_EX_NOACTIVATE;
    if (style != next) SetWindowLongPtrW(hwnd, GWL_EXSTYLE, next);
    if (activate) {
        // Never take focus back if the user switched apps during image decoding.
        if (current != hwnd && current != previous) return 0;
        if (current != hwnd) SetForegroundWindow(hwnd);
        if (GetForegroundWindow() != hwnd) return 0;
        SetFocus(hwnd);
        return GetFocus() == hwnd;
    }
    if (current == hwnd && IsWindow(previous) && !IsIconic(previous)) {
        SetForegroundWindow(previous);
    }
    return GetForegroundWindow() == previous;
}

// ---- Frameless Settings window subclass (Win11 rounded corners, shadow, resize, drag) ----

static LRESULT CALLBACK frameless_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    WNDPROC tool_proc = (WNDPROC)GetPropW(hwnd, L"Picarina.ToolProc");
    WNDPROC orig = tool_proc ? tool_proc : g_orig_settings_wndproc;
    if (msg == WM_CONTEXTMENU) { request_edit_menu(hwnd, lp); return 0; }
    switch (msg) {
        case WM_DROPFILES:
            if (tool_proc) {
                HDROP old = (HDROP)RemovePropW(hwnd, L"Picarina.ToolDrop");
                if (old) DragFinish(old);
                if (!SetPropW(hwnd, L"Picarina.ToolDrop", (HANDLE)wp)) DragFinish((HDROP)wp);
                return 0;
            }
            if (g_image_drop) DragFinish(g_image_drop);
            g_image_drop = (HDROP)wp;
            return 0;
        case WM_NCCALCSIZE:
            if (wp == TRUE) {
                if (IsZoomed(hwnd)) {
                    NCCALCSIZE_PARAMS *params = (NCCALCSIZE_PARAMS *)lp;
                    UINT dpi = GetDpiForWindow(hwnd);
                    if (dpi == 0u) dpi = 96u;
                    int fx = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                    int fy = GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                    params->rgrc[0].left += fx;
                    params->rgrc[0].top += fy;
                    params->rgrc[0].right -= fx;
                    params->rgrc[0].bottom -= fy;
                }
                return 0;
            }
            break;

        case WM_NCPAINT:
            return 0;

        case WM_NCACTIVATE:
            // lParam = -1 lets DWM track activation without repainting the (removed) native frame.
            return orig ? CallWindowProcW(orig, hwnd, msg, wp, -1) : DefWindowProcW(hwnd, msg, wp, -1);

        case WM_NCHITTEST: {
            if (tool_proc && GetPropW(hwnd, L"Picarina.Fullscreen")) return HTCLIENT;
            int x = (int)(short)LOWORD(lp);
            int y = (int)(short)HIWORD(lp);
            UINT dpi = GetDpiForWindow(hwnd);
            if (dpi == 0u) dpi = 96u;
            if (!IsZoomed(hwnd)) {
                RECT rc;
                if (GetWindowRect(hwnd, &rc)) {
                    int b = (int)((6u * dpi) / 96u);
                    if (b < 6) b = 6;
                    bool on_l = (x >= rc.left && x < rc.left + b);
                    bool on_r = (x <= rc.right && x > rc.right - b);
                    bool on_t = (y >= rc.top && y < rc.top + b);
                    bool on_b = (y <= rc.bottom && y > rc.bottom - b);
                    if (on_t && on_l) return HTTOPLEFT;
                    if (on_t && on_r) return HTTOPRIGHT;
                    if (on_b && on_l) return HTBOTTOMLEFT;
                    if (on_b && on_r) return HTBOTTOMRIGHT;
                    if (on_l) return HTLEFT;
                    if (on_r) return HTRIGHT;
                    if (on_t) return HTTOP;
                    if (on_b) return HTBOTTOM;
                }
            }
            POINT pt = { x, y };
            RECT cr;
            if (ScreenToClient(hwnd, &pt) && GetClientRect(hwnd, &cr)) {
                float unit = 96.0f / (float)dpi;
                float dy = pt.y * unit;
                float dx = (pt.x - cr.right) * unit;
                if (tool_proc) {
                    float scale = (float)(uintptr_t)GetPropW(hwnd, L"Picarina.ToolScale") / 1000.0f;
                    return PtInRect(&cr, pt) && dy < 55 * scale && dx < -100 * scale ? HTCAPTION : HTCLIENT;
                }
                if (PtInRect(&cr, pt) && dy < g_drag_bottom) {
                    for (size_t i = 0; i < g_drag_count; ++i) {
                        const float *r = g_drag_buttons[i];
                        if (dx >= r[0] && dy >= r[1] && dx < r[2] && dy < r[3])
                            return HTCLIENT;
                    }
                    return HTCAPTION;
                }
            }
            break;
        }

        case WM_DESTROY:
            if (!tool_proc && session) {
                WINDOWPLACEMENT pos = {0};
                pos.length = sizeof(pos);
                if (GetWindowPlacement(hwnd, &pos)) {
                    pos.showCmd = IsZoomed(hwnd) ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
                    session->placement = pos;
                }
            }
            break;

        case WM_NCDESTROY:
            if (tool_proc) {
                HDROP drop = (HDROP)RemovePropW(hwnd, L"Picarina.ToolDrop");
                if (drop) DragFinish(drop);
                HWND parent = RemovePropW(hwnd, L"Picarina.ModalOwner");
                if (parent && IsWindow(parent)) EnableWindow(parent, TRUE);
                free(RemovePropW(hwnd, L"Picarina.Fullscreen"));
                RemovePropW(hwnd, L"Picarina.ToolScale");
                RemovePropW(hwnd, L"Picarina.ToolProc");
                SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)orig);
                return CallWindowProcW(orig, hwnd, msg, wp, lp);
            }
            disable_window_drop(hwnd);
            if (g_image_drop) {
                DragFinish(g_image_drop);
                g_image_drop = NULL;
            }
            if (orig) {
                SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)orig);
            }
            RemovePropW(hwnd, L"Picarina.Settings");
            g_settings_hwnd = NULL;
            g_orig_settings_wndproc = NULL;
            if (orig) {
                return CallWindowProcW(orig, hwnd, msg, wp, lp);
            }
            return DefWindowProcW(hwnd, msg, wp, lp);

        default:
            break;
    }
    LRESULT result = orig ? CallWindowProcW(orig, hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_ACTIVATE || msg == WM_SETTINGCHANGE) {
        apply_solid_dark_chrome(hwnd);
    }
    return result;
}

static void apply_frameless_style(HWND hwnd) {
    // Drop the native caption so DWM cannot paint an accent title strip over the client area.
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    style &= ~(LONG_PTR)WS_CAPTION;
    style |= (LONG_PTR)(WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    SetWindowLongPtrW(hwnd, GWL_STYLE, style);

    // Request Windows 11 rounded corners and keep subtle DWM drop shadow.
    int corner = 2; // DWMWCP_ROUND
    (void)DwmSetWindowAttribute(hwnd, 33u /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner, (DWORD)sizeof(corner));

    BOOL dark = TRUE;
    (void)DwmSetWindowAttribute(hwnd, 20u /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, (DWORD)sizeof(dark));
    apply_solid_dark_chrome(hwnd);
    MARGINS m = { 0, 0, 1, 0 };
    (void)DwmExtendFrameIntoClientArea(hwnd, &m);

    SetWindowPos(
        hwnd,
        NULL,
        0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED
    );
}

int32_t pp_win_canvas_modifiers(uint64_t handle) {
    if (!handle || GetActiveWindow() != (HWND)(uintptr_t)handle) return 0;
    return (GetKeyState(VK_SPACE) < 0 ? 8 : 0) | (GetKeyState('Z') < 0 && GetKeyState(VK_CONTROL) >= 0 ? 16 : 0);
}

uint64_t pp_win_tool_window(const uint8_t *title, size_t len, uint32_t scale, int32_t drop, uint64_t owner) {
    HWND hwnd = find_own_window_by_title(title, len);
    if (!hwnd) return 0;
    SetPropW(hwnd, L"Picarina.ToolScale", (HANDLE)(uintptr_t)scale);
    if (!GetPropW(hwnd, L"Picarina.ToolProc")) {
        WNDPROC original = (WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
        if (!original || !SetPropW(hwnd, L"Picarina.ToolProc", (HANDLE)original)) return 0;
        if (!SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)frameless_wnd_proc)) {
            RemovePropW(hwnd, L"Picarina.ToolProc");
            return 0;
        }
        set_window_icons(hwnd);
        apply_frameless_style(hwnd);
        if (drop) DragAcceptFiles(hwnd, TRUE);
        HWND parent = (HWND)(uintptr_t)owner;
        if (parent && parent != hwnd && GetWindowThreadProcessId(parent, NULL) == GetCurrentThreadId() &&
            GetPropW(parent, L"Picarina.ToolProc") && IsWindowEnabled(parent) &&
            SetPropW(hwnd, L"Picarina.ModalOwner", parent)) {
            SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, (LONG_PTR)parent);
            EnableWindow(parent, FALSE);
        }
        // STARTF_USESHOWWINDOW / SW_HIDE can swallow Blood's first ShowWindow
        // after a background launch. Retry only on initial tool attachment,
        // never on subsequent frames, minimization or a DPI change.
        if (!IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOW);
    }
    return (uint64_t)(uintptr_t)hwnd;
}

int32_t pp_win_tool_fullscreen(uint64_t handle, int32_t full) {
    HWND hwnd = (HWND)(uintptr_t)handle;
    if (!GetPropW(hwnd, L"Picarina.ToolProc")) return 0;
    const wchar_t *key = L"Picarina.Fullscreen";
    WINDOWPLACEMENT *previous = GetPropW(hwnd, key);
    if (!!previous == !!full) return 1;
    if (full) {
        MONITORINFO m = {.cbSize = sizeof(m)};
        if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &m)) return 0;
        previous = calloc(1, sizeof(*previous));
        if (!previous) return 0;
        previous->length = sizeof(*previous);
        if (!GetWindowPlacement(hwnd, previous) || !SetPropW(hwnd, key, previous)) {
            free(previous);
            return 0;
        }
        if (IsZoomed(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        RECT r = m.rcMonitor;
        SetWindowLongPtrW(hwnd, GWL_STYLE, (GetWindowLongPtrW(hwnd, GWL_STYLE) & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        if (SetWindowPos(hwnd, HWND_TOP, r.left, r.top, r.right-r.left, r.bottom-r.top,
                         SWP_NOACTIVATE | SWP_FRAMECHANGED)) return 1;
    }
    RemovePropW(hwnd, key);
    SetWindowLongPtrW(hwnd, GWL_STYLE, (GetWindowLongPtrW(hwnd, GWL_STYLE) & ~WS_POPUP) | WS_SYSMENU);
    apply_frameless_style(hwnd);
    SetWindowPlacement(hwnd, previous);
    free(previous);
    return !full;
}

int64_t pp_win_tool_drop(uint64_t handle, uint8_t *dst, size_t cap) {
    HWND hwnd = (HWND)(uintptr_t)handle;
    HDROP drop = (HDROP)GetPropW(hwnd, L"Picarina.ToolDrop");
    if (!drop) return 0;
    wchar_t path[32768];
    int64_t n = DragQueryFileW(drop, 0, path, ARRAYSIZE(path)) ? copy_wide_to_utf8_buf(path, dst, cap) : 0;
    if (n >= 0) {
        RemovePropW(hwnd, L"Picarina.ToolDrop");
        DragFinish(drop);
    }
    return n;
}

static void prepare_settings_placement(HWND hwnd) {
    // SetWindowPlacement can show even a hidden HWND. Keep it cloaked
    // through the first present, just like the floating cards.
    BOOL cloak = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
    if (session && session->placement.length == sizeof(WINDOWPLACEMENT))
        SetWindowPlacement(hwnd, &session->placement);
}

int32_t pp_win_setup_frameless(const uint8_t *title_utf8, size_t title_len) {
    HWND hwnd = find_own_window_by_title(title_utf8, title_len);
    if (!hwnd) {
        return 0;
    }
    set_window_icons(hwnd);
    if (hwnd == g_settings_hwnd && g_orig_settings_wndproc != NULL) {
        return 1;
    }
    g_orig_settings_wndproc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)frameless_wnd_proc);
    if (!g_orig_settings_wndproc) return 0;
    g_settings_hwnd = hwnd;
    SetPropW(hwnd, L"Picarina.Settings", (HANDLE)(uintptr_t)1);
    enable_window_drop(hwnd);

    apply_frameless_style(hwnd);
    prepare_settings_placement(hwnd);
    return 1;
}

static HWND settings_hwnd_or_find(void) {
    if (g_settings_hwnd) {
        return g_settings_hwnd;
    }
    return find_own_window_by_title((const uint8_t *)"Picarina Settings", sizeof("Picarina Settings") - 1);
}

int32_t pp_win_sync_settings_client_size(void);

int32_t pp_win_settings_motion(void) {
    HWND hwnd = settings_hwnd_or_find();
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return 0;
    BOOL enabled = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
    return enabled ? 2 : 1;
}

int32_t pp_win_get_settings_client_size(int32_t *wh, size_t cap) {
    HWND hwnd = settings_hwnd_or_find();
    RECT cr;
    if (!wh || cap < 2u || !hwnd) {
        return 0;
    }
    if (!GetClientRect(hwnd, &cr) || cr.right <= cr.left || cr.bottom <= cr.top) {
        return 0;
    }
    wh[0] = (int32_t)(cr.right - cr.left);
    wh[1] = (int32_t)(cr.bottom - cr.top);
    return 1;
}

int32_t pp_win_set_settings_window_size(int32_t w, int32_t h) {
    HWND hwnd = settings_hwnd_or_find();
    if (!hwnd || w < 1 || h < 1) {
        return 0;
    }
    if (IsZoomed(hwnd)) {
        return pp_win_sync_settings_client_size();
    }
    SetWindowPos(hwnd, NULL, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    return 1;
}

int32_t pp_win_sync_settings_client_size(void) {
    HWND hwnd = settings_hwnd_or_find();
    RECT cr;
    if (!hwnd) {
        return 0;
    }
    if (!GetClientRect(hwnd, &cr) || cr.right <= cr.left || cr.bottom <= cr.top) {
        return 0;
    }
    SendMessageW(hwnd, WM_SIZE, SIZE_RESTORED, MAKELPARAM(cr.right - cr.left, cr.bottom - cr.top));
    return 1;
}

void pp_win_set_drag_regions(float bottom, const float *buttons, size_t len) {
    g_drag_bottom = 0;
    if (len % 4 || len > sizeof(g_drag_buttons) / sizeof(float)) return;
    g_drag_count = len / 4;
    if (len) memcpy(g_drag_buttons, buttons, len * sizeof(float));
    g_drag_bottom = bottom;
}

int32_t pp_win_start_drag(const uint8_t *title_utf8, size_t title_len) {
    HWND hwnd = find_own_window_by_title(title_utf8, title_len);
    if (!hwnd) {
        return 0;
    }
    POINT pt = { 0, 0 };
    GetCursorPos(&pt);
    ReleaseCapture();
    SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(pt.x, pt.y));
    return 1;
}

int32_t pp_win_minimize(const uint8_t *title_utf8, size_t title_len) {
    HWND hwnd = find_own_window_by_title(title_utf8, title_len);
    if (!hwnd) {
        return 0;
    }
    ShowWindow(hwnd, SW_MINIMIZE);
    return 1;
}

int32_t pp_win_toggle_maximize(const uint8_t *title_utf8, size_t title_len) {
    HWND hwnd = find_own_window_by_title(title_utf8, title_len);
    if (!hwnd) {
        return 0;
    }
    ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
    return 1;
}

int32_t pp_win_is_maximized(const uint8_t *title_utf8, size_t title_len) {
    HWND hwnd = find_own_window_by_title(title_utf8, title_len);
    if (!hwnd) {
        return 0;
    }
    return IsZoomed(hwnd) ? 1 : 0;
}

int64_t pp_win_get_app_icon_rgba(uint8_t *buf, size_t buf_cap) {
    return copy_bytes_to_buf(PP_ICON_64_RGBA, sizeof(PP_ICON_64_RGBA), buf, buf_cap);
}

// ---- Desktop file dialogs & URL launcher (replaces ui.desktop) ----

// Explorer-style dialogs return a directory followed by NUL-separated names.
static int64_t dialog_paths(const wchar_t *path, uint8_t *buf, size_t cap) {
    size_t dir = wcslen(path);
    const wchar_t *file = path + dir + 1;
    if (!*file) return copy_wide_to_utf8_buf(path, buf, cap);
    int64_t used = 0;
    while (*file) {
        size_t len = wcslen(file);
        wchar_t *full = malloc((dir + len + 2) * sizeof(wchar_t));
        if (!full) return 0;
        swprintf(full, dir + len + 2, L"%ls%ls%ls", path, dir && path[dir - 1] == L'\\' ? L"" : L"\\", file);
        bool ok = append_file_path(buf, cap, &used, full);
        free(full);
        if (!ok) return 0;
        file += len + 1;
    }
    return (size_t)used > cap ? -used : used;
}

#include "capture_options.h"

// Build Win32 name/pattern pairs without exposing wildcards or NULs to translation.
static const wchar_t *file_dialog_filter(int kind, wchar_t *out, size_t cap) {
    PpLang lang = pp_ui_lang();
    const wchar_t *images = L"*.png;*.jpg;*.jpeg;*.webp;*.bmp;*.gif;*.ico;*.svg;*.avif;*.tif;*.tiff;*.jxl";
    const wchar_t *name = kind == 1 ? tr_shell_json(lang) : kind == 2 ? tr_shell_app(lang) :
                          kind == 3 ? tr_shell_model(lang) : tr_shell_pictures(lang);
    const wchar_t *mask = kind == 1 ? L"*.json" : kind == 2 ? L"*.exe" : kind == 3 ? L"*.onnx" : images;
    int n = swprintf(out, cap, L"%ls (%ls)", name, mask);
    if (n < 0 || (size_t)n >= cap) return NULL;
    size_t used = (size_t)n + 1;
    const wchar_t *entries[] = {mask, tr_shell_all(lang), L"*.*"};
    int count = (kind == 2 || kind == 3) ? 1 : 3;
    for (int i = 0; i < count; ++i) {
        size_t len = wcslen(entries[i]) + 1;
        if (used + len >= cap) return NULL;
        memcpy(out + used, entries[i], len * sizeof(wchar_t));
        used += len;
    }
    out[used] = 0;
    return out;
}

int64_t pp_win_open_file_dialog(int32_t filter_kind, uint8_t *buf, size_t buf_cap) {
    // Keep the selection for the second call when the UTF-8 result exceeds buf_cap.
    static wchar_t path[65536];
    static bool retry;
    if (retry) {
        retry = false;
        return dialog_paths(path, buf, buf_cap);
    }
    memset(path, 0, sizeof(path));
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_settings_hwnd;
    wchar_t filter[512];
    ofn.lpstrFilter = file_dialog_filter(filter_kind, filter, ARRAYSIZE(filter));
    PpLang lang = pp_ui_lang();
    ofn.lpstrTitle = filter_kind == 1 ? tr_shell_import(lang) : filter_kind == 2 ? tr_shell_choose_app(lang) :
                     filter_kind == 3 ? tr_shell_choose_model(lang) : tr_shell_images(lang);
    ofn.lpstrFile = path;
    ofn.nMaxFile = (DWORD)(sizeof(path) / sizeof(path[0]));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (filter_kind == 0) ofn.Flags |= OFN_ALLOWMULTISELECT | OFN_EXPLORER;
    if (!GetOpenFileNameW(&ofn)) {
        return 0;
    }
    int64_t n = dialog_paths(path, buf, buf_cap);
    retry = n < 0;
    return n;
}

int64_t pp_win_choose_folder(const uint8_t *initial, size_t len, uint8_t *buf, size_t cap) {
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(init)) return -1;
    IFileOpenDialog *dialog = NULL;
    IShellItem *item = NULL;
    PWSTR path = NULL;
    int64_t result = -1;
    HRESULT hr = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IFileOpenDialog, (void **)&dialog);
    if (SUCCEEDED(hr)) {
        FILEOPENDIALOGOPTIONS flags;
        hr = dialog->lpVtbl->GetOptions(dialog, &flags);
        if (SUCCEEDED(hr)) hr = dialog->lpVtbl->SetOptions(dialog,
            flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
        dialog->lpVtbl->SetTitle(dialog, tr_shell_folder(pp_ui_lang()));
        if (len) {
            wchar_t *dir = utf8_to_wide_alloc(initial, len);
            IShellItem *start = NULL;
            if (dir && SUCCEEDED(SHCreateItemFromParsingName(dir, NULL, &IID_IShellItem, (void **)&start))) {
                dialog->lpVtbl->SetFolder(dialog, start);
                start->lpVtbl->Release(start);
            }
            free(dir);
        }
        if (SUCCEEDED(hr)) hr = dialog->lpVtbl->Show(dialog, g_settings_hwnd);
        if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) result = 0;
        if (SUCCEEDED(hr)) hr = dialog->lpVtbl->GetResult(dialog, &item);
        if (SUCCEEDED(hr)) hr = item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &path);
        if (SUCCEEDED(hr)) result = copy_wide_to_utf8_buf(path, buf, cap);
        CoTaskMemFree(path);
        if (item) item->lpVtbl->Release(item);
        dialog->lpVtbl->Release(dialog);
    }
    CoUninitialize();
    return result;
}

// CREATE_NEW also protects against races with another application. Only a
// collision (0) should cause the caller to try another name.
int32_t pp_win_write_new(const uint8_t *path, size_t len, const uint8_t *data, size_t size) {
    wchar_t *name = utf8_to_wide_alloc(path, len);
    if (!name) return -1;
    HANDLE file = CreateFileW(name, GENERIC_WRITE | DELETE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    // A drop folder can allow writes without granting delete access.
    if (file == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED)
        file = CreateFileW(name, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        free(name);
        return error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS ? 0 : -1;
    }
    size_t offset = 0;
    while (offset < size) {
        DWORD written = 0, chunk = (DWORD)(size - offset > 0x1000000u ? 0x1000000u : size - offset);
        if (!WriteFile(file, data + offset, chunk, &written, NULL) || !written) break;
        offset += written;
    }
    if (offset != size) {
        // Only discard the file we created, never a replacement at its path.
        FILE_DISPOSITION_INFO discard = { TRUE };
        SetFileInformationByHandle(file, FileDispositionInfo, &discard, sizeof(discard));
    }
    BOOL ok = CloseHandle(file) && offset == size;
    free(name);
    return ok ? 1 : -1;
}

int64_t pp_win_save_file_dialog(
    const uint8_t *default_name,
    size_t default_len,
    uint8_t *buf,
    size_t buf_cap
) {
    wchar_t path[4096];
    path[0] = L'\0';
    if (default_name && default_len > 0u) {
        wchar_t *wdef = utf8_to_wide_alloc(default_name, default_len);
        if (wdef) {
            wcscpy_s(path, sizeof(path) / sizeof(path[0]), wdef);
            free(wdef);
        }
    }
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = NULL;
    wchar_t filter[512];
    ofn.lpstrFilter = file_dialog_filter(1, filter, ARRAYSIZE(filter));
    ofn.lpstrDefExt = L"json";
    ofn.lpstrTitle = tr_shell_export(pp_ui_lang());
    ofn.lpstrFile = path;
    ofn.nMaxFile = (DWORD)(sizeof(path) / sizeof(path[0]));
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&ofn)) {
        return 0;
    }
    return copy_wide_to_utf8_buf(path, buf, buf_cap);
}

int32_t pp_win_open_url(const uint8_t *url_utf8, size_t url_len) {
    if (!url_utf8 || url_len < 8u || url_len > 2048u) {
        return 0;
    }
    bool is_http = (url_len >= 7u && memcmp(url_utf8, "http://", 7u) == 0);
    bool is_https = (url_len >= 8u && memcmp(url_utf8, "https://", 8u) == 0);
    if (!is_http && !is_https) {
        return 0;
    }
    wchar_t *wurl = utf8_to_wide_alloc(url_utf8, url_len);
    if (!wurl) {
        return 0;
    }
    INT_PTR rc = (INT_PTR)ShellExecuteW(NULL, L"open", wurl, NULL, NULL, SW_SHOWNORMAL);
    free(wurl);
    return rc > 32 ? 1 : 0;
}

int32_t pp_win_rename_file(
    const uint8_t *old_utf8,
    size_t old_len,
    const uint8_t *new_utf8,
    size_t new_len
) {
    wchar_t *wold = utf8_to_wide_alloc(old_utf8, old_len);
    wchar_t *wnew = utf8_to_wide_alloc(new_utf8, new_len);
    if (!wold || !wnew) {
        free(wold);
        free(wnew);
        return 0;
    }
    BOOL ok = MoveFileExW(wold, wnew, 0);
    free(wold);
    free(wnew);
    return ok ? 1 : 0;
}

uint64_t pp_win_unix_secs(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER ui;
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    const uint64_t epoch_diff = 116444736000000000ULL;
    if (ui.QuadPart < epoch_diff) {
        return 0uLL;
    }
    return (ui.QuadPart - epoch_diff) / 10000000ULL;
}

void pp_win_sleep_ms(uint32_t ms) {
    Sleep(ms);
}

int64_t pp_win_get_exe_dir(uint8_t *buf, size_t buf_cap) {
    wchar_t path[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(NULL, path, (DWORD)(sizeof(path) / sizeof(path[0])));
    if (n == 0u || n >= (DWORD)(sizeof(path) / sizeof(path[0]))) {
        return 0;
    }
    while (n > 0u && path[n - 1u] != L'\\' && path[n - 1u] != L'/') {
        path[--n] = L'\0';
    }
    while (n > 0u && (path[n - 1u] == L'\\' || path[n - 1u] == L'/')) {
        path[--n] = L'\0';
    }
    return copy_wide_to_utf8_buf(path, buf, buf_cap);
}

int64_t pp_win_get_cwd(uint8_t *buf, size_t buf_cap) {
    wchar_t path[MAX_PATH * 4];
    DWORD n = GetCurrentDirectoryW((DWORD)(sizeof(path) / sizeof(path[0])), path);
    if (n == 0u || n >= (DWORD)(sizeof(path) / sizeof(path[0]))) {
        return 0;
    }
    while (n > 0u && (path[n - 1u] == L'\\' || path[n - 1u] == L'/')) {
        path[--n] = L'\0';
    }
    return copy_wide_to_utf8_buf(path, buf, buf_cap);
}
