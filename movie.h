// The D3D11 path submits NV12 surfaces. CPU sources submit packed BGRA.
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

typedef struct {
    IMFByteStream *file;
    IMFSinkWriter *writer;
    IMFDXGIDeviceManager *manager; // borrowed from GpuPipe when using DXGI samples
    DWORD stream, audio;
    BOOL sound, hevc;
    UINT32 width, height, fps;
} Movie;

#define CHECK(call)                                                                                          \
    do {                                                                                                     \
        hr = (call);                                                                                         \
        if (FAILED(hr)) {                                                                                    \
            goto done;                                                                                       \
        }                                                                                                    \
    } while (0)

static UINT64 pair(UINT32 a, UINT32 b) { return ((UINT64)a << 32) | b; }

static HRESULT video_type(Movie *m, IMFMediaType **out, BOOL encoded) {
    HRESULT hr;
    CHECK(MFCreateMediaType(out));
    IMFMediaType *t = *out;
    CHECK(IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Video));
    CHECK(IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE,
                               encoded ? (m->hevc ? &MFVideoFormat_HEVC : &MFVideoFormat_H264)
                                       : (m->manager ? &MFVideoFormat_NV12 : &MFVideoFormat_RGB32)));
    CHECK(IMFMediaType_SetUINT32(t, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    CHECK(IMFMediaType_SetUINT64(t, &MF_MT_FRAME_SIZE, pair(m->width, m->height)));
    CHECK(IMFMediaType_SetUINT64(t, &MF_MT_FRAME_RATE, pair(m->fps, 1)));
    CHECK(IMFMediaType_SetUINT64(t, &MF_MT_PIXEL_ASPECT_RATIO, pair(1, 1)));
    if (m->manager) {
        CHECK(IMFMediaType_SetUINT32(t, &MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709));
        CHECK(IMFMediaType_SetUINT32(t, &MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709));
        CHECK(IMFMediaType_SetUINT32(t, &MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709));
        CHECK(IMFMediaType_SetUINT32(t, &MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235));
    }
    if (encoded) {
        CHECK(IMFMediaType_SetUINT32(t, &MF_MT_AVG_BITRATE,
                                     (m->fps < 24 ? 24 : m->fps) * (m->width > 1920 ? 650000 : 250000)));
    } else if (!m->manager) {
        CHECK(IMFMediaType_SetUINT32(t, &MF_MT_DEFAULT_STRIDE, m->width * 4));
    }
done:
    return hr;
}

static HRESULT audio_track(Movie *m) {
    HRESULT hr;
    IMFMediaType *t = NULL;
    for (int output = 1; output >= 0; output--) {
        CHECK(MFCreateMediaType(&t));
        CHECK(IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio));
        CHECK(IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, output ? &MFAudioFormat_AAC : &MFAudioFormat_PCM));
        CHECK(IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_NUM_CHANNELS, 2));
        CHECK(IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000));
        CHECK(IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16));
        CHECK(IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, output ? 20000 : 192000));
        if (output) {
            CHECK(IMFSinkWriter_AddStream(m->writer, t, &m->audio));
        } else {
            CHECK(IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_BLOCK_ALIGNMENT, 4));
            CHECK(IMFSinkWriter_SetInputMediaType(m->writer, m->audio, t, NULL));
        }
        IMFMediaType_Release(t);
        t = NULL;
    }
done:
    if (t) IMFMediaType_Release(t);
    return hr;
}

// Create exclusively for both recording and remuxing. A failed open must never
// truncate an existing output (including the source video).
static HRESULT create_mp4(Movie *m, const WCHAR *path, IMFAttributes *attrs) {
    HRESULT hr;
    CHECK(IMFAttributes_SetGUID(attrs, &MF_TRANSCODE_CONTAINERTYPE, &MFTranscodeContainerType_MPEG4));
    CHECK(MFCreateFile(MF_ACCESSMODE_WRITE, MF_OPENMODE_FAIL_IF_EXIST, MF_FILEFLAGS_NONE, path, &m->file));
    CHECK(MFCreateSinkWriterFromURL(NULL, m->file, attrs, &m->writer));
done:
    return hr;
}

static HRESULT begin_movie(Movie *m, const WCHAR *path) {
    HRESULT hr;
    IMFAttributes *attrs = NULL;
    IMFMediaType *input = NULL, *output = NULL;
    CHECK(MFCreateAttributes(&attrs, 2));
    CHECK(IMFAttributes_SetUINT32(attrs, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE));
    if (m->manager) {
        CHECK(IMFAttributes_SetUnknown(attrs, &MF_SINK_WRITER_D3D_MANAGER, (IUnknown *)m->manager));
        CHECK(IMFAttributes_SetUINT32(attrs, &MF_LOW_LATENCY, TRUE));
    }
    CHECK(create_mp4(m, path, attrs));
    CHECK(video_type(m, &output, TRUE));
    CHECK(IMFSinkWriter_AddStream(m->writer, output, &m->stream));
    if (m->sound) CHECK(audio_track(m));
    CHECK(video_type(m, &input, FALSE));
    CHECK(IMFSinkWriter_SetInputMediaType(m->writer, m->stream, input, NULL));
    CHECK(IMFSinkWriter_BeginWriting(m->writer));
done:
    if (input) IMFMediaType_Release(input);
    if (output) IMFMediaType_Release(output);
    if (attrs) IMFAttributes_Release(attrs);
    return hr;
}

static HRESULT append_sample(Movie *m, DWORD stream, const void *pixels, DWORD bytes, LONGLONG tick,
                             LONGLONG next, UINT rate) {
    HRESULT hr;
    IMFSample *sample = NULL;
    IMFMediaBuffer *buffer = NULL;
    BYTE *dst = NULL;
    LONGLONG start = tick * 10000000LL / rate;
    CHECK(MFCreateMemoryBuffer(bytes, &buffer));
    CHECK(IMFMediaBuffer_Lock(buffer, &dst, NULL, NULL));
    memcpy(dst, pixels, bytes);
    CHECK(IMFMediaBuffer_Unlock(buffer));
    CHECK(IMFMediaBuffer_SetCurrentLength(buffer, bytes));
    CHECK(MFCreateSample(&sample));
    CHECK(IMFSample_AddBuffer(sample, buffer));
    CHECK(IMFSample_SetSampleTime(sample, start));
    CHECK(IMFSample_SetSampleDuration(sample, next * 10000000LL / rate - start));
    CHECK(IMFSinkWriter_WriteSample(m->writer, stream, sample));
done:
    if (sample) IMFSample_Release(sample);
    if (buffer) IMFMediaBuffer_Release(buffer);
    return hr;
}
