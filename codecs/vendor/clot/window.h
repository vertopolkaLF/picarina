// Windows.Graphics.Capture supplies only the selected HWND. Never fall back
// to a desktop crop when the source disappears or capture is denied.
#include <d3d11.h>
#include <dwmapi.h>
#include <roapi.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#define WC(name) __x_ABI_CWindows_CGraphics_CCapture_C##name
typedef __x_ABI_CWindows_CGraphics_CSizeInt32 SizeInt;
typedef __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DDevice WinDevice;
typedef __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DSurface WinSurface;

// The SDK declares these two interop interfaces only for C++.
typedef struct ItemFactory ItemFactory;
struct ItemFactory {
    struct {
        IUnknownVtbl base;
        HRESULT(STDMETHODCALLTYPE *CreateForWindow)(ItemFactory *, HWND, REFIID, void **);
        HRESULT(STDMETHODCALLTYPE *CreateForMonitor)(ItemFactory *, HMONITOR, REFIID, void **);
    } *lpVtbl;
};
typedef struct Access Access;
struct Access {
    struct {
        IUnknownVtbl base;
        HRESULT(STDMETHODCALLTYPE *GetInterface)(Access *, REFIID, void **);
    } *lpVtbl;
};

typedef struct {
    WC(IGraphicsCaptureItem) * item;
    WC(IDirect3D11CaptureFramePool) * pool;
    WC(IGraphicsCaptureSession) * session;
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    ID3D11Texture2D *staging;
    SizeInt size;
    BOOL cursor;
    UINT fps;
    WinDevice *win;
} WindowSource;

#define RELEASE(o)                                                                                           \
    do {                                                                                                     \
        if (o) IUnknown_Release((IUnknown *)(o));                                                            \
    } while (0)
static HRESULT factory(const WCHAR *name, REFIID iid, void **out) {
    HSTRING str = NULL;
    HRESULT hr = WindowsCreateString(name, (UINT32)wcslen(name), &str);
    if (SUCCEEDED(hr)) hr = RoGetActivationFactory(str, iid, out);
    WindowsDeleteString(str);
    return hr;
}

static void close_capture_object(IUnknown *o) {
    static const IID closable = {
        0x30d5a829, 0x7fa4, 0x4026, {0x83, 0xbb, 0xd7, 0x5b, 0xae, 0x4e, 0xa9, 0x9e}};
    __x_ABI_CWindows_CFoundation_CIClosable *c = NULL;
    if (o && SUCCEEDED(IUnknown_QueryInterface(o, &closable, (void **)&c))) {
        c->lpVtbl->Close(c);
        RELEASE(c);
    }
    RELEASE(o);
}
static void suspend_window(WindowSource *s) {
    close_capture_object((IUnknown *)s->session);
    close_capture_object((IUnknown *)s->pool);
    s->session = NULL;
    s->pool = NULL;
}

static void end_window(WindowSource *s) {
    suspend_window(s);
    RELEASE(s->win);
    RELEASE(s->item);
    RELEASE(s->staging);
    RELEASE(s->context);
    RELEASE(s->device);
}

