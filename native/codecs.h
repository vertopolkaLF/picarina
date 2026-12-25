// Load only on first use in a worker, never from the current image's directory.
typedef size_t (*CodecConvert)(uint32_t, uint32_t, const uint8_t *, size_t, uint32_t *);
typedef int32_t (*CodecTake)(uint8_t *, size_t);
static CodecConvert codec_convert;
static CodecTake codec_take;
static INIT_ONCE codec_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK load_codecs(PINIT_ONCE once, void *param, void **context) {
    (void)once; (void)param; (void)context;
    wchar_t path[4096];
    DWORD n = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
    if (!n || n >= ARRAYSIZE(path)) return FALSE;
    wchar_t *slash = wcsrchr(path, L'\\');
    if (!slash || wcscpy_s(slash + 1, ARRAYSIZE(path) - (slash + 1 - path),
                           L"picpaster_codecs.dll")) return FALSE;
    HMODULE module = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) return FALSE;
    codec_convert = (CodecConvert)(void *)GetProcAddress(module, "pp_convert");
    codec_take = (CodecTake)(void *)GetProcAddress(module, "pp_take");
    if (codec_convert && codec_take) return TRUE;
    FreeLibrary(module);
    return FALSE;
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
