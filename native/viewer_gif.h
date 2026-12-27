// Keep compressed data, the displayed canvas and (only for restore-previous)
// one saved rectangle. Never retain a file handle or pass COM objects from
// the gallery worker to the viewer thread.
#include <stddef.h>

static const UINT_PTR gif_timer = 4;

typedef struct {
    UINT left, top, w, h, disposal;
} GifPatch;

typedef struct Gif {
    BYTE *bytes;
    DWORD size;
    IWICBitmapDecoder *decoder;
    IWICPalette *palette;
    BYTE *scratch;
    size_t scratch_cap;
    DWORD *saved;
    size_t saved_cap;
    UINT w, h, turns, count, index, repeats, completed, delay;
    ULONGLONG due;
    bool paused, ended, has_saved;
    GifPatch last;
    RECT dirty;
} Gif;

static bool gif_playing(const Picture *pic) {
    return pic->gif && !pic->gif->paused && !pic->gif->ended;
}

static void rotate_gif(Picture *pic) {
    if (pic->gif) pic->gif->turns = (pic->gif->turns + 1) % 4;
}

static void gif_trim_idle(Gif *gif, bool drop_saved) {
    free(gif->scratch);
    gif->scratch = NULL;
    gif->scratch_cap = 0;
    if (drop_saved || !gif->has_saved) {
        free(gif->saved);
        gif->saved = NULL;
        gif->saved_cap = 0;
        gif->has_saved = false;
    } else {
        size_t live = (size_t)gif->last.w * gif->last.h;
        if (live && gif->saved_cap > live) {
            DWORD *shrunk = realloc(gif->saved, live * sizeof(DWORD));
            if (shrunk) {
                gif->saved = shrunk;
                gif->saved_cap = live;
            }
        }
    }
}

static void free_gif(Gif *gif) {
    if (!gif) return;
    if (gif->palette) IWICPalette_Release(gif->palette);
    if (gif->decoder) IWICBitmapDecoder_Release(gif->decoder);
    free(gif->scratch);
    free(gif->saved);
    free(gif->bytes);
    free(gif);
}

static UINT gif_number(IWICMetadataQueryReader *reader, const wchar_t *key) {
    PROPVARIANT v = {0};
    UINT n = 0;
    if (SUCCEEDED(IWICMetadataQueryReader_GetMetadataByName(reader, key, &v)))
        n = v.vt == VT_UI2 ? v.uiVal : v.vt == VT_UI1 ? v.bVal : 0;
    PropVariantClear(&v);
    return n;
}

static UINT gif_repeats(IWICMetadataQueryReader *reader) {
    PROPVARIANT app = {0}, data = {0};
    UINT repeats = 0; // No loop extension means play once.
    if (SUCCEEDED(IWICMetadataQueryReader_GetMetadataByName(reader, L"/appext/application", &app)) &&
        app.vt == (VT_VECTOR | VT_UI1) && app.caub.cElems == 11 &&
        (!memcmp(app.caub.pElems, "NETSCAPE2.0", 11) || !memcmp(app.caub.pElems, "ANIMEXTS1.0", 11)) &&
        SUCCEEDED(IWICMetadataQueryReader_GetMetadataByName(reader, L"/appext/data", &data)) &&
        data.vt == (VT_VECTOR | VT_UI1) && data.caub.cElems >= 4) {
        const BYTE *p = data.caub.pElems;
        if (p[0] == 3 && p[1] == 1) {
            repeats = p[2] | (p[3] << 8);
            if (!repeats) repeats = UINT_MAX;
        }
    }
    PropVariantClear(&data);
    PropVariantClear(&app);
    return repeats;
}

// Patch coordinates stay in file order, including when the user rotates
// between saving a rectangle and restoring it on the next frame.
static size_t gif_offset(const Gif *gif, UINT x, UINT y) {
    switch (gif->turns) {
    case 1: return (size_t)x * gif->h + (gif->h - 1 - y);
    case 2: return (size_t)gif->w * gif->h - 1 - ((size_t)y * gif->w + x);
    case 3: return (size_t)(gif->w - 1 - x) * gif->h + y;
    default: return (size_t)y * gif->w + x;
    }
}

