# Clot recording engine

Compile clot.c as C17 with the Windows SDK, WIN32_LEAN_AND_MEAN, NOMINMAX,
UNICODE, _UNICODE and COBJMACROS. Link user32, gdi32, ole32, mfplat,
mfreadwrite, mfuuid, runtimeobject, d3d11, dxguid, dwmapi and uuid.

Include clot.h and call clot_record on an MTA worker. Zero-initialize
ClotOptions, supply a new absolute MP4 path, 1-60 fps and either a physical
pixel rectangle, a valid HWND with CLOT_WINDOW, or CLOT_DEMO.
Window capture uses WGC exclusively. UTF-16 strings are borrowed for the
call. Use CLOT_SYSTEM and/or CLOT_MIC for sound. An empty microphone
selects the default input. A missing named endpoint fails the session.
CLOT_NATIVE keeps even source dimensions. Otherwise the image fits 1080p
or 2160p (CLOT_UHD) without upscaling.

The optional synchronous callback returns the desired state on every poll.
Keep returning CLOT_PAUSE until resume. CLOT_STOP finalizes one file.
Progress time is ticks / fps, excluding pauses. duration_ms zero means
unlimited. S_OK means saved, S_FALSE means no frames, failures are HRESULTs.
The caller owns cancellation policy and can discard a finalized file.

Window capture and single full monitors use D3D11 video processing when
available. The Windows SDK must include d3d11_4.h. No option or callback
layout changed. Progress.ticks is the active timeline. Progress.frames is
the number of produced pictures, including the picture pending its final
duration. The difference can include intentionally skipped idle ticks.
The fallback keeps capture restricted to the original source.
