// Adapted from Blood pkg/ui/win/d3d12_win.c, Copyright (c) 2026 Anomaly
// SPDX-License-Identifier: MIT
static UiWinShared *shared_acquire(bool prefer_warp) {
    uint32_t idx = prefer_warp ? 1u : 0u;
    AcquireSRWLockExclusive(&g_dev_lock);
    UiWinShared *s = g_current[idx];
    if (!s) {
        uint64_t gen = g_next_gen[idx]++;
        s = shared_create_new(prefer_warp, gen);
        if (!s) {
            ReleaseSRWLockExclusive(&g_dev_lock);
            return NULL;
        }
        g_current[idx] = s;
    } else {
        s->ref_count++;
    }
    ReleaseSRWLockExclusive(&g_dev_lock);
    return s;
}

// Atomically acquires a shared generation strictly newer than 'stale_gen' (reusing one another
// window already created, or allocating a brand-new UiWinShared without mutating the old one).
static UiWinShared *shared_acquire_next(uint64_t stale_gen, bool prefer_warp) {
    uint32_t idx = prefer_warp ? 1u : 0u;
    AcquireSRWLockExclusive(&g_dev_lock);
    UiWinShared *cur = g_current[idx];
    if (cur && cur->generation > stale_gen) {
        cur->ref_count++;
        ReleaseSRWLockExclusive(&g_dev_lock);
        return cur;
    }
    uint64_t gen = g_next_gen[idx]++;
    UiWinShared *fresh = shared_create_new(prefer_warp, gen);
    if (fresh) {
        g_current[idx] = fresh;
    } else if (cur && cur->generation == stale_gen) {
        // Clear dead current slot so subsequent retry attempts allocate cleanly.
        g_current[idx] = NULL;
    }
    ReleaseSRWLockExclusive(&g_dev_lock);
    return fresh;
}

static bool shared_has_newer_gen(uint64_t dev_gen, bool prefer_warp) {
    uint32_t idx = prefer_warp ? 1u : 0u;
    AcquireSRWLockShared(&g_dev_lock);
    bool newer = g_current[idx] && g_current[idx]->generation > dev_gen;
    ReleaseSRWLockShared(&g_dev_lock);
    return newer;
}

static void shared_release(UiWinShared *s, bool prefer_warp) {
    if (!s) return;
    uint32_t idx = prefer_warp ? 1u : 0u;
    bool destroy_now = false;
    AcquireSRWLockExclusive(&g_dev_lock);
    if (s->ref_count > 0u) s->ref_count--;
    if (s->ref_count == 0u) {
        if (g_current[idx] == s) g_current[idx] = NULL;
        destroy_now = true;
    }
    ReleaseSRWLockExclusive(&g_dev_lock);
    if (destroy_now) {
        shared_destroy(s);
    }
}

// -----------------------------------------------------------------------------
