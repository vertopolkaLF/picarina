#pragma once

// Backends share the same pinned HLSL. DXBC is built once by the SDK's FXC.
// No runtime compiler, deferred contexts or per-window pipeline objects.
typedef enum {
    UI11_QUAD, UI11_TRI, UI11_GLYPH, UI11_STROKE, UI11_IMAGE, UI11_VIBRANCY,
#ifdef UI11_CUSTOM_HOST
    UI11_HOST_PROGRAMS
#endif
    UI11_PROGRAMS
} UiProgram;

typedef struct {
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
} UiShaders;

typedef struct UiWinShared {
    IDXGIFactory6 *factory;
    ID3D11Device *device;
    ID3D11DeviceContext *ctx;
    ID3D11DeviceContext4 *ctx4;
    ID3D11Device5 *device5;
    ID3D11Multithread *guard;       // Share one context across window owners.
    UiShaders shaders[UI11_PROGRAMS];
    ID3D11RasterizerState *raster;
    ID3D11BlendState *blend[2];     // premultiplied and vibrancy hole-punch
    ID3D11SamplerState *sampler[2]; // point atlas, bilinear image
    ID3D11Buffer *cb[2];            // b0 frame and b1 batch
    uint32_t ref_count;
    uint64_t generation;
    bool is_warp;
} UiWinShared;

static SRWLOCK g_dev_lock = SRWLOCK_INIT;
static UiWinShared *g_current[2];
static uint64_t g_next_gen[2] = {1, 1};

static void shared_destroy(UiWinShared *s) {
    if (!s) return;
    if (s->ctx) ID3D11DeviceContext_ClearState(s->ctx);
    for (unsigned i = 0; i < UI11_PROGRAMS; ++i) {
        COM_RELEASE(s->shaders[i].vs);
        COM_RELEASE(s->shaders[i].ps);
    }
    for (unsigned i = 0; i < 2; ++i) {
        COM_RELEASE(s->blend[i]);
        COM_RELEASE(s->sampler[i]);
        COM_RELEASE(s->cb[i]);
    }
    COM_RELEASE(s->raster);
    COM_RELEASE(s->guard);
    COM_RELEASE(s->ctx4);
    COM_RELEASE(s->ctx);
    COM_RELEASE(s->device5);
    COM_RELEASE(s->device);
    COM_RELEASE(s->factory);
    free(s);
}

static bool create_pipeline(UiWinShared *s) {
    ID3D11Device *dev = s->device;
    static const struct { const uint8_t *vs, *ps; size_t vs_size, ps_size; } code[] = {
#define UI_PROGRAM(v, p) {ui_dxbc_##v##_vs, ui_dxbc_##p##_fs, sizeof(ui_dxbc_##v##_vs), sizeof(ui_dxbc_##p##_fs)}
        UI_PROGRAM(quad, quad), UI_PROGRAM(tri, tri), UI_PROGRAM(glyph, glyph),
        UI_PROGRAM(stroke, stroke), UI_PROGRAM(image, image), UI_PROGRAM(quad, vibrancy),
#ifdef UI11_CUSTOM_HOST
        UI11_HOST_SHADERS
#endif
#undef UI_PROGRAM
    };
    _Static_assert(ARRAYSIZE(code) == UI11_PROGRAMS, "Missing UI shader");
    for (unsigned i = 0; i < UI11_PROGRAMS; ++i) {
        if (FAILED(ID3D11Device_CreateVertexShader(dev, code[i].vs, code[i].vs_size, NULL, &s->shaders[i].vs)) ||
            FAILED(ID3D11Device_CreatePixelShader(dev, code[i].ps, code[i].ps_size, NULL, &s->shaders[i].ps)))
            return false;
    }
    D3D11_RASTERIZER_DESC raster = { .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .ScissorEnable = TRUE };
    if (FAILED(ID3D11Device_CreateRasterizerState(dev, &raster, &s->raster))) return false;
    D3D11_BUFFER_DESC cb = { .ByteWidth = 16, .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .Usage = D3D11_USAGE_DYNAMIC, .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE };
    for (unsigned i = 0; i < 2; ++i) {
        D3D11_BLEND src = i ? D3D11_BLEND_ZERO : D3D11_BLEND_ONE;
        D3D11_BLEND_DESC blend = { .RenderTarget[0] = {
            .BlendEnable = TRUE, .SrcBlend = src, .DestBlend = D3D11_BLEND_INV_SRC_ALPHA,
            .BlendOp = D3D11_BLEND_OP_ADD, .SrcBlendAlpha = src, .DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA,
            .BlendOpAlpha = D3D11_BLEND_OP_ADD, .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL
        } };
        D3D11_SAMPLER_DESC sampler = {
            .Filter = i ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT,
            .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
            .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP, .MaxAnisotropy = 1,
            .ComparisonFunc = D3D11_COMPARISON_NEVER, .MaxLOD = D3D11_FLOAT32_MAX
        };
        if (FAILED(ID3D11Device_CreateBlendState(dev, &blend, &s->blend[i])) ||
            FAILED(ID3D11Device_CreateSamplerState(dev, &sampler, &s->sampler[i])) ||
            FAILED(ID3D11Device_CreateBuffer(dev, &cb, NULL, &s->cb[i]))) return false;
    }
    // These never depend on a window. Resource bindings and viewport do.
    ID3D11DeviceContext_RSSetState(s->ctx, s->raster);
    ID3D11DeviceContext_IASetPrimitiveTopology(s->ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetConstantBuffers(s->ctx, 0, 2, s->cb);
    ID3D11DeviceContext_PSSetConstantBuffers(s->ctx, 0, 2, s->cb);
    ID3D11DeviceContext_PSSetSamplers(s->ctx, 0, 2, s->sampler);
    return true;
}

static bool env_is_one(const char *name) {
    char buf[8];
    DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    return n == 1 && buf[0] == '1';
}

static bool debug_requested(void) {
    return env_is_one("BLOOD_UI_D3D11_DEBUG") || env_is_one("BLOOD_UI_D3D12_DEBUG");
}

// WARP selected by D3D11CreateDevice may use a different DXGI factory.
// Obtain its own parent before using that device for DXGI presentation.
static bool use_device_factory(UiWinShared *s) {
    IDXGIDevice *device = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIFactory6 *factory = NULL;
    bool ok = SUCCEEDED(ID3D11Device_QueryInterface(s->device, &IID_IDXGIDevice, (void **)&device)) &&
              SUCCEEDED(IDXGIDevice_GetAdapter(device, &adapter)) &&
              SUCCEEDED(IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory6, (void **)&factory));
    COM_RELEASE(adapter);
    COM_RELEASE(device);
    if (!ok) return false;
    COM_RELEASE(s->factory);
    s->factory = factory;
    return true;
}