static void gif_strides(const Gif *gif, UINT left, UINT top, DWORD *canvas,
                        DWORD **origin, ptrdiff_t *dx, ptrdiff_t *dy) {
    *origin = canvas + gif_offset(gif, left, top);
    switch (gif->turns) {
    case 1: *dx = (ptrdiff_t)gif->h; *dy = -1; break;
    case 2: *dx = -1; *dy = -(ptrdiff_t)gif->w; break;
    case 3: *dx = -(ptrdiff_t)gif->h; *dy = 1; break;
    default: *dx = 1; *dy = (ptrdiff_t)gif->w; break;
    }
}

static RECT gif_display_rect(const Gif *gif, GifPatch p) {
    switch (gif->turns) {
    case 1: return (RECT){(LONG)(gif->h - p.top - p.h), (LONG)p.left,
                          (LONG)(gif->h - p.top), (LONG)(p.left + p.w)};
    case 2: return (RECT){(LONG)(gif->w - p.left - p.w), (LONG)(gif->h - p.top - p.h),
                          (LONG)(gif->w - p.left), (LONG)(gif->h - p.top)};
    case 3: return (RECT){(LONG)p.top, (LONG)(gif->w - p.left - p.w),
                          (LONG)(p.top + p.h), (LONG)(gif->w - p.left)};
    default: return (RECT){(LONG)p.left, (LONG)p.top,
                           (LONG)(p.left + p.w), (LONG)(p.top + p.h)};
    }
}

// Keep saved pixels in file order even if playback is rotated while paused.
static void gif_copy_saved(Gif *gif, DWORD *canvas, GifPatch p, bool restore) {
    DWORD *origin;
    ptrdiff_t dx, dy;
    gif_strides(gif, p.left, p.top, canvas, &origin, &dx, &dy);
    for (UINT y = 0; y < p.h; ++y) {
        DWORD *row = origin + (ptrdiff_t)y * dy;
        DWORD *saved = gif->saved + (size_t)y * p.w;
        if (dx == 1) {
            if (restore) memcpy(row, saved, p.w * sizeof(DWORD));
            else memcpy(saved, row, p.w * sizeof(DWORD));
        } else {
            for (UINT x = 0; x < p.w; ++x) {
                DWORD *pixel = row + (ptrdiff_t)x * dx;
                if (restore) *pixel = saved[x];
                else saved[x] = *pixel;
            }
        }
    }
}

static bool gif_ensure_scratch(Gif *gif, size_t need) {
    if (need <= gif->scratch_cap) return true;
    free(gif->scratch);
    gif->scratch = malloc(need);
    gif->scratch_cap = gif->scratch ? need : 0;
    return gif->scratch != NULL;
}

static bool gif_ensure_saved(Gif *gif, size_t pixels) {
    if (pixels <= gif->saved_cap) return true;
    DWORD *next = realloc(gif->saved, pixels * sizeof(DWORD));
    if (!next) return false;
    gif->saved = next;
    gif->saved_cap = pixels;
    return true;
}

static void compose_gif(Picture *pic, GifPatch patch, UINT index, const WICColor *pal) {
    Gif *gif = pic->gif;
    DWORD *canvas = (DWORD *)pic->pixels;
    const DWORD clear = RGB(GetBValue(CANVAS), GetGValue(CANVAS), GetRValue(CANVAS));
    GifPatch prev = gif->last;
    UINT stride = (gif->turns & 1) ? gif->h : gif->w;
    gif->dirty = gif_display_rect(gif, patch);
    if (!index) {
        gif->dirty = (RECT){0, 0, (LONG)stride, (LONG)((gif->turns & 1) ? gif->w : gif->h)};
        if (patch.w != gif->w || patch.h != gif->h) {
            for (size_t i = 0; i < (size_t)gif->w * gif->h; ++i) canvas[i] = clear;
            pic->bar.transparent = true;
        }
    } else if (prev.disposal == 2 || prev.disposal == 3) {
        RECT r = gif_display_rect(gif, prev);
        UnionRect(&gif->dirty, &gif->dirty, &r);
        // Restore-previous on frame zero restores a uniform background.
        if (gif->has_saved) gif_copy_saved(gif, canvas, prev, true);
        else {
            for (LONG y = r.top; y < r.bottom; ++y) {
                DWORD *row = canvas + (size_t)y * stride;
                for (LONG x = r.left; x < r.right; ++x) row[x] = clear;
            }
        }
    }
    gif->has_saved = index && patch.disposal == 3;
    if (gif->has_saved) gif_copy_saved(gif, canvas, patch, false);

    DWORD *origin;
    ptrdiff_t dx, dy;
    gif_strides(gif, patch.left, patch.top, canvas, &origin, &dx, &dy);
    for (UINT y = 0; y < patch.h; ++y) {
        DWORD *row = origin + (ptrdiff_t)y * dy;
        size_t off = (size_t)y * patch.w;
        for (UINT x = 0; x < patch.w; ++x) {
            DWORD c = pal ? pal[gif->scratch[off + x]] : ((const DWORD *)gif->scratch)[off + x];
            if (!(c >> 24)) {
                pic->bar.transparent = true;
                if (index) continue;
                c = clear;
            }
            row[(ptrdiff_t)x * dx] = c;
        }
    }
    gif->last = patch;
    gif->index = index;
}

