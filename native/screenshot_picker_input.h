#pragma once

// A layered window is not a mouse target at pixels with zero alpha. Keep
// hover working in the application underneath. Route only picker gestures
// while the tool is visible, with no screen reads or drawing in the hook.
enum { PICKER_MOVED = WM_APP + 93 };

typedef struct {
    HWND hwnd;
    HDESK desktop;
    HANDLE thread, ready, stop;
    int x, y;
    DWORD last_motion;
    volatile LONG motion_pending;
    bool installed, left_down, right_down;
} PickerInput;

static _Thread_local PickerInput *picker_receiver;

static WPARAM picker_modifiers(void) {
    return (GetAsyncKeyState(VK_CONTROL) < 0 ? MK_CONTROL : 0) |
           (GetAsyncKeyState(VK_SHIFT) < 0 ? MK_SHIFT : 0);
}

static bool picker_route_mouse(PickerInput *input, UINT msg, POINT screen, DWORD data, WPARAM keys) {
    POINT client = {screen.x-input->x, screen.y-input->y};
    switch (msg) {
    case WM_LBUTTONDOWN:
        keys |= MK_LBUTTON;
        break;
    case WM_LBUTTONUP:
        // The release of the click that opened the tool belongs to the tray.
        if (!input->left_down) return false;
        break;
    case WM_RBUTTONDOWN:
        input->right_down = true;
        return true;
    case WM_RBUTTONUP:
        if (!input->right_down) return false;
        input->right_down = false;
        // Cancel after swallowing both halves of the context click.
        msg = WM_CANCELMODE;
        break;
    case WM_MOUSEWHEEL:
        client = screen; // WM_MOUSEWHEEL always carries screen coordinates.
        keys = MAKEWPARAM(keys, HIWORD(data));
        break;
    default:
        return false;
    }
    if (!PostMessageW(input->hwnd, msg, keys, MAKELPARAM(client.x, client.y))) return false;
    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) input->left_down = msg == WM_LBUTTONDOWN;
    return true;
}

static LRESULT CALLBACK picker_mouse_hook(int code, WPARAM msg, LPARAM lp) {
    PickerInput *input = picker_receiver;
    if (code == HC_ACTION && input) {
        const MSLLHOOKSTRUCT *mouse = (const MSLLHOOKSTRUCT *)lp;
        if (msg == WM_MOUSEMOVE) {
            // Coalesce high-rate mice. The UI reads the latest position when
            // it wakes, so a slow frame cannot leave a backlog of old points.
            if (mouse->time-input->last_motion >= 8 && !InterlockedExchange(&input->motion_pending, 1)) {
                input->last_motion = mouse->time;
                if (!PostMessageW(input->hwnd, PICKER_MOVED, 0, 0))
                    InterlockedExchange(&input->motion_pending, 0);
            }
        } else if (picker_route_mouse(input, (UINT)msg, mouse->pt, mouse->mouseData, picker_modifiers()))
            return 1;
    }
    return CallNextHookEx(NULL, code, msg, lp);
}

// The tray and --grab can run in separate processes. This short-lived pump
// keeps hardware input independent of GPU readback and the UI message queue.
static DWORD WINAPI picker_input_thread(void *arg) {
    PickerInput *input = arg;
    HHOOK hook = NULL;
    if (GetThreadDesktop(GetCurrentThreadId()) == input->desktop || SetThreadDesktop(input->desktop)) {
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        picker_receiver = input;
        hook = SetWindowsHookExW(WH_MOUSE_LL, picker_mouse_hook, GetModuleHandleW(NULL), 0);
    }
    input->installed = hook != NULL;
    SetEvent(input->ready);
    if (hook) {
        while (MsgWaitForMultipleObjectsEx(1, &input->stop, INFINITE, QS_ALLINPUT,
                                            MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0+1) {
            MSG msg;
            while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        }
        UnhookWindowsHookEx(hook);
    }
    picker_receiver = NULL;
    return 0;
}

static bool picker_input_start(PickerInput *input, HWND hwnd, int x, int y) {
    *input = (PickerInput){.hwnd=hwnd, .x=x, .y=y, .desktop=GetThreadDesktop(GetCurrentThreadId())};
    input->ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    input->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!input->ready || !input->stop) return false;
    input->thread = CreateThread(NULL, 0, picker_input_thread, input, 0, NULL);
    return input->thread && WaitForSingleObject(input->ready, 3000) == WAIT_OBJECT_0 && input->installed;
}

static void picker_input_stop(PickerInput *input) {
    if (input->thread) {
        SetEvent(input->stop);
        WaitForSingleObject(input->thread, INFINITE);
        CloseHandle(input->thread);
    }
    if (input->stop) CloseHandle(input->stop);
    if (input->ready) CloseHandle(input->ready);
    *input = (PickerInput){0};
}
