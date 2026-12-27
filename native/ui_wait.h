#pragma once

// Add the tray and worker signals after the host's wake and frame handles,
// so the host can still recognise a consumed frame-latency token.
extern HANDLE pp_win_session_pending(void);
extern HANDLE pp_win_worker_pending(void);

static DWORD pp_wait_for_ui(HANDLE *handles, DWORD count, DWORD timeout, HANDLE *timer) {
    HANDLE pending = pp_win_session_pending();
    HANDLE worker = pp_win_worker_pending();
    if (pending) handles[count++] = pending;
    if (worker) handles[count++] = worker;
    // The runner's ordinary multi-window poll is 16 ms. Only use a precise
    // timer for shorter animation deadlines without a live display link.
    if (timer && timeout && timeout < 16u) {
        if (!*timer) {
            // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION (Windows 10 1803).
            *timer = CreateWaitableTimerExW(NULL, NULL, 2u, TIMER_MODIFY_STATE | SYNCHRONIZE);
            if (!*timer) *timer = INVALID_HANDLE_VALUE;
        }
        LARGE_INTEGER due = {.QuadPart = -(LONGLONG)timeout * 10000};
        if (*timer != INVALID_HANDLE_VALUE && SetWaitableTimer(*timer, &due, 0, NULL, NULL, FALSE)) {
            handles[count] = *timer;
            DWORD result = MsgWaitForMultipleObjectsEx(count + 1, handles, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (result != WAIT_OBJECT_0 + count) CancelWaitableTimer(*timer);
            return result;
        }
    }
    return MsgWaitForMultipleObjectsEx(count, handles, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
}