// Returns 1 on 8bpp decode, 0 to fall back to 32bpp BGRA, -1 on hard failure.
static int gif_decode_indexed(Gif *gif, IWICBitmapFrameDecode *frame,
                              UINT w, UINT h, WICColor pal[256]) {
    WICPixelFormatGUID fmt;
    if (FAILED(IWICBitmapFrameDecode_GetPixelFormat(frame, &fmt)) ||
        !IsEqualGUID(&fmt, &GUID_WICPixelFormat8bppIndexed)) return 0;
    IWICImagingFactory *tmp_factory = NULL;
    IWICPalette *palette = gif->palette;
    if (!palette) {
        if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                    &IID_IWICImagingFactory, (void **)&tmp_factory)) ||
            FAILED(IWICImagingFactory_CreatePalette(tmp_factory, &palette))) {
            if (tmp_factory) IWICImagingFactory_Release(tmp_factory);
            return 0;
        }
    }
    memset(pal, 0, 256 * sizeof(*pal));
    UINT actual = 0;
    int status = 0;
    if (SUCCEEDED(IWICBitmapFrameDecode_CopyPalette(frame, palette)) &&
        SUCCEEDED(IWICPalette_GetColors(palette, 256, pal, &actual)) && actual > 0) {
        size_t need = (size_t)w * h;
        status = (gif_ensure_scratch(gif, need) &&
                  SUCCEEDED(IWICBitmapFrameDecode_CopyPixels(frame, NULL, w, (UINT)need, gif->scratch)))
                 ? 1 : -1;
    }
    if (tmp_factory) {
        IWICPalette_Release(palette);
        IWICImagingFactory_Release(tmp_factory);
    }
    return status;
}

static bool gif_frame(Picture *pic, IWICBitmapDecoder *decoder, UINT index) {
    Gif *gif = pic->gif;
    IWICBitmapFrameDecode *frame = NULL;
    IWICMetadataQueryReader *info = NULL;
    IWICBitmapSource *source = NULL;
    GifPatch patch = {0};
    bool ok = false;
    if (FAILED(IWICBitmapDecoder_GetFrame(decoder, index, &frame))) goto done;
    if (FAILED(IWICBitmapFrameDecode_GetMetadataQueryReader(frame, &info)) ||
        FAILED(IWICBitmapFrameDecode_GetSize(frame, &patch.w, &patch.h))) goto done;
    patch.left = gif_number(info, L"/imgdesc/Left");
    patch.top = gif_number(info, L"/imgdesc/Top");
    patch.disposal = gif_number(info, L"/grctlext/Disposal");
    if (!patch.w || !patch.h || patch.w > gif->w || patch.h > gif->h ||
        patch.left > gif->w - patch.w || patch.top > gif->h - patch.h) goto done;
    // The logical screen is limited to MAX_PIXELS. Both WIC byte counts fit UINT.
    size_t pixels = (size_t)patch.w * patch.h;
    WICColor pal[256];
    int indexed = gif_decode_indexed(gif, frame, patch.w, patch.h, pal);
    if (indexed < 0) goto done;
    if (!indexed) {
        size_t size = pixels * sizeof(DWORD);
        if (!gif_ensure_scratch(gif, size) ||
            FAILED(WICConvertBitmapSource(&GUID_WICPixelFormat32bppBGRA,
                (IWICBitmapSource *)frame, &source)) ||
            FAILED(IWICBitmapSource_CopyPixels(source, NULL, patch.w * 4, (UINT)size, gif->scratch)))
            goto done;
    }
    // Allocate restore buffer before mutating the canvas so an OOM or broken
    // tail always leaves the last good frame intact on screen.
    if (index && patch.disposal == 3 && !gif_ensure_saved(gif, pixels)) goto done;

    UINT delay = gif_number(info, L"/grctlext/Delay");
    gif->delay = delay < 2 ? 100 : delay * 10;
    compose_gif(pic, patch, index, indexed ? pal : NULL);
    ok = true;
done:
    if (source) IWICBitmapSource_Release(source);
    if (info) IWICMetadataQueryReader_Release(info);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    return ok;
}

