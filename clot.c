#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include "movie.h"
#include "demo.h"
#include "window.h"
#include "gpu.h"
#include "audio.h"
#include "clot.h"
#include "mix.h"

typedef struct {
    HDC dc;
    HBITMAP bitmap;
    HGDIOBJ previous;
    void *pixels;
} Surface;

static BOOL create_surface(Surface *s, int w, int h) {
    BITMAPINFO info = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER),
                                     .biWidth = w,
                                     .biHeight = -h,
                                     .biPlanes = 1,
                                     .biBitCount = 32,
                                     .biCompression = BI_RGB}};
    s->dc = CreateCompatibleDC(NULL);
    if (!s->dc) return FALSE;
    s->bitmap = CreateDIBSection(s->dc, &info, DIB_RGB_COLORS, &s->pixels, NULL, 0);
    if (!s->bitmap) return FALSE;
    s->previous = SelectObject(s->dc, s->bitmap);
    return s->previous != NULL;
}

static void free_surface(Surface *s) {
    if (s->previous) SelectObject(s->dc, s->previous);
    if (s->bitmap) DeleteObject(s->bitmap);
    if (s->dc) DeleteDC(s->dc);
}

#include "camera.h"

static BOOL render(Surface *dest, Surface *art, HDC desktop, int sw, int sh, int w, int h, Camera *cam,
                   double t, BOOL demo, POINT origin, HWND hwnd, UINT flags, Tap *columns) {
    HDC dst = dest->dc;
    POINT pt;
    BOOL down;
    HCURSOR cursor = NULL;
    if (demo) {
        double move = ease((t - 0.15) / 0.85) - ease((t - 3.3) / 1.25);
        pt = (POINT){(LONG)(660 + 690 * move), (LONG)(720 - 270 * move)};
        down = t >= 1 && t < 1.25;
        cursor = LoadCursorW(NULL, IDC_ARROW);
    } else if ((flags & CLOT_NO_POINTER) && !(flags & (CLOT_ZOOM | CLOT_HIGHLIGHT))) {
        pt = (POINT){0, 0};
        down = FALSE;
    } else {
        CURSORINFO ci = {.cbSize = sizeof(ci)};
        if (!GetCursorInfo(&ci)) return FALSE;
        pt = ci.ptScreenPos;
        BOOL visible = !hwnd || GetAncestor(WindowFromPoint(pt), GA_ROOT) == hwnd;
        pt.x -= origin.x;
        pt.y -= origin.y;
        if (visible && (ci.flags & CURSOR_SHOWING)) cursor = ci.hCursor;
        down = (flags & (CLOT_ZOOM | CLOT_HIGHLIGHT)) && visible && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    }
    if (flags & CLOT_NO_POINTER) cursor = NULL;
    View view = camera_view(cam, t, pt, down, sw, sh, flags & CLOT_ZOOM);
    if (view.scale > 1) {
        if (desktop && !BitBlt(art->dc, 0, 0, sw, sh, desktop, origin.x, origin.y, SRCCOPY | CAPTUREBLT))
            return FALSE;
        if (!GdiFlush()) return FALSE;
        zoom_pixels(dest->pixels, art->pixels, w, h, sw, sh, view, columns);
    } else if (!StretchBlt(dst, 0, 0, w, h, desktop ? desktop : art->dc, desktop ? origin.x : 0,
                           desktop ? origin.y : 0, sw, sh, desktop ? SRCCOPY | CAPTUREBLT : SRCCOPY))
        return FALSE;
    if ((flags & CLOT_HIGHLIGHT) && t - cam->clicked < 0.52) {
        if (!GdiFlush()) return FALSE;
        click_ring(dest->pixels, w, h, project(view, cam->focus, w, h, sw, sh), t - cam->clicked);
    }
    POINT position = project(view, pt, w, h, sw, sh);
    if (cursor && position.x >= 0 && position.x < w && position.y >= 0 && position.y < h) {
        ICONINFO icon;
        if (GetIconInfo(cursor, &icon)) {
            DrawIconEx(dst, position.x - (int)icon.xHotspot, position.y - (int)icon.yHotspot, cursor, 0, 0, 0,
                       NULL, DI_NORMAL);
            if (icon.hbmColor) DeleteObject(icon.hbmColor);
            DeleteObject(icon.hbmMask);
        }
    }
    return GdiFlush();
}

