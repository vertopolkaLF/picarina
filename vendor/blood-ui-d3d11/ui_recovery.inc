// Adapted from Blood pkg/ui/win/d3d12_win.c, Copyright (c) 2026 Anomaly
// SPDX-License-Identifier: MIT
#define RECOVER_BACKOFF_MIN_US   50000uLL   // 50 ms
#define RECOVER_BACKOFF_MAX_US   2000000uLL // 2000 ms
#define RECOVER_HEALTHY_PRESENTS 4u

#ifdef UI_WIN_TEST
static bool g_test_force_recover_fail = false;
void ui_gpu_test_force_recover_fail(bool enable) { g_test_force_recover_fail = enable; }
#endif

static void note_recover_failed(UiGpu *g) {
    uint64_t next_bo = (g->recover_backoff_us == 0uLL)
        ? RECOVER_BACKOFF_MIN_US
        : g->recover_backoff_us * 2uLL;
    if (next_bo > RECOVER_BACKOFF_MAX_US) next_bo = RECOVER_BACKOFF_MAX_US;
    g->recover_backoff_us = next_bo;
    g->next_recover_us = now_us() + next_bo;
    g->healthy_presents = 0u;
}

bool ui_gpu_recover_device_removed(UiGpu *g) {
    if (!g) return false;
    g->device_removed_count++;
    g->healthy_presents = 0u;
    UiWinShared *old_shared = g->shared;
    uint64_t stale_gen = g->dev_gen;
    bool old_removed = !old_shared || !old_shared->device ||
                       ID3D11Device_GetDeviceRemovedReason(old_shared->device) != S_OK;

    // Release per-window objects while old_shared is still ref-held (skips fence wait if device is removed).
    release_gpu_objects(g, old_removed);

    // Acquire or create a brand-new refcounted generation without mutating old_shared for other windows.
    UiWinShared *fresh = NULL;
#ifdef UI_WIN_TEST
    if (!g_test_force_recover_fail) {
        fresh = shared_acquire_next(stale_gen, g->surf.prefer_warp);
    }
#else
    fresh = shared_acquire_next(stale_gen, g->surf.prefer_warp);
#endif
    g->shared = fresh;
    g->dev_gen = fresh ? fresh->generation : stale_gen;

    // Drop this window's ref on old_shared AFTER releasing its per-window resources.
    if (old_shared) {
        shared_release(old_shared, g->surf.prefer_warp);
    }
    if (!g->shared) {
        g->device_lost = true;
        note_recover_failed(g);
        return false;
    }

    if (!create_gpu_objects(g)) {
        release_gpu_objects(g, true);
        shared_release(g->shared, g->surf.prefer_warp);
        g->shared = NULL;
        // Target allocation can fail locally on a healthy new device.
        // Retry against that generation without evicting the other windows.
        g->dev_gen = stale_gen;
        g->device_lost = true;
        note_recover_failed(g);
        return false;
    }
    // Keep recover_backoff_us armed until RECOVER_HEALTHY_PRESENTS consecutive frames present
    // and signal cleanly so persistent immediate device removal backs off instead of spinning.
    g->device_lost = false;
    g->next_recover_us = 0uLL;
    g->healthy_presents = 0u;
    ui_text_mark_all_dirty(g->text);
    return true;
}

static bool check_device_ok(UiGpu *g) {
    if (!g) return false;
    bool need_recover = g->device_lost;
    if (!g->shared || !g->shared->device) {
        need_recover = true;
    } else {
        HRESULT reason = ID3D11Device_GetDeviceRemovedReason(g->shared->device);
        if (reason != S_OK || shared_has_newer_gen(g->dev_gen, g->surf.prefer_warp)) {
            need_recover = true;
        }
    }
    if (!need_recover) {
        return true;
    }
    uint64_t now = now_us();
    if (g->next_recover_us != 0uLL && now < g->next_recover_us) {
        return false;
    }
    return ui_gpu_recover_device_removed(g);
}

// -----------------------------------------------------------------------------