static bool load_gif(const wchar_t *path, IWICBitmapDecoder *decoder, Picture *pic) {
    UINT count;
    if (FAILED(IWICBitmapDecoder_GetFrameCount(decoder, &count)) || count < 2) return false;
    Gif *gif = calloc(1, sizeof(*gif));
    if (!gif) return false;
    gif->count = count;
    IWICMetadataQueryReader *info = NULL;
    if (FAILED(IWICBitmapDecoder_GetMetadataQueryReader(decoder, &info))) goto fail;
    gif->w = gif_number(info, L"/logscrdesc/Width");
    gif->h = gif_number(info, L"/logscrdesc/Height");
    gif->repeats = gif_repeats(info);
    IWICMetadataQueryReader_Release(info);
    if (!gif->w || !gif->h || (uint64_t)gif->w * gif->h > MAX_PIXELS) goto fail;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) goto fail;
    LARGE_INTEGER size;
    DWORD read;
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart <= 256 * 1024 * 1024 &&
              (gif->bytes = malloc(size.LowPart)) &&
              ReadFile(file, gif->bytes, size.LowPart, &read, NULL) && read == size.LowPart;
    CloseHandle(file);
    if (!ok) goto fail;
    gif->size = read;
    pic->gif = gif;
    pic->pixels = malloc(4 * (size_t)gif->w * gif->h);
    if (!pic->pixels || !gif_frame(pic, decoder, 0)) goto fail;
    // Release frame-0 scratch so preloaded or immediately paused GIFs keep no transient buffer.
    gif_trim_idle(gif, false);
    pic->w = gif->w;
    pic->h = gif->h;
    pic->bar.playback = tr_viewer_gif_space_to_pause(pp_ui_lang());
    wcscpy_s(pic->bar.format, ARRAYSIZE(pic->bar.format), L"GIF");
    return true;
fail:
    free(pic->pixels);
    pic->pixels = NULL;
    pic->gif = NULL;
    free_gif(gif);
    return false;
}

static bool gif_decoder(Gif *gif) {
    IWICImagingFactory *factory = NULL;
    IWICStream *stream = NULL;
    bool ok = SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                         &IID_IWICImagingFactory, (void **)&factory)) &&
              SUCCEEDED(IWICImagingFactory_CreateStream(factory, &stream)) &&
              SUCCEEDED(IWICStream_InitializeFromMemory(stream, gif->bytes, gif->size)) &&
              SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(factory, (IStream *)stream,
                        NULL, WICDecodeMetadataCacheOnDemand, &gif->decoder));
    if (ok && !gif->palette)
        (void)IWICImagingFactory_CreatePalette(factory, &gif->palette);
    if (stream) IWICStream_Release(stream);
    if (factory) IWICImagingFactory_Release(factory);
    return ok;
}

static void start_gif(HWND hwnd, Picture *pic) {
    if (!gif_playing(pic)) return;
    Gif *gif = pic->gif;
    gif->due = GetTickCount64() + gif->delay;
    SetTimer(hwnd, gif_timer, gif->delay, NULL);
}