static LONGLONG counter(void) {
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

static LONGLONG clock100(LONGLONG value, LONGLONG frequency) {
    return value / frequency * 10000000 + (value % frequency) * 10000000 / frequency;
}

static void poll_control(const ClotOptions *o, ClotProgress *progress, UINT event, BOOL *paused, BOOL *stopped, Mixer *m) {
    if (!o->control) return;
    if (m && m->failed) {
        event |= m->failed << CLOT_FAILED_SHIFT;
        m->failed = 0;
    }
    int command = o->control(o->context, event, progress);
    *paused = (command & 3) == CLOT_PAUSE;
    *stopped = (command & 3) == CLOT_STOP;
    if (m && m->live && !*paused && !*stopped)
        set_sources(m, ((UINT)command >> CLOT_AUDIO_SHIFT) & 3, o->microphone);
}

typedef struct {
    BOOL gpu;
    UINT idle;
} CaptureStats;

// Only an exact monitor match may use WGC instead of a desktop rectangle.
// Partial or spanning regions must never expand to the entire monitor.
static HMONITOR full_monitor(const ClotOptions *o) {
    POINT pt = {o->x, o->y};
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONULL);
    MONITORINFO info = {.cbSize = sizeof(info)};
    if (!mon || !GetMonitorInfoW(mon, &info)) return NULL;
    RECT r = info.rcMonitor;
    return r.left == pt.x && r.top == pt.y && r.right - r.left == o->width &&
           r.bottom - r.top == o->height ? mon : NULL;
}

