// WASAPI shared mode. Align both endpoints on the video QPC clock, including
// silent intervals where the loopback endpoint sends no packets.
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <ks.h>
#include <ksmedia.h>
#include <math.h>
#define RATE 48000
#define CHUNK 1024
typedef struct {
    IAudioClient *client;
    IAudioCaptureClient *capture;
    WAVEFORMATEX *format;
    BOOL floating, running;
} Endpoint;

typedef struct {
    BOOL started;
    LONGLONG next; // Next output frame on the video timeline.
    double phase;  // Input position relative to the next packet, possibly in (-1, 0).
    double drift;  // Smoothed clock error in output frames.
    float previous[2];
} MicClock;

typedef struct {
    Endpoint source[2];
    MicClock mic;
    LONGLONG origin, written;
    float samples[RATE][2];
    BOOL both, live;
    UINT failed;
    HANDLE tracks;
    float *system; // Only allocated for separate recording, stereo at RATE.
} Mixer;

static const GUID device_class = {
    0xbcde0395, 0xe52f, 0x467c, {0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e}};
static const GUID device_enum = {
    0xa95664d2, 0x9614, 0x4f35, {0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6}};
static HRESULT named_microphone(IMMDeviceEnumerator *devices, const WCHAR *name, IMMDevice **out) {
    static const PROPERTYKEY friendly = {{0xa45c254e,0xdf1c,0x4efd,{0x80,0x20,0x67,0xd1,0x46,0xa8,0x50,0xe0}},14};
    IMMDeviceCollection *list = NULL;
    UINT count = 0;
    HRESULT hr;
    CHECK(IMMDeviceEnumerator_EnumAudioEndpoints(devices, eCapture, DEVICE_STATE_ACTIVE, &list));
    CHECK(IMMDeviceCollection_GetCount(list, &count));
    hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    for (UINT i = 0; i < count; ++i) {
        IMMDevice *device = NULL;
        IPropertyStore *store = NULL;
        PROPVARIANT value = {0};
        if (SUCCEEDED(IMMDeviceCollection_Item(list, i, &device)) &&
            SUCCEEDED(IMMDevice_OpenPropertyStore(device, STGM_READ, &store)) &&
            SUCCEEDED(IPropertyStore_GetValue(store, &friendly, &value)) &&
            value.vt == VT_LPWSTR && !wcscmp(value.pwszVal, name)) {
            *out = device;
            device = NULL;
            hr = S_OK;
        }
        PropVariantClear(&value);
        RELEASE(store);
        RELEASE(device);
        if (SUCCEEDED(hr)) break;
    }
done:
    RELEASE(list);
    return hr;
}

static HRESULT open_endpoint(Endpoint *e, BOOL mic, const WCHAR *name) {
    static const GUID client = {0x1cb9ad4c, 0xdbfa, 0x4c32, {0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2}};
    static const GUID capture = {
        0xc8adbd64, 0xe71e, 0x48a0, {0xa4, 0xde, 0x18, 0x5c, 0x39, 0x5c, 0xd3, 0x17}};
    IMMDeviceEnumerator *devices = NULL;
    IMMDevice *endpoint = NULL;
    HRESULT hr;
    CHECK(CoCreateInstance(&device_class, NULL, CLSCTX_ALL, &device_enum, (void **)&devices));
    CHECK(mic && name && *name ? named_microphone(devices, name, &endpoint) :
        IMMDeviceEnumerator_GetDefaultAudioEndpoint(devices, mic ? eCapture : eRender, eConsole, &endpoint));
    CHECK(IMMDevice_Activate(endpoint, &client, CLSCTX_ALL, NULL, (void **)&e->client));
    CHECK(IAudioClient_GetMixFormat(e->client, &e->format));
    WAVEFORMATEX *f = e->format;
    DWORD type = f->wFormatTag;
    if (type == WAVE_FORMAT_EXTENSIBLE && f->cbSize >= 22)
        type = ((WAVEFORMATEXTENSIBLE *)f)->SubFormat.Data1;
    e->floating = type == WAVE_FORMAT_IEEE_FLOAT && f->wBitsPerSample == 32;
    if ((!e->floating && !(type == WAVE_FORMAT_PCM && f->wBitsPerSample == 16)) || !f->nChannels ||
        !f->nSamplesPerSec || f->nBlockAlign < f->nChannels * (f->wBitsPerSample / 8)) {
        hr = AUDCLNT_E_UNSUPPORTED_FORMAT;
        goto done;
    }
    CHECK(IAudioClient_Initialize(e->client, AUDCLNT_SHAREMODE_SHARED, mic ? 0 : AUDCLNT_STREAMFLAGS_LOOPBACK,
                                  2000000, 0, f, NULL));
    CHECK(IAudioClient_GetService(e->client, &capture, (void **)&e->capture));
done:
    RELEASE(endpoint);
    RELEASE(devices);
    return hr;
}

