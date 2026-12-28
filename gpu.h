// Windows Graphics Capture BGRA -> D3D11 video processor -> Media Foundation NV12.
// All source pixels stay on the device. The allocator owns the reuse fence: it
// recycles a surface only after the writer and our last-picture cache let go.
#include <d3d11_4.h>
#include <mftransform.h>

typedef struct {
    ID3D11Device *device;
    IMFDXGIDeviceManager *manager;
    IMFVideoSampleAllocatorEx *pool;
    ID3D11VideoDevice *video;
    ID3D11VideoContext *context;
    ID3D11VideoProcessorEnumerator *formats;
    ID3D11VideoProcessor *processor;
    IMFSample *last;
    LONGLONG sent;
    UINT width, height;
} GpuPipe;

static void gpu_reset_source(GpuPipe *p) {
    RELEASE(p->last);
    RELEASE(p->processor);
    RELEASE(p->formats);
    p->last = NULL;
    p->processor = NULL;
    p->formats = NULL;
    p->sent = 0;
}

static void gpu_close(GpuPipe *p) {
    gpu_reset_source(p);
    RELEASE(p->pool);
    RELEASE(p->manager);
    RELEASE(p->context);
    RELEASE(p->video);
    RELEASE(p->device);
    *p = (GpuPipe){0};
}

static HRESULT gpu_device(GpuPipe *p, ID3D11Device *shared) {
    HRESULT hr;
    UINT token;
    ID3D11DeviceContext *dc = NULL;
    ID3D11Multithread *mt = NULL;
    if (shared) {
        ID3D11Device_AddRef(shared);
        p->device = shared;
        ID3D11Device_GetImmediateContext(shared, &dc);
    } else {
        CHECK(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                                D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                NULL, 0, D3D11_SDK_VERSION, &p->device, NULL, &dc));
    }
    CHECK(ID3D11DeviceContext_QueryInterface(dc, &IID_ID3D11Multithread, (void **)&mt));
    ID3D11Multithread_SetMultithreadProtected(mt, TRUE);
    CHECK(ID3D11Device_QueryInterface(p->device, &IID_ID3D11VideoDevice, (void **)&p->video));
    CHECK(ID3D11DeviceContext_QueryInterface(dc, &IID_ID3D11VideoContext, (void **)&p->context));
    CHECK(MFCreateDXGIDeviceManager(&token, &p->manager));
    CHECK(IMFDXGIDeviceManager_ResetDevice(p->manager, (IUnknown *)p->device, token));
done:
    RELEASE(mt);
    RELEASE(dc);
    return hr;
}

static HRESULT gpu_pool(GpuPipe *p, Movie *m) {
    HRESULT hr;
    IMFMediaType *type = NULL;
    IMFAttributes *attrs = NULL;
    m->manager = p->manager;
    p->width = m->width;
    p->height = m->height;
    CHECK(video_type(m, &type, FALSE));
    CHECK(MFCreateVideoSampleAllocatorEx(&IID_IMFVideoSampleAllocatorEx, (void **)&p->pool));
    CHECK(IMFVideoSampleAllocatorEx_SetDirectXManager(p->pool, (IUnknown *)p->manager));
    CHECK(MFCreateAttributes(&attrs, 2));
    CHECK(IMFAttributes_SetUINT32(attrs, &MF_SA_D3D11_BINDFLAGS, D3D11_BIND_RENDER_TARGET));
    CHECK(IMFAttributes_SetUINT32(attrs, &MF_SA_D3D11_USAGE, D3D11_USAGE_DEFAULT));
    CHECK(IMFVideoSampleAllocatorEx_InitializeSampleAllocatorEx(p->pool, 3, 12, attrs, type));
done:
    RELEASE(attrs);
    RELEASE(type);
    return hr;
}

