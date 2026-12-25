#pragma once
#include <wincodec.h>

static const wchar_t *const menu_inputs[] = {
    L"png", L"jpg", L"jpeg", L"webp", L"bmp", L"gif", L"ico", L"svg", L"avif", L"tif", L"tiff", L"jxl"
};

typedef struct {
    wchar_t ext[256][17];
    unsigned count;
} ViewerTypes;

static bool viewer_extension(const wchar_t *ext) {
    if (ext[0] != L'.' || !ext[1] || wcslen(ext) > 16) return false;
    for (const wchar_t *p = ext + 1; *p; ++p) {
        if (!(*p >= L'a' && *p <= L'z') && !(*p >= L'A' && *p <= L'Z') &&
            !(*p >= L'0' && *p <= L'9')) return false;
    }
    return true;
}

static bool viewer_has(const ViewerTypes *types, const wchar_t *ext) {
    for (unsigned i = 0; i < types->count; ++i)
        if (!_wcsicmp(types->ext[i], ext)) return true;
    return false;
}

static void viewer_add(ViewerTypes *types, const wchar_t *ext) {
    if (!viewer_extension(ext) || viewer_has(types, ext) || types->count == ARRAYSIZE(types->ext)) return;
    wchar_t *dst = types->ext[types->count++];
    wcscpy_s(dst, ARRAYSIZE(types->ext[0]), ext);
    CharLowerBuffW(dst, (DWORD)wcslen(dst));
}

// The viewer uses the same WIC decoders. Include optional types such as
// HEIF and camera RAW only on systems whose decoders advertise them.
static void viewer_types(ViewerTypes *types) {
    for (unsigned i = 0; i < ARRAYSIZE(menu_inputs); ++i) {
        wchar_t ext[17];
        swprintf(ext, ARRAYSIZE(ext), L".%ls", menu_inputs[i]);
        viewer_add(types, ext);
    }
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) return;
    IWICImagingFactory *factory = NULL;
    IEnumUnknown *items = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                   &IID_IWICImagingFactory, (void **)&factory)) &&
        SUCCEEDED(factory->lpVtbl->CreateComponentEnumerator(factory, WICDecoder,
                  WICComponentEnumerateDefault, &items))) {
        IUnknown *entry;
        while (items->lpVtbl->Next(items, 1, &entry, NULL) == S_OK) {
            IWICBitmapDecoderInfo *info;
            if (SUCCEEDED(entry->lpVtbl->QueryInterface(entry, &IID_IWICBitmapDecoderInfo, (void **)&info))) {
                wchar_t mime[2048], extensions[2048], *next = NULL;
                UINT n;
                if (SUCCEEDED(info->lpVtbl->GetMimeTypes(info, ARRAYSIZE(mime), mime, &n)) &&
                    !_wcsnicmp(mime, L"image/", 6) &&
                    SUCCEEDED(info->lpVtbl->GetFileExtensions(info, ARRAYSIZE(extensions), extensions, &n))) {
                    for (wchar_t *ext = wcstok_s(extensions, L",; ", &next); ext; ext = wcstok_s(NULL, L",; ", &next))
                        viewer_add(types, ext);
                }
                info->lpVtbl->Release(info);
            }
            entry->lpVtbl->Release(entry);
        }
        items->lpVtbl->Release(items);
    }
    if (factory) factory->lpVtbl->Release(factory);
    if (SUCCEEDED(init)) CoUninitialize();
}