static HRESULT record_once(const ClotOptions *o, ClotProgress *progress, CaptureStats *stats,
                           BOOL accelerate, BOOL *retry) {
    if (!o || !progress || !o->path || !*o->path || !o->fps || o->fps > 60 ||
        ((o->flags & CLOT_LIVE_AUDIO) && !o->control) || o->audio > 3 || o->source > CLOT_DEMO || (o->source == CLOT_WINDOW && !IsWindow(o->window)))
        return E_INVALIDARG;
    *progress = (ClotProgress){0};
    const WCHAR *path = o->path;
    UINT fps = o->fps, flags = o->flags, audio = o->audio, duration_ms = o->duration_ms;
    BOOL demo = o->source == CLOT_DEMO, stopped = FALSE;
    HWND hwnd = o->source == CLOT_WINDOW ? o->window : NULL;
    POINT origin = {o->x, o->y};
    int sw = demo ? 1920 : o->width, sh = demo ? 1080 : o->height;
    HMONITOR monitor = accelerate && o->source == CLOT_REGION ? full_monitor(o) : NULL;
    BOOL gpu = accelerate && (hwnd || monitor) && !(flags & (CLOT_ZOOM | CLOT_HIGHLIGHT));
    *stats = (CaptureStats){.gpu = gpu};
    WindowSource window = {.fps = fps};
    GpuPipe pipe = {0};
    BOOL live = (flags & CLOT_LIVE_AUDIO) && o->control;
    Movie movie = {.fps = fps, .sound = live ? !o->tracks : audio != 0, .hevc = (flags & CLOT_HEVC) != 0};
    Surface art = {0}, frame = {0};
    HDC desktop = NULL;
    Mixer *m = NULL;
    Tap *columns = NULL;
    BOOL com = FALSE, mf = FALSE, started = FALSE, paused = FALSE;
    UINT32 frames = 0, tick = 0,
           limit = duration_ms ? (UINT32)(((UINT64)duration_ms * fps + 500) / 1000) : UINT32_MAX;
    if (!limit) limit = 1;
    HRESULT hr;
    CHECK(RoInitialize(RO_INIT_MULTITHREADED));
    com = TRUE;
    CHECK(MFStartup(MF_VERSION, MFSTARTUP_FULL));
    mf = TRUE;
    if (gpu) {
        *retry = TRUE;
        CHECK(gpu_device(&pipe, NULL));
        CHECK(start_target(&window, hwnd, monitor, pipe.device, !(flags & CLOT_NO_POINTER)));
        if (monitor) CHECK(window.size.Width == sw && window.size.Height == sh ? S_OK : E_FAIL);
    } else if (hwnd) {
        CHECK(start_window(&window, hwnd));
    }
    if (hwnd) {
        sw = window.size.Width;
        sh = window.size.Height;
    }
    CHECK(sw >= 2 && sh >= 2 && sw <= 32768 && sh <= 32768 ? S_OK : E_INVALIDARG);
    int max_h = flags & CLOT_UHD ? 2160 : 1080, max_w = flags & CLOT_UHD ? 3840 : 1920;
    double ratio = sw > max_w ? (double)max_w / sw : 1.0;
    if (sh * ratio > max_h) ratio = (double)max_h / sh;
    if (flags & CLOT_NATIVE) ratio = 1.0;
    int w = (int)(sw * ratio + 0.5) & ~1, h = (int)(sh * ratio + 0.5) & ~1;
    CHECK(w && h && (UINT64)w * h <= UINT32_MAX / 4 ? S_OK : E_INVALIDARG);
    if (flags & CLOT_ZOOM) {
        columns = calloc((size_t)w, sizeof(*columns));
        CHECK(columns ? S_OK : E_OUTOFMEMORY);
    }
    progress->width = w;
    progress->height = h;
    movie.width = w;
    movie.height = h;
    if (gpu) {
        CHECK(gpu_pool(&pipe, &movie));
        CHECK(gpu_scale(&pipe, &window, fps));
        ULONGLONG until = GetTickCount64() + 4000;
        do {
            hr = gpu_picture(&pipe, &window, 0, &pipe.last);
            if (hr != S_FALSE) break;
            Sleep(8);
        } while (GetTickCount64() < until);
        CHECK(hr == S_FALSE ? HRESULT_FROM_WIN32(ERROR_TIMEOUT) : hr);
    } else {
        CHECK(create_surface(&frame, w, h) ? S_OK : E_FAIL);
        SetStretchBltMode(frame.dc, COLORONCOLOR);
        if (demo || hwnd) {
            CHECK(create_surface(&art, sw, sh) ? S_OK : E_FAIL);
            if (demo)
                draw_landscape(art.dc);
            else
                CHECK(first_window_frame(&window, art.pixels));
        } else {
            if (flags & CLOT_ZOOM) CHECK(create_surface(&art, sw, sh) ? S_OK : E_FAIL);
            desktop = GetDC(NULL);
            CHECK(desktop ? S_OK : E_FAIL);
        }
    }
    *retry = FALSE;
    if (audio || live) {
        m = calloc(1, sizeof(*m));
        CHECK(m ? S_OK : E_OUTOFMEMORY);
        m->live = live;
        if (live && o->tracks) {
            m->tracks = o->tracks;
            m->system = calloc(RATE * 2, sizeof(float));
            CHECK(m->system ? S_OK : E_OUTOFMEMORY);
        }
        if (!live) {
            m->both = audio == 3;
            for (int i = 0; i < 2; i++)
                if (audio & (1u << i)) CHECK(open_endpoint(&m->source[i], i, o->microphone));
        }
    }
    hr = begin_movie(&movie, path);
    if (FAILED(hr)) {
        *retry = gpu && movie.file != NULL;
        goto done;
    }
    started = TRUE;
    Camera camera = {.view = {1, 0, 0}, .clicked = -10};
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    LONGLONG start = counter();
    CHECK(switch_audio(m, TRUE, clock100(start, freq.QuadPart)));
    poll_control(o, progress, CLOT_READY, &paused, &stopped, m);
    while (tick < limit && !stopped) {
        poll_control(o, progress, CLOT_POLL, &paused, &stopped, m);
        if (stopped) break;
        if (paused) {
            CHECK(drain_audio(m));
            CHECK(write_audio(m, &movie, (LONGLONG)tick * RATE / fps));
            CHECK(switch_audio(m, FALSE, 0));
            if (m) memset(m->samples, 0, sizeof(m->samples));
            if (m && m->system) memset(m->system, 0, RATE * 2 * sizeof(float));
            if (hwnd || gpu) suspend_window(&window);
            poll_control(o, progress, CLOT_PAUSED, &paused, &stopped, NULL);
            while (paused && !stopped) {
                Sleep(15);
                poll_control(o, progress, CLOT_POLL, &paused, &stopped, NULL);
            }
            if (stopped) break;
            if (hwnd || gpu) {
                if (hwnd && (!IsWindow(hwnd) || IsIconic(hwnd))) break;
                CHECK(resume_window(&window));
                if (!gpu) CHECK(first_window_frame(&window, art.pixels));
            }
            start = counter() - (LONGLONG)tick * freq.QuadPart / fps;
            CHECK(switch_audio(m, TRUE, clock100(start, freq.QuadPart)));
            poll_control(o, progress, CLOT_RESUMED, &paused, &stopped, m);
        }
        LONGLONG due = start + (LONGLONG)tick * freq.QuadPart / fps;
        while (!stopped && !paused && counter() < due) {
            Sleep(1);
            poll_control(o, progress, CLOT_POLL, &paused, &stopped, m);
            if (m && counter() + freq.QuadPart / 25 < due) CHECK(drain_audio(m));
        }
        if (stopped || paused) continue;
        BOOL produced = TRUE;
        if (gpu) {
            if (hwnd && (!IsWindow(hwnd) || IsIconic(hwnd))) break;
            // Delay each sample until the next update gives its exact duration.
            // The first surface was prepared before the READY callback.
            if (tick) {
                LONGLONG at = (LONGLONG)tick * 10000000 / fps;
                IMFSample *sample = NULL;
                hr = gpu_picture(&pipe, &window, at, &sample);
                if (hr == HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE)) {
                    hr = S_OK;
                    break;
                }
                if (FAILED(hr)) goto done;
                if (sample) {
                    hr = gpu_submit(&movie, pipe.last, at - pipe.sent);
                    if (FAILED(hr)) {
                        RELEASE(sample);
                        goto done;
                    }
                    gpu_remember(&pipe, sample, at);
                } else {
                    produced = FALSE;
                    stats->idle++;
                }
            }
        } else {
            if (hwnd) {
                RECT bounds;
                if (!IsWindow(hwnd) || IsIconic(hwnd) ||
                    FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))))
                    break;
                origin = (POINT){bounds.left, bounds.top};
                hr = window_pixels(&window, art.pixels);
                if (hr == HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE)) {
                    hr = S_OK;
                    break;
                }
                if (FAILED(hr)) goto done;
            }
            CHECK(render(&frame, &art, desktop, sw, sh, w, h, &camera, (double)tick / fps, demo, origin, hwnd,
                         flags, columns)
                      ? S_OK
                      : E_FAIL);
        }
        UINT32 next = (UINT32)((counter() - start) * fps / freq.QuadPart);
        if (next <= tick) next = tick + 1;
        if (next > limit) next = limit;
        CHECK(drain_audio(m));
        if (!gpu) CHECK(append_sample(&movie, movie.stream, frame.pixels, (DWORD)w * h * 4, tick, next, fps));
        tick = next;
        if (produced) progress->frames = ++frames;
        progress->ticks = tick;
        // Allow 80 ms for WASAPI buffers before filling missing samples with silence.
        CHECK(write_audio(m, &movie, (LONGLONG)tick * RATE / fps - RATE * 80 / 1000));
    }
    if (gpu && frames) CHECK(gpu_submit(&movie, pipe.last, (LONGLONG)tick * 10000000 / fps - pipe.sent));
    if (!paused) {
        CHECK(drain_audio(m));
        CHECK(write_audio(m, &movie, (LONGLONG)tick * RATE / fps));
    }