static HRESULT gpu_scale(GpuPipe *p, WindowSource *s, UINT fps) {
    gpu_reset_source(p);
    HRESULT hr;
    UINT w = s->size.Width, h = s->size.Height;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc = {
        .InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE,
        .InputFrameRate = {fps, 1}, .InputWidth = w, .InputHeight = h,
        .OutputFrameRate = {fps, 1}, .OutputWidth = p->width, .OutputHeight = p->height,
        .Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL
    };
    CHECK(ID3D11VideoDevice_CreateVideoProcessorEnumerator(p->video, &desc, &p->formats));
    CHECK(ID3D11VideoDevice_CreateVideoProcessor(p->video, p->formats, 0, &p->processor));
    ID3D11VideoContext *vc = p->context;
    ID3D11VideoProcessor *vp = p->processor;
    ID3D11VideoContext_VideoProcessorSetStreamAutoProcessingMode(vc, vp, 0, FALSE);
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE rgb = {0}, yuv = {.YCbCr_Matrix = 1, .Nominal_Range = 1};
    ID3D11VideoContext_VideoProcessorSetStreamColorSpace(vc, vp, 0, &rgb);
    ID3D11VideoContext_VideoProcessorSetOutputColorSpace(vc, vp, &yuv);
    D3D11_VIDEO_COLOR black = {.YCbCr = {16.0f/255, 0.5f, 0.5f, 1.0f}};
    ID3D11VideoContext_VideoProcessorSetOutputBackgroundColor(vc, vp, TRUE, &black);
    RECT src = {0, 0, (LONG)w, (LONG)h};
    UINT dw = p->width, dh = MulDiv(dw, h, w);
    if (dh > p->height) {
        dh = p->height;
        dw = MulDiv(dh, w, h);
    }
    if (p->width - dw <= 2) dw = p->width;
    if (p->height - dh <= 2) dh = p->height;
    LONG x = ((p->width - dw) / 2) & ~1u, y = ((p->height - dh) / 2) & ~1u;
    RECT dst = {x, y, x + (LONG)dw, y + (LONG)dh};
    ID3D11VideoContext_VideoProcessorSetStreamSourceRect(vc, vp, 0, TRUE, &src);
    ID3D11VideoContext_VideoProcessorSetStreamDestRect(vc, vp, 0, TRUE, &dst);
done:
    return hr;
}

static HRESULT gpu_texture(IMFSample *sample, ID3D11Texture2D **out) {
    HRESULT hr;
    IMFMediaBuffer *buffer = NULL;
    IMFDXGIBuffer *dx = NULL;
    CHECK(IMFSample_GetBufferByIndex(sample, 0, &buffer));
    CHECK(IMFMediaBuffer_QueryInterface(buffer, &IID_IMFDXGIBuffer, (void **)&dx));
    CHECK(IMFDXGIBuffer_GetResource(dx, &IID_ID3D11Texture2D, (void **)out));
done:
    RELEASE(dx);
    RELEASE(buffer);
    return hr;
}

// An idle source needs only occasional samples for seeking. Copy the last NV12
// image on the GPU into a fresh sample without editing an in-flight timestamp.
static HRESULT gpu_picture(GpuPipe *p, WindowSource *s, LONGLONG at, IMFSample **out) {
    HRESULT hr;
    WC(IDirect3D11CaptureFrame) *frame = NULL;
    ID3D11Texture2D *input = NULL, *output = NULL;
    ID3D11VideoProcessorInputView *in = NULL;
    ID3D11VideoProcessorOutputView *target = NULL;
    IMFMediaBuffer *buffer = NULL;
    IMFSample *sample = NULL;
    *out = NULL;
    hr = next_texture(s, &frame, &input);
    if (FAILED(hr)) return hr;
    if (!input && (!p->last || at - p->sent < 5000000)) return S_FALSE;
    CHECK(IMFVideoSampleAllocatorEx_AllocateSample(p->pool, &sample));
    CHECK(gpu_texture(sample, &output));
    if (input) {
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv = {.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D};
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov = {.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D};
        CHECK(ID3D11VideoDevice_CreateVideoProcessorInputView(p->video, (ID3D11Resource *)input,
                                                              p->formats, &iv, &in));
        CHECK(ID3D11VideoDevice_CreateVideoProcessorOutputView(p->video, (ID3D11Resource *)output,
                                                               p->formats, &ov, &target));
        D3D11_VIDEO_PROCESSOR_STREAM stream = {.Enable = TRUE, .pInputSurface = in};
        CHECK(ID3D11VideoContext_VideoProcessorBlt(p->context, p->processor, target, 0, 1, &stream));
    } else {
        CHECK(gpu_texture(p->last, &input));
        ID3D11DeviceContext_CopyResource(s->context, (ID3D11Resource *)output, (ID3D11Resource *)input);
    }
    CHECK(IMFSample_GetBufferByIndex(sample, 0, &buffer));
    CHECK(IMFMediaBuffer_SetCurrentLength(buffer, p->width * p->height * 3 / 2));
    CHECK(IMFSample_SetSampleTime(sample, at));
    *out = sample;
    sample = NULL;
done:
    RELEASE(buffer);
    RELEASE(sample);
    RELEASE(in);
    RELEASE(target);
    RELEASE(input);
    RELEASE(output);
    close_capture_object((IUnknown *)frame);
    return hr;
}

static void gpu_remember(GpuPipe *p, IMFSample *sample, LONGLONG at) {
    RELEASE(p->last);
    p->last = sample;
    p->sent = at;
}

static HRESULT gpu_submit(Movie *m, IMFSample *sample, LONGLONG duration) {
    HRESULT hr;
    CHECK(IMFSample_SetSampleDuration(sample, duration));
    CHECK(IMFSinkWriter_WriteSample(m->writer, m->stream, sample));
done:
    return hr;
}
