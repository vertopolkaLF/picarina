// Windows x64 COM entry points are exported by shell.rs in picarina_codecs.dll.
#define NOMINMAX
#include <windows.h>
#include <shobjidl.h>
#include <thumbcache.h>
#include <commctrl.h>
#include <new>

static const CLSID thumbnail = {0x09776ce1,0x211f,0x4389,{0x81,0xd1,0xfd,0x60,0x08,0x06,0xa7,0x12}};
static const CLSID preview = {0x997685a6,0x971c,0x4516,{0x9e,0xb9,0x46,0x48,0x00,0x57,0x08,0x73}};
static LONG objects;
extern "C" HRESULT shell_idle() { return InterlockedCompareExchange(&objects, 0, 0) ? S_FALSE : S_OK; }
extern "C" HBITMAP shell_render(const BYTE*, size_t, UINT);
extern "C" HBITMAP shell_bitmap(UINT w, UINT h, const BYTE* pixels) {
    BITMAPINFO info = {};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), LONG(w), -LONG(h), 1, 32, BI_RGB};
    void* data = nullptr;
    HBITMAP bmp = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &data, nullptr, 0);
    if (bmp) memcpy(data, pixels, size_t(w)*h*4);
    return bmp;
}

class Handler final : public IInitializeWithStream, public IThumbnailProvider,
                      public IPreviewHandler, public IObjectWithSite {
    LONG refs = 1;
    bool pane;
    IStream* stream = nullptr;
    IUnknown* site = nullptr;
    HWND parent = nullptr, child = nullptr;
    RECT rect = {};
    HBITMAP bitmap = nullptr;

    HRESULT render(UINT edge, HBITMAP* result) {
        if (!stream || !edge) return E_INVALIDARG;
        STATSTG stat = {};
        HRESULT hr = stream->Stat(&stat, STATFLAG_NONAME);
        if (FAILED(hr)) return hr;
        if (!stat.cbSize.QuadPart || stat.cbSize.QuadPart > 64*1024*1024) return E_FAIL;
        ULONG size = stat.cbSize.LowPart;
        hr = stream->Seek({}, STREAM_SEEK_SET, nullptr);
        if (FAILED(hr)) return hr;
        BYTE* data = new(std::nothrow) BYTE[size];
        if (!data) return E_OUTOFMEMORY;
        ULONG got = 0;
        hr = stream->Read(data, size, &got);
        if (SUCCEEDED(hr) && got == size) *result = shell_render(data, size, edge);
        delete[] data;
        return *result ? S_OK : E_FAIL;
    }
    static LRESULT CALLBACK paint(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                  UINT_PTR id, DWORD_PTR context) {
        auto self = reinterpret_cast<Handler*>(context);
        if (message == WM_NCDESTROY) {
            self->child = nullptr;
            RemoveWindowSubclass(window, paint, id);
        }
        if (message != WM_PAINT) return DefSubclassProc(window, message, wp, lp);
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(window, &ps);
        RECT r;
        GetClientRect(window, &r);
        FillRect(dc, &r, GetSysColorBrush(COLOR_WINDOW));
        BITMAP b;
        if (GetObjectW(self->bitmap, sizeof(b), &b) && r.right && r.bottom) {
            LONG w = r.right, h = MulDiv(w, b.bmHeight, b.bmWidth);
            if (h > r.bottom) {
                h = r.bottom;
                w = MulDiv(h, b.bmWidth, b.bmHeight);
            }
            HDC src = CreateCompatibleDC(dc);
            HGDIOBJ old = SelectObject(src, self->bitmap);
            AlphaBlend(dc, (r.right-w)/2, (r.bottom-h)/2, w, h, src, 0, 0,
                       b.bmWidth, b.bmHeight, {AC_SRC_OVER,0,255,AC_SRC_ALPHA});
            SelectObject(src, old);
            DeleteDC(src);
        }
        EndPaint(window, &ps);
        return 0;
    }
public:
    explicit Handler(bool isPane) : pane(isPane) { InterlockedIncrement(&objects); }
    ~Handler() { Unload(); SetSite(nullptr); InterlockedDecrement(&objects); }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = InterlockedDecrement(&refs);
        if (!n) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid == IID_IUnknown || iid == IID_IInitializeWithStream)
            *out = static_cast<IInitializeWithStream*>(this);
        else if (!pane && iid == IID_IThumbnailProvider) *out = static_cast<IThumbnailProvider*>(this);
        else if (pane && iid == IID_IPreviewHandler) *out = static_cast<IPreviewHandler*>(this);
        else if (pane && iid == IID_IObjectWithSite) *out = static_cast<IObjectWithSite*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Initialize(IStream* input, DWORD) override {
        if (!input) return E_INVALIDARG;
        if (stream) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        stream = input;
        stream->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetThumbnail(UINT edge, HBITMAP* bmp, WTS_ALPHATYPE* type) override {
        if (!bmp || !type) return E_POINTER;
        *bmp = nullptr;
        *type = WTSAT_ARGB;
        return render(edge, bmp);
    }
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* next) override {
        if (next) next->AddRef();
        if (site) site->Release();
        site = next;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSite(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        return site ? site->QueryInterface(iid, out) : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE SetWindow(HWND window, const RECT* area) override {
        if (!window || !area) return E_INVALIDARG;
        parent = window;
        if (child) SetParent(child, parent);
        return SetRect(area);
    }
    HRESULT STDMETHODCALLTYPE SetRect(const RECT* area) override {
        if (!area) return E_INVALIDARG;
        rect = *area;
        if (child) MoveWindow(child, rect.left, rect.top, rect.right-rect.left, rect.bottom-rect.top, TRUE);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DoPreview() override {
        if (!parent || child) return E_UNEXPECTED;
        if (!bitmap && FAILED(render(2048, &bitmap))) return E_FAIL;
        child = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_CHILD,
                                0,0,0,0,parent,nullptr,nullptr,nullptr);
        if (!child) return E_FAIL;
        if (!SetWindowSubclass(child, paint, 1, reinterpret_cast<DWORD_PTR>(this))) {
            DestroyWindow(child);
            child = nullptr;
            return E_FAIL;
        }
        SetRect(&rect);
        ShowWindow(child, SW_SHOWNOACTIVATE);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Unload() override {
        if (child) DestroyWindow(child);
        if (bitmap) DeleteObject(bitmap);
        if (stream) stream->Release();
        child = parent = nullptr;
        bitmap = nullptr;
        stream = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFocus() override {
        if (!child) return E_FAIL;
        ::SetFocus(child);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryFocus(HWND* out) override {
        if (!out) return E_POINTER;
        *out = GetFocus();
        return *out ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE TranslateAccelerator(MSG* message) override {
        IPreviewHandlerFrame* frame = nullptr;
        if (FAILED(GetSite(IID_PPV_ARGS(&frame)))) return S_FALSE;
        HRESULT hr = frame->TranslateAccelerator(message);
        frame->Release();
        return hr;
    }
};

class Factory final : public IClassFactory {
    LONG refs = 1;
    bool pane;
public:
    explicit Factory(bool isPane) : pane(isPane) { InterlockedIncrement(&objects); }
    ~Factory() { InterlockedDecrement(&objects); }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = InterlockedDecrement(&refs);
        if (!n) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IClassFactory) return E_NOINTERFACE;
        *out = static_cast<IClassFactory*>(this);
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        Handler* handler = new(std::nothrow) Handler(pane);
        if (!handler) return E_OUTOFMEMORY;
        HRESULT hr = handler->QueryInterface(iid, out);
        handler->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) InterlockedIncrement(&objects);
        else InterlockedDecrement(&objects);
        return S_OK;
    }
};

extern "C" HRESULT shell_factory(REFCLSID cls, REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (cls != thumbnail && cls != preview) return CLASS_E_CLASSNOTAVAILABLE;
    Factory* factory = new(std::nothrow) Factory(cls == preview);
    if (!factory) return E_OUTOFMEMORY;
    HRESULT hr = factory->QueryInterface(iid, out);
    factory->Release();
    return hr;
}