static bool create_device(UiWinShared *s, IDXGIAdapter *adapter) {
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    // Keep small hardware batches on the submitting context. A software
    // rasterizer needs worker threads to shade different tiles in parallel.
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#if defined(UI_WIN_TEST) && defined(UI11_SERIAL_WARP_SMOKE)
    // The upstream smoke test compares whole-process handle counts. Use
    // a fixed worker count only in that test binary. The production WARP
    // path is separately exercised by the parallel lifetime regressions.
    flags |= D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;
#else
    if (adapter) flags |= D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;
#endif
    if (debug_requested())
        flags |= D3D11_CREATE_DEVICE_DEBUG;
    D3D_DRIVER_TYPE driver = adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_WARP;
    HRESULT hr = D3D11CreateDevice(adapter, driver, NULL, flags, &level, 1, D3D11_SDK_VERSION,
                                   &s->device, NULL, &s->ctx);
    if (hr == DXGI_ERROR_SDK_COMPONENT_MISSING && (flags & D3D11_CREATE_DEVICE_DEBUG)) {
        fprintf(stderr, "Blood UI: D3D11 debug layer unavailable\n");
        hr = D3D11CreateDevice(adapter, driver, NULL, flags & ~D3D11_CREATE_DEVICE_DEBUG, &level, 1,
                               D3D11_SDK_VERSION, &s->device, NULL, &s->ctx);
    }
    if (FAILED(hr)) return false;
    s->is_warp = !adapter;
    ID3D11Device_QueryInterface(s->device, &IID_ID3D11Device5, (void **)&s->device5);
    ID3D11DeviceContext_QueryInterface(s->ctx, &IID_ID3D11DeviceContext4, (void **)&s->ctx4);
    return true;
}

static UiWinShared *shared_create_new(bool prefer_warp, uint64_t generation) {
    UiWinShared *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->generation = generation;
    s->ref_count = 1;
    UINT debug = debug_requested() ? DXGI_CREATE_FACTORY_DEBUG : 0;
    if (FAILED(CreateDXGIFactory2(debug, &IID_IDXGIFactory6, (void **)&s->factory)) &&
        (!debug || FAILED(CreateDXGIFactory2(0, &IID_IDXGIFactory6, (void **)&s->factory)))) goto fail;
    if (!prefer_warp && !env_is_one("BLOOD_UI_FORCE_WARP")) {
        for (UINT n = 0; !s->device; ++n) {
            IDXGIAdapter1 *adapter = NULL;
            if (FAILED(IDXGIFactory6_EnumAdapterByGpuPreference(s->factory, n, DXGI_GPU_PREFERENCE_MINIMUM_POWER,
                          &IID_IDXGIAdapter1, (void **)&adapter))) break;
            DXGI_ADAPTER_DESC1 desc;
            if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
                !(desc.VendorId == 0x1414 && desc.DeviceId == 0x008c))
                create_device(s, (IDXGIAdapter *)adapter);
            COM_RELEASE(adapter);
        }
    }
    if (!s->device && !create_device(s, NULL)) goto fail;
    if (s->is_warp && !use_device_factory(s)) goto fail;
    // DXGI may access the immediate context in addition to our own calls.
    // Protect single calls in the runtime and explicitly group only the draw batch.
    if (FAILED(ID3D11DeviceContext_QueryInterface(s->ctx, &IID_ID3D11Multithread, (void **)&s->guard))) goto fail;
    ID3D11Multithread_SetMultithreadProtected(s->guard, TRUE);
    if (!create_pipeline(s)) goto fail;
    return s;
fail:
    shared_destroy(s);
    return NULL;
}

#include "ui_ownership.inc"