static HRESULT resume_window(WindowSource *s) {
    HRESULT hr;
    static const IID pool = {0x589b103f, 0x6bbc, 0x5df5, {0xa9, 0x91, 0x02, 0xe2, 0x8b, 0x3b, 0x66, 0xd5}};
    static const IID cursor = {0x2c39ae40, 0x7d2e, 0x5044, {0x80, 0x4e, 0x8b, 0x67, 0x99, 0xd4, 0xcf, 0x9e}};
    WC(IDirect3D11CaptureFramePoolStatics2) *p = NULL;
    WC(IGraphicsCaptureSession2) *options = NULL;
    CHECK(factory(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool", &pool, (void **)&p));
    CHECK(p->lpVtbl->CreateFreeThreaded(p, s->win, DirectXPixelFormat_B8G8R8A8UIntNormalized, 3, s->size,
                                        &s->pool));
    CHECK(s->pool->lpVtbl->CreateCaptureSession(s->pool, s->item, &s->session));
    CHECK(s->session->lpVtbl->QueryInterface(s->session, &cursor, (void **)&options));
    CHECK(options->lpVtbl->put_IsCursorCaptureEnabled(options, s->cursor));
#ifdef ____x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession5_INTERFACE_DEFINED__
    // WGC rounds up to a display refresh. Leave headroom for phase differences.
    static const IID pacing = {0x67c0ea62, 0x1f85, 0x5061, {0x92, 0x5a, 0x23, 0x9b, 0xe0, 0xac, 0x09, 0xcb}};
    WC(IGraphicsCaptureSession5) *paced = NULL;
    if (s->fps && SUCCEEDED(s->session->lpVtbl->QueryInterface(s->session, &pacing, (void **)&paced))) {
        __x_ABI_CWindows_CFoundation_CTimeSpan interval = {3125000 / s->fps};
        paced->lpVtbl->put_MinUpdateInterval(paced, interval);
        RELEASE(paced);
    }
#endif
    CHECK(s->session->lpVtbl->StartCapture(s->session));
done:
    RELEASE(options);
    RELEASE(p);
    return hr;
}

static HRESULT start_target(WindowSource *s, HWND hwnd, HMONITOR monitor, ID3D11Device *shared, BOOL cursor) {
    if (!!hwnd == !!monitor) return E_INVALIDARG;
    s->cursor = cursor;
    static const IID interop = {0x3628e81b, 0x3cac, 0x4c60, {0xb7, 0xf4, 0x23, 0xce, 0x0e, 0x0c, 0x33, 0x56}};
    static const IID item = {0x79c3f95b, 0x31f7, 0x4ec2, {0xa4, 0x64, 0x63, 0x2e, 0xf5, 0xd3, 0x07, 0x60}};
    static const IID device = {0xa37624ab, 0x8d5f, 0x4650, {0x9d, 0x3e, 0x9e, 0xae, 0x3d, 0x9b, 0xc6, 0x70}};
    ItemFactory *f = NULL;
    IDXGIDevice *dx = NULL;
    IInspectable *inspectable = NULL;
    HRESULT hr;
    CHECK(factory(L"Windows.Graphics.Capture.GraphicsCaptureItem", &interop, (void **)&f));
    if (hwnd) CHECK(f->lpVtbl->CreateForWindow(f, hwnd, &item, (void **)&s->item));
    else CHECK(f->lpVtbl->CreateForMonitor(f, monitor, &item, (void **)&s->item));
    CHECK(s->item->lpVtbl->get_Size(s->item, &s->size));
    if (s->size.Width < 2 || s->size.Height < 2) {
        hr = E_INVALIDARG;
        goto done;
    }
    if (shared) {
        s->device = shared;
        ID3D11Device_AddRef(shared);
        ID3D11Device_GetImmediateContext(shared, &s->context);
    } else {
        CHECK(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                NULL, 0, D3D11_SDK_VERSION, &s->device, NULL, &s->context));
    }
    CHECK(ID3D11Device_QueryInterface(s->device, &IID_IDXGIDevice, (void **)&dx));
    CHECK(CreateDirect3D11DeviceFromDXGIDevice(dx, &inspectable));
    CHECK(IInspectable_QueryInterface(inspectable, &device, (void **)&s->win));
    hr = resume_window(s);
done:
    RELEASE(inspectable);
    RELEASE(dx);
    RELEASE(f);
    return hr;
}

static HRESULT start_window(WindowSource *s, HWND hwnd) {
    return start_target(s, hwnd, NULL, NULL, FALSE);
}

// The texture is valid until the caller releases it and closes the holding WGC frame.
static HRESULT next_texture(WindowSource *s, WC(IDirect3D11CaptureFrame) **held, ID3D11Texture2D **texture) {
    static const IID access = {0xa9b3d012, 0x3df2, 0x4ee3, {0xb8, 0xd1, 0x86, 0x95, 0xf4, 0x57, 0xd3, 0xc1}};
    WC(IDirect3D11CaptureFrame) *frame = NULL;
    WinSurface *surface = NULL;
    ID3D11Texture2D *tex = NULL;
    Access *a = NULL;
    SizeInt size;
    HRESULT hr;
    CHECK(s->pool->lpVtbl->TryGetNextFrame(s->pool, &frame));
    if (!frame) return S_FALSE;
    // Bound the drain even if the producer is faster than the recording.
    for (int n = 1; n < 3; n++) {
        WC(IDirect3D11CaptureFrame) *newer = NULL;
        CHECK(s->pool->lpVtbl->TryGetNextFrame(s->pool, &newer));
        if (!newer) break;
        close_capture_object((IUnknown *)frame);
        frame = newer;
    }
    CHECK(frame->lpVtbl->get_ContentSize(frame, &size));
    if (size.Width != s->size.Width || size.Height != s->size.Height) {
        hr = HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
        goto done;
    }
    CHECK(frame->lpVtbl->get_Surface(frame, &surface));
    CHECK(surface->lpVtbl->QueryInterface(surface, &access, (void **)&a));
    CHECK(a->lpVtbl->GetInterface(a, &IID_ID3D11Texture2D, (void **)&tex));
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D_GetDesc(tex, &desc);
    if (desc.Width != (UINT)size.Width || desc.Height != (UINT)size.Height) {
        hr = E_UNEXPECTED;
        goto done;
    }
    *held = frame;
    *texture = tex;
    frame = NULL;
    tex = NULL;
done:
    RELEASE(tex);
    RELEASE(a);
    RELEASE(surface);
    close_capture_object((IUnknown *)frame);
    return hr;
}

static HRESULT window_pixels(WindowSource *s, BYTE *pixels) {
    WC(IDirect3D11CaptureFrame) *frame = NULL;
    ID3D11Texture2D *tex = NULL;
    HRESULT hr = next_texture(s, &frame, &tex);
    if (hr != S_OK) return hr;
    SizeInt size = s->size;
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D_GetDesc(tex, &desc);
    if (!s->staging) {
        desc.BindFlags = desc.MiscFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.Usage = D3D11_USAGE_STAGING;
        CHECK(ID3D11Device_CreateTexture2D(s->device, &desc, NULL, &s->staging));
    }
    ID3D11DeviceContext_CopyResource(s->context, (ID3D11Resource *)s->staging, (ID3D11Resource *)tex);
    D3D11_MAPPED_SUBRESOURCE map;
    CHECK(ID3D11DeviceContext_Map(s->context, (ID3D11Resource *)s->staging, 0, D3D11_MAP_READ, 0, &map));
    for (int y = 0; y < size.Height; y++)
        memcpy(pixels + y * size.Width * 4, (BYTE *)map.pData + y * map.RowPitch, size.Width * 4);
    ID3D11DeviceContext_Unmap(s->context, (ID3D11Resource *)s->staging, 0);
done:
    RELEASE(tex);
    close_capture_object((IUnknown *)frame);
    return hr;
}

static HRESULT first_window_frame(WindowSource *s, BYTE *pixels) {
    ULONGLONG until = GetTickCount64() + 4000;
    do {
        HRESULT hr = window_pixels(s, pixels);
        if (hr != S_FALSE) return hr;
        Sleep(8);
    } while (GetTickCount64() < until);
    return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
}
