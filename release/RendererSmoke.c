// Compile the private renderer into the test TU to inspect pending slots without
// adding a test API to the shipped host. No shell or HWND is linked.
#ifdef PP_SMOKE_D3D11
#include "d3d11_win.c"
#else
#ifdef __MINGW32__
// MinGW's aggregate-return macros omit the SDK's explicit result parameter.
#define COBJMACROS
#include <windows.h>
#include <d3d12.h>
#undef ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart
#undef ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart
#define ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(p,h) (p)->lpVtbl->GetCPUDescriptorHandleForHeapStart(p,h)
#define ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(p,h) (p)->lpVtbl->GetGPUDescriptorHandleForHeapStart(p,h)
#endif
#include "d3d12_win.c"
#endif
#define main blood_smoke_main
#ifdef PP_SMOKE_D3D11
#include "smoke_d3d11.c"
#else
#include "smoke_win.c"
#endif
#undef main

#ifdef PP_SMOKE_D3D11
static bool smoke_idle_fence(bool warp, bool debug) {
    UiWinSurface surf = {.kind = UI_WIN_SURFACE_DCOMP, .prefer_warp = warp};
    UiGpu *g = ui_gpu_create(&surf, 64, 48, 1.0f);
    if (!g) return false;
    bool layer = (ID3D11Device_GetCreationFlags(g->shared->device) & D3D11_CREATE_DEVICE_DEBUG) != 0;
    bool ok = ui_gpu_is_warp(g) == warp && (!debug || layer);
    QuadInst q = make_quad(0, 0, 64, 48, 255, 0, 0, 0);
    for (int off = 0; !g->device_lost && off < 2; ++off) {
        uint64_t before = g->fence_next;
        ui_gpu_render(g, &q,1,NULL,0,NULL,0,NULL,0,NULL,0,NULL,0,NULL,0,0,off ? UI_PRESENT_OFFSCREEN : 0);
        ULONGLONG deadline = GetTickCount64() + 3000;
        // No flush, readback, or next frame to accidentally submit the signal.
        while (ui_gpu_pending_fence(g, 0) && GetTickCount64() < deadline) Sleep(1);
        bool drained = !g->device_lost && g->fence_next > before && !ui_gpu_pending_fence(g, 0) &&
                       g->completed >= g->fence_next && !ui_gpu_debug_error_count(g);
        ok = ok && drained;
        printf("idle[%s,%s,debug=%d] %s\n", warp ? "WARP" : "HW", off ? "offscreen" : "present",
               layer, drained ? "ok" : "FAILED");
    }
    if (debug && !layer) fprintf(stderr, "D3D11 debug layer unavailable\n");
    ui_gpu_destroy(g);
    return ok;
}

typedef struct { UiGpu *gpu; HANDLE start; unsigned index; } SmokeJob;

static DWORD WINAPI smoke_draw_thread(void *arg) {
    SmokeJob *job = arg;
    UiGpu *g = job->gpu;
    unsigned id = job->index;
    uint32_t pixels[64 * 48];
    if (WaitForSingleObject(job->start, 5000) != WAIT_OBJECT_0) return 1;
    for (unsigned i = 0; i < 96; ++i) {
        unsigned w = 41 + (i + 7*id) % 23, h = 29 + (3*i + 5*id) % 19;
        unsigned left = 2 + (i % 7) + id*12, top = 2 + (i % 5);
        QuadInst q[] = {make_quad(-2,-2,w+4,h+4,0,255,0,0),
                        make_quad(-2,-2,w+4,h+4,id ? 0 : 255,0,id ? 255 : 0,0)};
        q[1].clip = (blood_f32x4){left, top, 17, 13};
        if (!ui_gpu_resize(g, w, h, 1.0f)) return 2;
        uint64_t before = g->fence_next;
        // Simulate a delayed notification from a prior timed-out frame.
        if (g->fence_event && !(i % 8) && !SetEvent(g->fence_event)) return 5;
        // Skip finish_paint occasionally. The next frame must remain synchronous.
        if (i % 8 == 3) { g->pp_blit_w = w; g->pp_blit_h = h; }
        if (!ui_gpu_render(g, q,2,NULL,0,NULL,0,NULL,0,NULL,0,NULL,0,NULL,0,0,UI_PRESENT_OFFSCREEN)) return 6;
        if (i % 8 == 3) {
            if (!g->pp_blit_fence || g->pp_blit_w || g->pp_blit_h) return 7;
            continue;
        }
        if (g->pp_blit_fence || ui_gpu_pending_fence(g, 0)) return 8;
        if (g->fence_next <= before || ui_gpu_read_pixels(g, (uint8_t *)pixels, sizeof(pixels)) != w*h*4)
            return 3;
        for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) {
            bool inside = x >= left && x < left+17 && y >= top && y < top+13;
            uint32_t expected = inside ? (id ? 0xff0000ffu : 0xffff0000u) : 0xff00ff00u;
            if (pixels[y*w+x] != expected) {
                fprintf(stderr, "window %u frame %u at %u,%u: %08x expected %08x\n",
                        id, i, x, y, pixels[y*w+x], expected);
                return 4;
            }
        }
    }
    return 0;
}

