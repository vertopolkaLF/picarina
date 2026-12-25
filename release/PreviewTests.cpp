// Opt-in smoke test on fresh files, with Picarina registered for both formats.
// The parent stays hidden. Never show a window or change the registry here.
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <thumbcache.h>
#include <cstdio>

#define CHECK(call) do { HRESULT hr_ = (call); if (FAILED(hr_)) { \
    fprintf(stderr, "%s failed: %08lx\n", #call, (unsigned long)hr_); return 1; } } while (0)

static int check(const wchar_t *path) {
    const wchar_t *ext = PathFindExtensionW(path);
    CLSID ids[2];
    const wchar_t *keys[] = {L"{E357FCCD-A995-4576-B01F-234630154E96}", L"{8895B1C6-B41F-4C1C-A562-0D564250836F}"};
    const wchar_t *wanted[] = {L"{09776CE1-211F-4389-81D1-FD600806A712}", L"{997685A6-971C-4516-9EB9-464800570873}"};
    for (int i = 0; i < 2; i++) {
        wchar_t value[100];
        DWORD count = ARRAYSIZE(value);
        CHECK(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_SHELLEXTENSION, ext, keys[i], value, &count));
        wprintf(L"%ls %ls\n", ext, value);
        if (_wcsicmp(value, wanted[i])) return 1;
        CHECK(CLSIDFromString(value, &ids[i]));
    }
    IShellItemImageFactory *factory = nullptr;
    CHECK(SHCreateItemFromParsingName(path, nullptr, IID_PPV_ARGS(&factory)));
    HBITMAP image = nullptr;
    CHECK(factory->GetImage({256,256}, SIIGBF_THUMBNAILONLY, &image));
    BITMAP info = {};
    if (!GetObjectW(image, sizeof(info), &info)) return 1;
    wprintf(L"Thumbnail %ld x %ld\n", info.bmWidth, info.bmHeight);
    DeleteObject(image);
    factory->Release();

    HWND parent = CreateWindowW(L"STATIC",L"",WS_POPUP,0,0,400,300,nullptr,nullptr,nullptr,nullptr);
    if (!parent) return 1;
    IPreviewHandler *handler = nullptr;
    CHECK(CoCreateInstance(ids[1], nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&handler)));
    IInitializeWithStream *init = nullptr;
    CHECK(handler->QueryInterface(IID_PPV_ARGS(&init)));
    IStream *stream = nullptr;
    CHECK(SHCreateStreamOnFileEx(path, STGM_READ | STGM_SHARE_DENY_NONE, 0, FALSE, nullptr, &stream));
    CHECK(init->Initialize(stream, STGM_READ));
    stream->Release();
    init->Release();
    RECT r = {0,0,400,300};
    CHECK(handler->SetWindow(parent, &r));
    CHECK(handler->DoPreview());
    r.right = 320;
    CHECK(handler->SetRect(&r));
    HWND child = GetWindow(parent, GW_CHILD);
    RECT bounds = {};
    if (child) {
        auto old = SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(child));
        GetClientRect(child, &bounds);
        SetThreadDpiAwarenessContext(old);
    }
    wprintf(L"child %p: %ld x %ld\n", (void*)child, bounds.right, bounds.bottom);
    if (!child || bounds.right != 320) return 1;
    CHECK(handler->Unload());
    handler->Release();
    DestroyWindow(parent);
    wprintf(L"Preview host OK\n");
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CHECK(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    if (argc < 2) return 1;
    int result = 0;
    for (int i = 1; i < argc; i++) result |= check(argv[i]);
    CoUninitialize();
    return result;
}