static void close_endpoint(Endpoint *e) {
    if (e->running) IAudioClient_Stop(e->client);
    RELEASE(e->capture);
    RELEASE(e->client);
    CoTaskMemFree(e->format);
    *e = (Endpoint){0};
}

static void close_audio(Mixer *m) {
    if (!m) return;
    for (int i = 0; i < 2; ++i) close_endpoint(&m->source[i]);
    free(m->system);
    free(m);
}

// Run only on the recorder MTA. Releasing the client also discards queued
// WASAPI packets. The other clock and all already mixed samples stay intact.
static void set_sources(Mixer *m, UINT wanted, const WCHAR *name) {
    for (int i = 0; i < 2; ++i) {
        Endpoint *e = &m->source[i];
        BOOL on = (wanted >> i) & 1;
        if (on == e->running) continue;
        if (i) m->mic = (MicClock){0};
        if (!on) {
            close_endpoint(e);
        } else if (FAILED(open_endpoint(e, i, name)) || FAILED(IAudioClient_Start(e->client))) {
            close_endpoint(e);
            m->failed |= 1u << i;
        } else {
            e->running = TRUE;
        }
    }
    m->both = !m->tracks && m->source[0].running && m->source[1].running;
}

static HRESULT switch_audio(Mixer *m, BOOL on, LONGLONG origin) {
    if (!m) return S_OK;
    m->origin = origin;
    if (m->live) {
        if (!on) set_sources(m, 0, NULL);
        return S_OK;
    }
    m->mic = (MicClock){0};
    HRESULT hr = S_OK;
    for (int i = 0; i < 2; i++) {
        Endpoint *e = &m->source[i];
        if (!e->client) continue;
        if (on) {
            CHECK(IAudioClient_Start(e->client));
        } else {
            CHECK(IAudioClient_Stop(e->client));
            CHECK(IAudioClient_Reset(e->client));
        }
        e->running = on;
    }
done:
    return hr;
}

static float value(Endpoint *e, const BYTE *p, int channel) {
    if (e->format->nChannels == 1) channel = 0;
    return e->floating ? ((const float *)p)[channel] : ((const short *)p)[channel] / 32768.0f;
}

// Microphone packets are contiguous even when the driver's QPC timestamps jitter.
// Advance by sample count. Follow sustained clock drift by gently changing the
// interpolation step, never by leaving holes or mixing the mic over itself.
static void mix_microphone(Mixer *m, const BYTE *data, UINT n, DWORD flags, LONGLONG timestamp) {
    Endpoint *e = &m->source[1];
    MicClock *mic = &m->mic;
    UINT rate = e->format->nSamplesPerSec, stride = e->format->nBlockAlign;
    BOOL timed = timestamp > 0 && !(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR);
    LONGLONG first = timed ? ((timestamp - m->origin) * RATE + 5000000) / 10000000 : m->written;
    BOOL gap = flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY;
    if (!mic->started || gap || (timed && first > mic->next + RATE / 25)) {
        if (mic->started && first < mic->next) first = mic->next;
        *mic = (MicClock){.started = TRUE, .next = first};
    } else if (timed) {
        // Half-second smoothing, with a 1 ms dead band for timestamp noise.
        double error = (double)(first - mic->next);
        mic->drift += (error - mic->drift) * n / (0.5 * rate + n);
    }
    double correction = mic->drift - fmin(RATE / 1000, fmax(-RATE / 1000, mic->drift));
    correction = fmin(0.005, fmax(-0.005, correction / RATE));
    double step = (double)rate / RATE / (1.0 + correction);
    if (flags & AUDCLNT_BUFFERFLAGS_SILENT) data = NULL;

    // Defer interpolation across the packet boundary until both samples exist.
    double x = mic->phase;
    for (; x <= n - 1.0; x += step) {
        LONGLONG pos = mic->next++;
        if (pos < m->written || pos >= m->written + RATE) continue;
        int j = (int)floor(x);
        UINT right = j + 1 < (int)n ? (UINT)(j + 1) : n - 1;
        for (int c = 0; c < 2; c++) {
            float a = j < 0 ? mic->previous[c] : data ? value(e, data + j * stride, c) : 0;
            float b = data ? value(e, data + right * stride, c) : 0;
            m->samples[pos % RATE][c] += (a + (b - a) * (float)(x - j)) * (m->both ? 0.5f : 1.0f);
        }
    }
    mic->phase = x - n;
    for (int c = 0; c < 2; c++)
        mic->previous[c] = data ? value(e, data + (n - 1) * stride, c) : 0;
}

