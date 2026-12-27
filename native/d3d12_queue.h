// Queue work from several windows can interleave, but each UiGpu owns its
// allocators, descriptors, resources and fence. A completed signal on that
// fence already proves all earlier work touching this window is done.
static void pp_execute(UiGpu *g, ID3D12CommandList **lists) {
    g->pp_unfenced = true;
    ID3D12CommandQueue_ExecuteCommandLists(g->shared->queue, 1, lists);
}

static bool pp_signal(UiGpu *g) {
    uint64_t next = g->fence_next + 1;
    if (FAILED(ID3D12CommandQueue_Signal(g->shared->queue, g->fence, next))) {
        // Never publish a token which the driver has not accepted.
        g->device_lost = true;
        return false;
    }
    g->fence_next = next;
    g->pp_unfenced = false;
    return true;
}

static bool wait_gpu_idle(UiGpu *g) {
    if (!g || !g->fence || !g->shared || !g->shared->device || !g->shared->queue ||
        g->dev_gen != g->shared->generation) return false;
    if (ID3D12Device_GetDeviceRemovedReason(g->shared->device) != S_OK) {
        g->device_lost = true;
        return false;
    }
    if (g->pp_unfenced && !pp_signal(g)) return false;
    wait_fence_value(g, g->fence_next);
    // D3D12 also signals all waiting events when the device is removed.
    uint64_t done = ID3D12Fence_GetCompletedValue(g->fence);
    if (done == UINT64_MAX || done < g->fence_next) {
        g->device_lost = true;
        return false;
    }
    return true;
}
