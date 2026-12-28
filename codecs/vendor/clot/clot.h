#pragma once
#include <stdint.h>
#include <wchar.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { CLOT_REGION, CLOT_WINDOW, CLOT_DEMO };
enum { CLOT_NO_POINTER = 1, CLOT_ZOOM = 2, CLOT_UHD = 16, CLOT_HEVC = 32, CLOT_HIGHLIGHT = 64, CLOT_NATIVE = 128, CLOT_LIVE_AUDIO = 256 };
enum { CLOT_SYSTEM = 1, CLOT_MIC = 2 };
enum { CLOT_POLL, CLOT_READY, CLOT_PAUSED, CLOT_RESUMED };
enum { CLOT_RUN, CLOT_PAUSE, CLOT_STOP };
// Live mode returns the requested source mask in command bits 2..3.
// Failed endpoints are closed and reported in the next event's bits 8..9.
enum { CLOT_AUDIO_SHIFT = 2, CLOT_FAILED_SHIFT = 8 };
typedef struct {
    uint32_t width, height, frames, ticks;
} ClotProgress;
// Called synchronously on the recording thread. Return RUN, PAUSE or STOP.
typedef int (*ClotControl)(void *, uint32_t event, const ClotProgress *);
typedef struct {
    const wchar_t *path, *microphone;
    void *window;
    int32_t x, y, width, height;
    uint32_t source, duration_ms, fps, audio, flags;
    ClotControl control;
    void *context;
    void *tracks; // Optional borrowed file handle, interleaved system L/R and mic L/R, s16/48k.
} ClotOptions;

// Export a new MP4 using an existing video and the separate PCM tracks. The handle stays borrowed.
int32_t clot_mix(const wchar_t *video, void *tracks, const wchar_t *output, uint32_t sources);
// Blocking, one session per call. Returns a Windows HRESULT. Use an MTA worker.
int32_t clot_record(const ClotOptions *options, ClotProgress *result);
#ifdef __cplusplus
}
#endif