static bool smoke_parallel(bool warp) {
    // On timeout main returns immediately. Workers must never see expired stack storage.
    static SmokeJob jobs[2];
    UiWinSurface surf = {.kind = UI_WIN_SURFACE_HEADLESS, .prefer_warp = warp};
    HANDLE gate = CreateEventW(NULL, TRUE, FALSE, NULL), threads[2];
    if (!gate) return false;
    DWORD count = 0;
    for (unsigned i = 0; i < 2; ++i)
        jobs[i] = (SmokeJob){ui_gpu_create(&surf, 64, 48, 1.0f), gate, i};
    UiGpu *a = jobs[0].gpu, *b = jobs[1].gpu;
    if (a && b && a != b && a->shared == b->shared && ui_gpu_is_warp(a) == warp) {
        while (count < 2) {
            threads[count] = CreateThread(NULL, 0, smoke_draw_thread, &jobs[count], 0, NULL);
            if (!threads[count]) break;
            ++count;
        }
    }
    SetEvent(gate);
    if (count && WaitForMultipleObjects(count, threads, TRUE, 20000) != WAIT_OBJECT_0) {
        fprintf(stderr, "parallel draw did not finish, leaving live contexts intact\n");
        return false;
    }
    bool ok = count == 2;
    for (DWORD i = 0; i < count; ++i) {
        DWORD code;
        if (!GetExitCodeThread(threads[i], &code) || code || ui_gpu_debug_error_count(jobs[i].gpu)) ok = false;
        CloseHandle(threads[i]);
    }
    CloseHandle(gate);
    if (b != a) ui_gpu_destroy(b);
    ui_gpu_destroy(a);
    printf("parallel[%s] %s\n", warp ? "WARP" : "HW", ok ? "ok" : "FAILED");
    return ok;
}
#endif

#ifdef PP_SMOKE_D3D11
// Compare an optimized large outline with the same SDF on the full quad.
// The shadow's unused third lane disables the optimization without casting a shadow.
static bool smoke_outlines(bool warp) {
    UiWinSurface surf = {.kind = UI_WIN_SURFACE_HEADLESS, .prefer_warp = warp};
    UiGpu *g = ui_gpu_create(&surf, 511, 377, 1.0f);
    if (!g) return false;
    bool ok = true;
    unsigned max_diff = 0;
    for (int t = 0; t < 8 && ok; ++t) {
        if (!ui_gpu_resize(g, 511, 377, 1.0f + .25f * (t % 4))) { ok = false; break; }
        size_t bytes = (size_t)g->px_w * g->px_h * 4;
        uint8_t *a = malloc(bytes), *b = malloc(bytes);
        QuadInst q = { .rect = {t & 1 ? -26.25f : 6.25f, 8.5f, 493.75f, 323.3f},
            .radii = ui_f16x4(0, 16, t * 10, 8), .border = ui_f16x4(1 + t*.25f, 0, 0, 0),
            .second_ink = ui_f16x4(.85f, .57f, .77f, .9f), .flags = t & 1 };
        if (t >= 4) q.clip = (blood_f32x4){17.5f, 3, 491, 355};
        ok = a && b;
        for (int i = 0; i < 2 && ok; ++i) {
            q.shadow = ui_f16x4(0, 0, (float)i, 0);
            ok = ui_gpu_render(g, &q,1,NULL,0,NULL,0,NULL,0,NULL,0,NULL,0,NULL,0,0,UI_PRESENT_OFFSCREEN) &&
                 ui_gpu_read_pixels(g, i ? b : a, bytes) == bytes;
        }
        if (ok) for (size_t k = 0; k < bytes; ++k) {
            unsigned delta = abs(a[k] - b[k]);
            if (delta > max_diff) max_diff = delta;
            if (delta > 1 || ((k & 3) == 3 && delta)) ok = false;
        }
        free(a);
        free(b);
    }
    ok = ok && !ui_gpu_debug_error_count(g);
    ui_gpu_destroy(g);
    printf("outlines[%s, max_delta=%u] %s\n", warp ? "WARP" : "HW", max_diff, ok ? "ok" : "FAILED");
    return ok;
}
#endif