static void toggle_gif(HWND hwnd, Picture *pic) {
    Gif *gif = pic->gif;
    if (gif->ended) {
        if (!gif->decoder || !gif_frame(pic, gif->decoder, 0)) return;
        gif->completed = 0;
        gif->ended = false;
    } else gif->paused = !gif->paused;
    const PpLang lang = pp_ui_lang();
    pic->bar.playback = gif->paused ? tr_viewer_gif_paused_resume(lang) : tr_viewer_gif_space_to_pause(lang);
    if (gif->paused) {
        KillTimer(hwnd, gif_timer);
        gif_trim_idle(gif, false);
    } else start_gif(hwnd, pic);
    schedule_ocr(hwnd, pic);
    viewer_redraw(hwnd, pic, NULL);
}

static RECT gif_screen_dirty(const Gif *gif, Span x, Span y, RECT image) {
    RECT empty = {0};
    if (x.count <= 0 || y.count <= 0 || IsRectEmpty(&image)) return empty;
    // Mixed-axis stretching falls back to GDI with a mode selected by the viewer.
    if ((x.count > x.length) != (y.count > y.length)) return image;
    RECT visible = {x.first, y.first, x.first + x.count, y.first + y.count};
    RECT src;
    if (!IntersectRect(&src, &gif->dirty, &visible)) return empty;
    int64_t x0 = src.left - x.first, x1 = src.right - x.first;
    int64_t y0 = src.top - y.first, y1 = src.bottom - y.first;
    // Include neighbouring samples for sharpening and fractional GDI rounding.
    int pad_x = x.count == x.length ? 0 : 2;
    int pad_y = y.count == y.length ? 0 : 2;
    RECT dirty = {
        x.pos + (int)(x0 * x.length / x.count) - pad_x,
        y.pos + (int)(y0 * y.length / y.count) - pad_y,
        x.pos + (int)((x1 * x.length + x.count - 1) / x.count) + pad_x,
        y.pos + (int)((y1 * y.length + y.count - 1) / y.count) + pad_y
    };
    IntersectRect(&dirty, &dirty, &image);
    return dirty;
}

static void advance_gif(HWND hwnd, Picture *pic) {
    Gif *gif = pic->gif;
    if (!gif_playing(pic)) return;
    KillTimer(hwnd, gif_timer);
    ULONGLONG now = GetTickCount64();
    // A queued timer from an earlier selection may arrive before this frame is due.
    if (now < gif->due) {
        SetTimer(hwnd, gif_timer, (UINT)(gif->due - now), NULL);
        return;
    }
    if (IsIconic(hwnd)) {
        gif_trim_idle(gif, false);
        SetTimer(hwnd, gif_timer, 200, NULL);
        return;
    }
    UINT index = gif->index + 1;
    if (index == gif->count) {
        if (gif->completed == gif->repeats) goto end;
        if (gif->repeats != UINT_MAX) ++gif->completed;
        index = 0;
    }
    bool transparent = pic->bar.transparent;
    if ((!gif->decoder && !gif_decoder(gif)) || !gif_frame(pic, gif->decoder, index)) goto end;
    RECT area = image_area(hwnd, pic);
    Span x, y;
    image_spans(pic, area, &x, &y);
    RECT image = {x.pos, y.pos, x.pos + x.length, y.pos + y.length};
    IntersectRect(&image, &image, &area);
    if (transparent != pic->bar.transparent) {
        viewer_redraw(hwnd, pic, NULL);
    } else {
        RECT dirty = gif_screen_dirty(gif, x, y, image);
        if (!IsRectEmpty(&dirty)) viewer_redraw(hwnd, pic, &dirty);
    }
    POINT cursor;
    if (!pic->tools.notice && GetCursorPos(&cursor) && ScreenToClient(hwnd, &cursor))
        sample_at(hwnd, pic, cursor);
    // Use absolute deadlines to avoid accumulating timer and decode latency.
    now = GetTickCount64();
    gif->due += gif->delay;
    if (gif->due <= now) gif->due = now + USER_TIMER_MINIMUM;
    SetTimer(hwnd, gif_timer, (UINT)(gif->due - now), NULL);
    return;
end:
    gif->ended = true;
    gif_trim_idle(gif, true);
    const PpLang lang = pp_ui_lang();
    pic->bar.playback = gif->decoder ? tr_viewer_gif_space_to_replay(lang) : tr_viewer_gif_playback_unavailable(lang);
    schedule_ocr(hwnd, pic);
    viewer_redraw(hwnd, pic, NULL);
}
