# Clot recording engine

Compile clot.c as C17 with the Windows SDK, WIN32_LEAN_AND_MEAN, NOMINMAX,
UNICODE, _UNICODE and COBJMACROS. Link user32, gdi32, ole32, mfplat,
mfreadwrite, mfuuid, runtimeobject, d3d11, dxguid, dwmapi and uuid.

Include clot.h and call clot_record on an MTA worker. Zero-initialize
ClotOptions, supply a new absolute MP4 path, 1-60 fps and either a physical
pixel rectangle, a valid HWND with CLOT_WINDOW, or CLOT_DEMO.
Window capture uses WGC exclusively. UTF-16 strings are borrowed for the
call. Use CLOT_SYSTEM and/or CLOT_MIC for sound. An empty microphone
selects the default input. A missing named endpoint fails a fixed-source session.
CLOT_NATIVE keeps even source dimensions. Otherwise the image fits 1080p
or 2160p (CLOT_UHD) without upscaling.

The optional synchronous callback returns the desired state on every poll.
Keep returning CLOT_PAUSE until resume. CLOT_STOP finalizes one file.
Progress time is ticks / fps, excluding pauses. duration_ms zero means
unlimited. S_OK means saved, S_FALSE means no frames, failures are HRESULTs.
The caller owns cancellation policy and can discard a finalized file.

Rebuild hosts with the current clot.h. ClotOptions now ends with a tracks
handle. Fixed-source callers can leave it null. The existing fields and
callback keep their original offsets. Only live mode reads tracks.

With CLOT_LIVE_AUDIO, provide a callback and return the source mask shifted by CLOT_AUDIO_SHIFT
alongside the command. An empty mask releases both endpoints. Endpoint errors
are reported in the following event at CLOT_FAILED_SHIFT. Clear those bits in
the requested mask until the user retries. A null tracks handle writes one
AAC stream with silence for muted intervals. Passing a writable, seekable
tracks handle instead writes synchronized stereo pairs to that file and a
video-only MP4. Keep the handle open and pass it to clot_mix with a new MP4
path and the final source mask. For silent export use the original video.
Use a new, empty, synchronous read/write file with exclusive sharing and
FILE_FLAG_DELETE_ON_CLOSE so the temporary sound disappears on close.
Each frame holds signed 16-bit system L/R and microphone L/R at 48 kHz.
clot_mix rewinds the file, copies video without re-encoding and writes AAC.
It refuses to overwrite the output and never closes the caller's handle.

Window capture and single full monitors use D3D11 video processing when
available. The Windows SDK must include d3d11_4.h.
Progress.ticks is the active timeline. Progress.frames is
the number of produced pictures, including the picture pending its final
duration. The difference can include intentionally skipped idle ticks.
The fallback keeps capture restricted to the original source.

## Updating an embedded copy

This directory is maintained in clot-win. Keep host code outside it.
Run the vendored sync.py with no arguments to compare the local files
and committed directory with the last squashed Git subtree import.
Use --update PATH_TO_CLOT_WIN --ref TAG_OR_COMMIT to bring in a revision
from a local Clot checkout. The host working tree must be clean.