done:
    free(columns);
    close_audio(m);
    end_window(&window);
    if (started) {
        HRESULT final = IMFSinkWriter_Finalize(movie.writer);
        if (SUCCEEDED(hr)) hr = final;
    }
    RELEASE(movie.writer);
    if (movie.file) {
        IMFByteStream_Close(movie.file);
        RELEASE(movie.file);
        if (!frames) DeleteFileW(path);
    }
    if (desktop) ReleaseDC(NULL, desktop);
    free_surface(&art);
    free_surface(&frame);
    gpu_close(&pipe);
    if (mf) MFShutdown();
    if (com) RoUninitialize();
    return started && !frames && stopped ? S_FALSE : FAILED(hr) ? hr : frames ? S_OK : S_FALSE;
}

static int32_t record_stats(const ClotOptions *o, ClotProgress *progress, CaptureStats *stats) {
    BOOL retry = FALSE;
    HRESULT hr = record_once(o, progress, stats, TRUE, &retry);
    // Only retry during setup. After READY a second session could lose frames or replay commands.
    if (FAILED(hr) && retry) hr = record_once(o, progress, stats, FALSE, &retry);
    return hr;
}

int32_t clot_record(const ClotOptions *o, ClotProgress *progress) {
    CaptureStats stats;
    return record_stats(o, progress, &stats);
}
