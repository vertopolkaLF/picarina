// Exercise the actual WASAPI mixer without opening a microphone or audio device.
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include "../codecs/vendor/clot/movie.h"
#define RELEASE(o) do { if (o) IUnknown_Release((IUnknown *)(o)); } while (0)
#include "../codecs/vendor/clot/audio.h"

static Mixer mix;
static WAVEFORMATEX mono = {.nChannels = 1, .nSamplesPerSec = RATE, .nBlockAlign = sizeof(float)};
static float packet[480];

static void reset(UINT rate) {
    memset(&mix, 0, sizeof(mix));
    mono.nSamplesPerSec = rate;
    mix.source[1].format = &mono;
    mix.source[1].floating = TRUE;
    for (int i = 0; i < 480; ++i) packet[i] = 0.25f;
    assert(switch_audio(&mix, TRUE, 10000000) == S_OK);
}

static void jitter(void) {
    reset(RATE);
    mix.both = TRUE;
    mix.source[0] = mix.source[1];
    for (int i = 0; i < 100; ++i) {
        LONGLONG time = mix.origin + i * 100000;
        // Loopback has a real silent interval. Mic timestamps wobble by 30 frames.
        if (i < 10 || i >= 20)
            mix_loopback(&mix, &mix.source[0], (BYTE *)packet, 480, time);
        mix_microphone(&mix, (BYTE *)packet, 480, 0, time + (i % 2) * 6250);
    }
    for (int i = 0; i < RATE; ++i)
        for (int c = 0; c < 2; ++c)
            assert(mix.samples[i][c] == (i >= 4800 && i < 9600 ? 0.125f : 0.25f));
}

static void silence_and_resume(void) {
    reset(RATE);
    mix_microphone(&mix, (BYTE *)packet, 480, 0, mix.origin);
    mix_microphone(&mix, NULL, 480, AUDCLNT_BUFFERFLAGS_SILENT, mix.origin + 100000);
    mix_microphone(&mix, (BYTE *)packet, 480, AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR, 0);
    mix_microphone(&mix, (BYTE *)packet, 480, AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY, mix.origin + 500000);
    for (int i = 0; i < 2880; ++i)
        assert(mix.samples[i][0] == (i / 480 == 0 || i / 480 == 2 || i / 480 == 5 ? 0.25f : 0));
    assert(switch_audio(&mix, FALSE, 0) == S_OK);
    mix.written = 3200;
    assert(switch_audio(&mix, TRUE, 20000000) == S_OK);
    mix_microphone(&mix, (BYTE *)packet, 480, 0, mix.origin + 700000);
    assert(mix.samples[3360][0] == 0.25f && mix.mic.next == 3840);
}

static void fractional_packets(void) {
    reset(44100);
    for (int i = 0; i < 100; ++i) {
        for (int j = 0; j < 137; ++j) packet[j] = (i * 137 + j) / 16384.0f;
        mix_microphone(&mix, (BYTE *)packet, 137, 0, mix.origin + 137LL * i * 10000000 / 44100);
    }
    for (int i = 0; i < 14910; ++i)
        assert(fabs(mix.samples[i][0] - i * 44100.0 / RATE / 16384) < 1e-6);
}

static void clock_drift(int ppm) {
    reset(RATE);
    for (int i = 0; i < 6000; ++i) {
        LONGLONG time = i * (100000LL + ppm / 10);
        mix_microphone(&mix, (BYTE *)packet, 480, 0, mix.origin + time);
        assert(llabs(mix.mic.next - 480 - time * RATE / 10000000) < RATE / 200);
        while (mix.written < mix.mic.next) {
            float *frame = mix.samples[mix.written++ % RATE];
            assert(frame[0] == 0.25f && frame[1] == 0.25f);
            frame[0] = frame[1] = 0;
        }
    }
}

static int stops, releases;
static HRESULT STDMETHODCALLTYPE stop_client(IAudioClient *client) {
    (void)client;
    ++stops;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE release_client(IAudioClient *client) {
    (void)client;
    ++releases;
    return 0;
}

static void source_switches(void) {
    IAudioClientVtbl methods = {.Stop = stop_client, .Release = release_client};
    IAudioClient client = {&methods};
    memset(&mix, 0, sizeof(mix));
    mix.live = TRUE;
    mix.mic.started = TRUE;
    mix.written = 300;
    mix.source[0] = mix.source[1] = (Endpoint){.client = &client, .running = TRUE};
    set_sources(&mix, 3, NULL);
    assert(mix.both && stops == 0);
    set_sources(&mix, 1, NULL);
    assert(!mix.both && !mix.mic.started && mix.source[0].running && !mix.source[1].client);
    assert(stops == 1 && releases == 1 && mix.written == 300);
    set_sources(&mix, 1, NULL);
    assert(stops == 1 && releases == 1);
    assert(switch_audio(&mix, FALSE, 0) == S_OK);
    assert(stops == 2 && releases == 2 && !mix.source[0].client);
    assert(switch_audio(&mix, TRUE, 20000000) == S_OK);
    assert(mix.written == 300 && mix.origin == 20000000);
}

static void separate_audio(void) {
    reset(RATE);
    WCHAR path[MAX_PATH], name[MAX_PATH];
    assert(GetTempPathW(MAX_PATH, path) && GetTempFileNameW(path, L"pcm", 0, name));
    mix.tracks = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                             FILE_FLAG_DELETE_ON_CLOSE, NULL);
    assert(mix.tracks != INVALID_HANDLE_VALUE);
    mix.system = calloc(RATE * 2, sizeof(float));
    assert(mix.system);
    mix.source[0] = mix.source[1];
    mix_loopback(&mix, &mix.source[0], (BYTE *)packet, 480, mix.origin);
    for (int i = 0; i < 480; ++i) packet[i] = -0.5f;
    mix_microphone(&mix, (BYTE *)packet, 480, 0, mix.origin + 50000);
    assert(write_audio(&mix, NULL, 960) == S_OK);
    short data[960][4];
    DWORD read = 0;
    assert(SetFilePointer(mix.tracks, 0, NULL, FILE_BEGIN) == 0);
    assert(ReadFile(mix.tracks, data, sizeof(data), &read, NULL) && read == sizeof(data));
    for (int i = 0; i < 960; ++i) {
        assert(data[i][0] == data[i][1] && data[i][0] == (i < 480 ? 8191 : 0));
        assert(data[i][2] == data[i][3] && data[i][2] == (i >= 240 && i < 720 ? -16383 : 0));
        assert(!mix.system[2 * i] && !mix.samples[i][0]);
    }
    free(mix.system);
    CloseHandle(mix.tracks);
    assert(GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES);
}

int main(void) {
    source_switches();
    separate_audio();
    jitter();
    silence_and_resume();
    fractional_packets();
    clock_drift(1000);
    clock_drift(-1000);
    puts("Recorder audio tests passed");
    return 0;
}
