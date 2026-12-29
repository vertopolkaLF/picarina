#pragma once
#include "markup.h"
// Load only on first use, never from the current image's directory.
typedef size_t (*CodecConvert)(uint32_t, uint32_t, const uint8_t *, size_t, uint32_t *);
typedef int32_t (*CodecTake)(uint8_t *, size_t);
typedef int32_t (*CodecOcr)(const uint8_t *, uint32_t, uint32_t, void *, OcrEmit);
typedef int32_t (*CodecQr)(const uint8_t *, uint32_t, uint32_t, uint16_t *, size_t);
typedef int64_t (*CodecCaptureConfig)(int32_t, const uint8_t *, size_t);
typedef int32_t (*ToolRun)(int32_t (*send)(const uint8_t *, size_t));
static ToolRun tool_run;
static CodecCaptureConfig codec_capture_config;
static CodecQr codec_qr;
static CodecOcr codec_ocr;
static CodecConvert codec_convert;
static CodecTake codec_take;
static INIT_ONCE codec_once = INIT_ONCE_STATIC_INIT;

// Blood runs a hashed EXE from the project cache. Prefer the latest local
// build there, even if a previous DLL was staged beside the cached EXE.
static HMODULE load_dev_codecs(const wchar_t *path, const wchar_t *slash) {
    static const wchar_t suffix[] = L"\\.blood\\store-main\\run";
    size_t dir_len = (size_t)(slash - path);
    if (dir_len < ARRAYSIZE(suffix) - 1) return NULL;
    size_t root_len = dir_len - (ARRAYSIZE(suffix) - 1);
    if (_wcsnicmp(path + root_len, suffix, ARRAYSIZE(suffix) - 1)) return NULL;
    wchar_t dll[4096];
    static const wchar_t relative[] = L"\\dist\\picarina_codecs.dll";
    if (root_len + ARRAYSIZE(relative) > ARRAYSIZE(dll)) return NULL;
    wmemcpy(dll, path, root_len);
    wmemcpy(dll + root_len, relative, ARRAYSIZE(relative));
    return LoadLibraryExW(dll, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
}

static BOOL CALLBACK load_codecs(PINIT_ONCE once, void *param, void **context) {
    (void)once; (void)param; (void)context;
    wchar_t path[4096];
    DWORD n = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
    if (!n || n >= ARRAYSIZE(path)) return FALSE;
    wchar_t *slash = wcsrchr(path, L'\\');
    if (!slash) return FALSE;
    HMODULE module = load_dev_codecs(path, slash);
    if (!module) {
        if (wcscpy_s(slash + 1, ARRAYSIZE(path) - (slash + 1 - path),
                     L"picarina_codecs.dll")) return FALSE;
        module = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
    if (!module) return FALSE;
    codec_convert = (CodecConvert)(void *)GetProcAddress(module, "pp_convert");
    codec_take = (CodecTake)(void *)GetProcAddress(module, "pp_take");
    if (codec_convert && codec_take) {
        markup_tools = (MarkupTools)(void *)GetProcAddress(module, "pp_markup_tools");
        markup_large_icon = (MarkupLargeIcon)(void *)GetProcAddress(module, "pp_markup_large_icon");
        markup_event = (MarkupEvent)(void *)GetProcAddress(module, "pp_markup_event");
        codec_capture_config = (CodecCaptureConfig)(void *)GetProcAddress(module, "pp_capture_config");
        tool_run = (ToolRun)(void *)GetProcAddress(module, "pp_tool_run");
        codec_qr = (CodecQr)(void *)GetProcAddress(module, "pp_qr");
        codec_ocr = (CodecOcr)(void *)GetProcAddress(module, "pp_ocr");
        return TRUE;
    }
    FreeLibrary(module);
    return FALSE;
}

int32_t pp_viewer_qr(const uint8_t *gray, uint32_t w, uint32_t h, uint16_t *out, size_t capacity) {
    return InitOnceExecuteOnce(&codec_once, load_codecs, NULL, NULL) && codec_qr
        ? codec_qr(gray, w, h, out, capacity) : -1;
}

int32_t pp_viewer_ocr(const uint8_t *gray, uint32_t w, uint32_t h, void *ctx, OcrEmit emit) {
    return InitOnceExecuteOnce(&codec_once, load_codecs, NULL, NULL) && codec_ocr
        && codec_ocr(gray, w, h, ctx, emit);
}

int64_t pp_win_convert(uint32_t format, uint32_t quality, const uint8_t *bytes, size_t len,
                       uint32_t *dims, size_t count) {
    if (!bytes || !len || !dims || count != 2) return 0;
    if (!InitOnceExecuteOnce(&codec_once, load_codecs, NULL, NULL)) return -1;
    return (int64_t)codec_convert(format, quality, bytes, len, dims);
}

int32_t pp_win_take_pixels(uint8_t *bytes, size_t len) {
    return bytes && len && InitOnceExecuteOnce(&codec_once, load_codecs, NULL, NULL)
        && codec_take(bytes, len);
}