static bool smoke_wave(bool warp) {
    enum { W = 257, H = 193, N = W * H * 4 };
    UiWinSurface surf = {.kind = UI_WIN_SURFACE_HEADLESS, .prefer_warp = warp};
    UiGpu *g = ui_gpu_create(&surf, W, H, 1.0f);
    if (!g) return false;
    uint8_t *rgba = malloc(N), *bgra = malloc(N);
    bool ok = false;
    PpWave wave = {1.0f, 64, 8, 1000, 0.f};
    ImageInst img = {.rect = {0,0,W,H}, .uv = {0,0,1,1}, .tint = ui_f16x4(1,1,1,1)};
    bool compute = !warp;
#if !defined(PP_SMOKE_D3D11) && !__has_include("pp_wave_dxil.h")
    compute = false;
#endif
#define REQUIRE(expr) do { if (!(expr)) { fprintf(stderr, "wave[%s] failed: %s\n", warp ? "WARP" : "HW", #expr); goto done; } } while (0)
    REQUIRE(rgba && bgra && ui_gpu_is_warp(g) == warp);
    for (int pass = 0; pass < 2; ++pass) {
        uint32_t slot = pp_gpu_image(g, 0, NULL, 0, W, H, &wave);
        REQUIRE(slot && g->images[slot-1].pp_computed == compute);
        REQUIRE(g->pp_pending_wave == (compute ? slot : 0));
        ui_gpu_release_image(g, slot);
        REQUIRE(!g->pp_pending_wave);
        REQUIRE(pp_draw_wave(rgba, W*4, W, H, &wave));
        REQUIRE(ui_gpu_upload_image(g, slot, rgba, N, W, H) == slot);
        REQUIRE(!g->images[slot-1].pp_computed);
        img.image = slot;
        // Reuse the texture across layout changes, including a return to a
        // previous ring slot. The newly covered region must be cleared.
        for (int frame = 0; frame < 8; ++frame) {
            wave.scale = frame == 4 ? 1.25f : 1.0f;
            wave.sidebar = frame == 6 ? 48.f : 64.f;
            wave.nav_y = frame % 2 ? 87.f : 42.f;
            wave.phase += 3701;
            REQUIRE(pp_gpu_image(g, slot, NULL, 0, W, H, &wave) == slot);
            REQUIRE(g->images[slot-1].pp_computed == compute);
            REQUIRE(ui_gpu_render(g, NULL,0,NULL,0,NULL,0,NULL,0,NULL,0,&img,1,NULL,0,0,UI_PRESENT_OFFSCREEN));
            REQUIRE(!g->pp_pending_wave && ui_gpu_read_pixels(g,bgra,N) == N);
            REQUIRE(pp_draw_wave(rgba, W*4, W, H, &wave));
            unsigned bad = 0;
            for (int i = 0; i < N; i += 4)
                if (abs(bgra[i]-rgba[i+2]) > 1 || abs(bgra[i+1]-rgba[i+1]) > 1 ||
                    abs(bgra[i+2]-rgba[i]) > 1 || bgra[i+3] != rgba[i+3]) ++bad;
            if (bad) fprintf(stderr, "wave: %u divergent pixels\n", bad);
            REQUIRE(bad == 0);
        }
        if (!pass) {
            REQUIRE(pp_gpu_image(g,slot,NULL,0,W,H,&wave) == slot);
            REQUIRE(ui_gpu_recover_device_removed(g) && !g->pp_pending_wave);
        }
    }
    REQUIRE(!ui_gpu_debug_error_count(g));
    ok = true;
done:
    printf("wave[%s,%s] %s\n", warp ? "WARP" : "HW", compute ? "compute" : "CPU", ok ? "ok" : "FAILED");
    free(rgba);
    free(bgra);
    ui_gpu_destroy(g);
    return ok;
#undef REQUIRE
}

int main(int argc, char **argv) {
    SetEnvironmentVariableW(L"TMP", L".");
    SetEnvironmentVariableW(L"TEMP", L".");
    int status = blood_smoke_main(argc, argv);
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool warp = smoke_wave(true);
    bool hw = smoke_wave(false);
#ifdef PP_SMOKE_D3D11
    status |= !smoke_outlines(true);
    status |= !smoke_outlines(false);
    bool debug = false;
    for (int i = 1; i < argc; ++i) if (!strcmp(argv[i], "--debug")) debug = true;
    status |= !smoke_idle_fence(true, debug);
    status |= !smoke_idle_fence(false, debug);
    if (!smoke_parallel(true) || !smoke_parallel(false)) return 1;
#endif
    CoUninitialize();
    return status || !warp || !hw;
}
