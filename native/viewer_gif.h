// Keep compressed data, the displayed canvas and (only for restore-previous)
// one saved rectangle. Never retain a file handle or pass COM objects from
// the gallery worker to the viewer thread.
static const UINT_PTR gif_timer = 4;

typedef struct {
    UINT left, top, w, h, disposal;
    DWORD *bits;
} GifPatch;

typedef struct Gif {
    BYTE *bytes;
    DWORD size;
    IWICBitmapDecoder *decoder;
    UINT w, h, turns, count, index, repeats, completed, delay;
    ULONGLONG due;
    bool paused, ended;
    GifPatch last;
} Gif;

static bool gif_playing(const Picture *pic) {
    return pic->gif && !pic->gif->paused && !pic->gif->ended;
}

static void rotate_gif(Picture *pic) {
    if (pic->gif) pic->gif->turns = (pic->gif->turns + 1) % 4;
}

static void free_gif(Gif *gif) {
    if (!gif) return;
    if (gif->decoder) IWICBitmapDecoder_Release(gif->decoder);
    free(gif->bytes);
    free(gif->last.bits);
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
static UINT gif_offset(const Gif *gif, UINT x, UINT y) {
    switch (gif->turns) {
    case 1: return x * gif->h + gif->h - 1 - y;
    case 2: return gif->w * gif->h - 1 - (y * gif->w + x);
    case 3: return (gif->w - 1 - x) * gif->h + y;
    default: return y * gif->w + x;
    }
}

static void compose_gif(Picture *pic, GifPatch patch, UINT index) {
    Gif *gif = pic->gif;
    DWORD *canvas = (DWORD *)pic->pixels;
    // GIF alpha is binary. Store the canvas colour with zero alpha in
    // transparent areas so GDI can display this buffer directly.
    const DWORD clear = RGB(GetBValue(CANVAS), GetGValue(CANVAS), GetRValue(CANVAS));
    GifPatch prev = gif->last;
    if (!index) {
        for (UINT i = 0; i < gif->w * gif->h; ++i) canvas[i] = clear;
    } else if (prev.disposal == 2 || prev.disposal == 3) {
        for (UINT y = 0; y < prev.h; ++y)
            for (UINT x = 0; x < prev.w; ++x)
                canvas[gif_offset(gif, prev.left + x, prev.top + y)] =
                    prev.bits ? prev.bits[y * prev.w + x] : clear;
    }
    free(prev.bits);
    if (!index && (patch.w != gif->w || patch.h != gif->h)) pic->bar.transparent = true;
    for (UINT y = 0; y < patch.h; ++y) {
        for (UINT x = 0; x < patch.w; ++x) {
            DWORD *dst = canvas + gif_offset(gif, patch.left + x, patch.top + y);
            DWORD *src = patch.bits + y * patch.w + x;
            DWORD old = *dst;
            if (*src >> 24) *dst = *src;
            else pic->bar.transparent = true;
            if (patch.disposal == 3) *src = old;
        }
    }
    if (patch.disposal != 3) {
        free(patch.bits);
        patch.bits = NULL;
    }
    gif->last = patch;
    gif->index = index;
}

static bool gif_frame(Picture *pic, IWICBitmapDecoder *decoder, UINT index) {
    Gif *gif = pic->gif;
    IWICBitmapFrameDecode *frame = NULL;
    IWICMetadataQueryReader *info = NULL;
    IWICBitmapSource *source = NULL;
    GifPatch patch = {0};
    bool ok = false;
    if (FAILED(IWICBitmapDecoder_GetFrame(decoder, index, &frame)) ||
        FAILED(IWICBitmapFrameDecode_GetMetadataQueryReader(frame, &info)) ||
        FAILED(IWICBitmapFrameDecode_GetSize(frame, &patch.w, &patch.h))) goto done;
    patch.left = gif_number(info, L"/imgdesc/Left");
    patch.top = gif_number(info, L"/imgdesc/Top");
    patch.disposal = gif_number(info, L"/grctlext/Disposal");
    if (!patch.w || !patch.h || patch.w > gif->w || patch.h > gif->h ||
        patch.left > gif->w - patch.w || patch.top > gif->h - patch.h) goto done;
    UINT size = patch.w * patch.h * 4;
    patch.bits = malloc(size);
    if (!patch.bits || FAILED(WICConvertBitmapSource(&GUID_WICPixelFormat32bppBGRA,
            (IWICBitmapSource *)frame, &source)) ||
        FAILED(IWICBitmapSource_CopyPixels(source, NULL, patch.w * 4, size, (BYTE *)patch.bits))) {
        free(patch.bits);
        goto done;
    }
    // Commit only after a successful decode. A broken tail leaves the last
    // good frame on screen. Treat 0 and 1 centisecond like web browsers.
    UINT delay = gif_number(info, L"/grctlext/Delay");
    gif->delay = delay < 2 ? 100 : delay * 10;
    compose_gif(pic, patch, index);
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
    pic->pixels = malloc(4 * gif->w * gif->h);
    if (!pic->pixels || !gif_frame(pic, decoder, 0)) goto fail;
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
    if (gif->paused) KillTimer(hwnd, gif_timer);
    else start_gif(hwnd, pic);
    schedule_ocr(hwnd, pic);
    viewer_redraw(hwnd, pic, NULL);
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
    viewer_redraw(hwnd, pic, transparent == pic->bar.transparent ? &image : NULL);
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
    const PpLang lang = pp_ui_lang();
    pic->bar.playback = gif->decoder ? tr_viewer_gif_space_to_replay(lang) : tr_viewer_gif_playback_unavailable(lang);
    schedule_ocr(hwnd, pic);
    viewer_redraw(hwnd, pic, NULL);
}
