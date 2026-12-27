#pragma once

// Preserve Blood's non-blocking, monotonically increasing submission tokens.
// Windows 10 drivers may expose Device5 but decline fence creation. Event
// queries on the same immediate context then provide conservative completion.
static bool create_sync(UiGpu *g) {
    UiWinShared *s = g->shared;
    if (s->device5 && s->ctx4 &&
        SUCCEEDED(ID3D11Device5_CreateFence(s->device5, g->completed, D3D11_FENCE_FLAG_NONE,
                                           &IID_ID3D11Fence, (void **)&g->fence))) {
        if (!g->headless) return true;
        g->fence_event = CreateEventW(NULL, FALSE, FALSE, NULL);
        return g->fence_event != NULL;
    }
    D3D11_QUERY_DESC desc = { .Query = D3D11_QUERY_EVENT };
    for (unsigned i = 0; i < ARRAYSIZE(g->events); ++i)
        if (FAILED(ID3D11Device_CreateQuery(s->device, &desc, &g->events[i]))) return false;
    return true;
}

// Called with the context lock held. Publish a token only after successful submission.
static bool signal_frame(UiGpu *g) {
    uint64_t token = g->fence_next + 1;
    if (g->fence) {
        if (FAILED(ID3D11DeviceContext4_Signal(g->shared->ctx4, g->fence, token))) return false;
    } else {
        ID3D11DeviceContext_End(g->shared->ctx, (ID3D11Asynchronous *)g->events[token % ARRAYSIZE(g->events)]);
    }
    g->fence_next = token;
    return true;
}

uint64_t ui_gpu_pending_fence(UiGpu *g, uint64_t token) {
    if (!g || !g->shared || g->device_lost) return 0;
    if (!token) token = g->fence_next;
    if (token <= g->completed) return 0;
    if (g->fence) {
        uint64_t done = ID3D11Fence_GetCompletedValue(g->fence);
        if (done == UINT64_MAX) { g->device_lost = true; return 0; }
        g->completed = done;
    } else if (token <= g->fence_next) {
        const unsigned n = ARRAYSIZE(g->events);
        uint64_t test = g->fence_next - ((g->fence_next - token) % n);
        HRESULT hr = ID3D11DeviceContext_GetData(g->shared->ctx, (ID3D11Asynchronous *)g->events[test % n],
                                                  NULL, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (FAILED(hr)) { g->device_lost = true; return 0; }
        if (hr == S_OK) g->completed = test;
    }
    return token > g->completed ? token : 0;
}

static bool wait_headless(UiGpu *g) {
    if (!ui_gpu_pending_fence(g, 0)) return !g->device_lost;
    if (g->fence && FAILED(ID3D11Fence_SetEventOnCompletion(g->fence, g->fence_next, g->fence_event)))
        return false;
    ID3D11DeviceContext_Flush(g->shared->ctx);
    // A timed-out submission can signal this auto-reset event during a
    // later frame. Only the fence value proves completion of our token.
    ULONGLONG deadline = GetTickCount64() + 5000;
    while (ui_gpu_pending_fence(g, 0)) {
        ULONGLONG now = GetTickCount64();
        if (now >= deadline) return false;
        if (g->fence) {
            DWORD timeout = (DWORD)(deadline - now);
            if (WaitForSingleObject(g->fence_event, timeout) != WAIT_OBJECT_0) return false;
        } else {
            Sleep(1);
        }
    }
    return !g->device_lost;
}