static void mix_loopback(Mixer *m, Endpoint *e, BYTE *data, UINT n, LONGLONG timestamp) {
    UINT rate = e->format->nSamplesPerSec, stride = e->format->nBlockAlign;
    LONGLONG first = ((timestamp - m->origin) * RATE + 5000000) / 10000000;
    UINT count = (UINT)(((UINT64)n * RATE + rate / 2) / rate);
    for (UINT i = 0; i < count; i++) {
        LONGLONG pos = first + i;
        if (pos < m->written || pos >= m->written + RATE) continue;
        double sample = (double)i * rate / RATE;
        UINT j = (UINT)sample;
        if (j >= n) break;
        const BYTE *left = data + j * stride, *right = j + 1 < n ? left + stride : left;
        for (int c = 0; c < 2; c++) {
            float a = value(e, left, c), b = value(e, right, c);
            float *frame = m->system ? m->system + (pos % RATE) * 2 : m->samples[pos % RATE];
            frame[c] += (a + (b - a) * (float)(sample - j)) * (m->both ? 0.5f : 1.0f);
        }
    }
}

static HRESULT drain_endpoint(Mixer *m, int i) {
    HRESULT hr = S_OK;
    Endpoint *e = &m->source[i];
    for (;;) {
        UINT n;
        BYTE *data;
        DWORD flags;
        UINT64 time;
        CHECK(IAudioCaptureClient_GetNextPacketSize(e->capture, &n));
        if (!n) break;
        CHECK(IAudioCaptureClient_GetBuffer(e->capture, &data, &n, &flags, NULL, &time));
        if (hr == AUDCLNT_S_BUFFER_EMPTY) break;
        if (i == 1)
            mix_microphone(m, data, n, flags, (LONGLONG)time);
        else if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && data)
            mix_loopback(m, e, data, n, (LONGLONG)time);
        CHECK(IAudioCaptureClient_ReleaseBuffer(e->capture, n));
    }
done:
    return hr;
}

static HRESULT drain_audio(Mixer *m) {
    if (!m) return S_OK;
    for (int i = 0; i < 2; ++i) {
        if (!m->source[i].running) continue;
        HRESULT hr = drain_endpoint(m, i);
        if (FAILED(hr)) {
            if (!m->live) return hr;
            close_endpoint(&m->source[i]);
            m->failed |= 1u << i;
            m->both = FALSE;
        }
    }
    return S_OK;
}

static short pcm16(float v) {
    return (short)(v >= 1 ? 32767 : v <= -1 ? -32768 : v * 32767);
}

static HRESULT write_audio(Mixer *m, Movie *movie, LONGLONG until) {
    if (!m) return S_OK;
    short pcm[CHUNK * 4];
    UINT channels = m->tracks ? 4 : 2;
    while (m->written < until) {
        UINT n = (UINT)(until - m->written > CHUNK ? CHUNK : until - m->written);
        for (UINT i = 0; i < n; i++) {
            float *sample = m->samples[(m->written + i) % RATE];
            for (int c = 0; c < 2; c++) {
                if (m->tracks) {
                    float *system = m->system + (m->written + i) % RATE * 2;
                    pcm[i * 4 + c] = pcm16(system[c]);
                    system[c] = 0;
                }
                pcm[i * channels + channels - 2 + c] = pcm16(sample[c]);
                sample[c] = 0;
            }
        }
        if (m->tracks) {
            DWORD bytes;
            if (!WriteFile(m->tracks, pcm, n * 8, &bytes, NULL) || bytes != n * 8)
                return HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
        } else {
            HRESULT hr = append_sample(movie, movie->audio, pcm, n * 4, m->written, m->written + n, RATE);
            if (FAILED(hr)) return hr;
        }
        m->written += n;
    }
    return S_OK;
}
