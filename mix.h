// Copy the compressed video samples unchanged. Only the selected audio is
// encoded, after the user has chosen the mix for the entire recording.
static HRESULT mix_until(Movie *movie, HANDLE tracks, UINT sources, LONGLONG *written, LONGLONG until) {
    short input[CHUNK][4], output[CHUNK][2];
    while (*written < until) {
        DWORD n = (DWORD)(until - *written > CHUNK ? CHUNK : until - *written), bytes;
        if (!ReadFile(tracks, input, n * 8, &bytes, NULL) || bytes != n * 8)
            return HRESULT_FROM_WIN32(ERROR_READ_FAULT);
        for (DWORD i = 0; i < n; ++i) {
            for (int c = 0; c < 2; ++c) {
                int system = input[i][c], mic = input[i][2 + c];
                output[i][c] = (short)(sources == CLOT_MIC ? mic :
                    sources == CLOT_SYSTEM ? system : (mic + system) / 2);
            }
        }
        HRESULT hr = append_sample(movie, movie->audio, output, n * 4, *written, *written + n, RATE);
        if (FAILED(hr)) return hr;
        *written += n;
    }
    return S_OK;
}

int32_t clot_mix(const WCHAR *video, void *tracks, const WCHAR *output, uint32_t sources) {
    if (!video || !*video || !output || !*output || !tracks || !sources || sources > 3) return E_INVALIDARG;
    LARGE_INTEGER size, zero = {0};
    if (!GetFileSizeEx(tracks, &size) || !size.QuadPart || size.QuadPart % 8 ||
        !SetFilePointerEx(tracks, zero, NULL, FILE_BEGIN)) return E_FAIL;
    LONGLONG frames = size.QuadPart / 8, written = 0;
    IMFSourceReader *reader = NULL;
    IMFAttributes *attrs = NULL;
    IMFMediaType *video_type_in = NULL;
    IMFSample *sample = NULL;
    Movie movie = {0};
    BOOL mf = FALSE;
    HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
    if (FAILED(hr)) return hr;
    CHECK(MFStartup(MF_VERSION, MFSTARTUP_FULL));
    mf = TRUE;
    CHECK(MFCreateSourceReaderFromURL(video, NULL, &reader));
    CHECK(IMFSourceReader_GetCurrentMediaType(reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, &video_type_in));
    CHECK(MFCreateAttributes(&attrs, 1));
    CHECK(create_mp4(&movie, output, attrs));
    CHECK(IMFSinkWriter_AddStream(movie.writer, video_type_in, &movie.stream));
    CHECK(IMFSinkWriter_SetInputMediaType(movie.writer, movie.stream, video_type_in, NULL));
    CHECK(audio_track(&movie));
    CHECK(IMFSinkWriter_BeginWriting(movie.writer));
    for (;;) {
        DWORD flags = 0;
        LONGLONG time = 0;
        CHECK(IMFSourceReader_ReadSample(reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL,
                                         &flags, &time, &sample));
        if (flags & MF_SOURCE_READERF_ERROR) { hr = E_FAIL; goto done; }
        if (sample) {
            CHECK(IMFSinkWriter_WriteSample(movie.writer, movie.stream, sample));
            RELEASE(sample);
            sample = NULL;
            LONGLONG pos = time * RATE / 10000000;
            CHECK(mix_until(&movie, tracks, sources, &written, pos < frames ? pos : frames));
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
    }
    CHECK(mix_until(&movie, tracks, sources, &written, frames));
    CHECK(IMFSinkWriter_Finalize(movie.writer));
done:
    RELEASE(sample);
    RELEASE(video_type_in);
    RELEASE(reader);
    RELEASE(movie.writer);
    RELEASE(attrs);
    if (movie.file) {
        IMFByteStream_Close(movie.file);
        RELEASE(movie.file);
        if (FAILED(hr)) DeleteFileW(output);
    }
    if (mf) MFShutdown();
    RoUninitialize();
    return hr;
}
