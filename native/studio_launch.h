#pragma once
#include <stdio.h>

// No shared clipboard or disk handoff. Inherit only this unnamed read-only
// section, even when the launching process has other inheritable handles.
static bool studio_launch(const wchar_t *args, HANDLE section) {
    wchar_t exe[4096];
    DWORD n = GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
    if (!n || n >= ARRAYSIZE(exe) || !wcsrchr(exe, L'\\')) return false;
    // A short-lived worker of the same native binary isolates heavy tool jobs.
    size_t len = wcslen(exe) + wcslen(args) + 24;
    if (len > 32767) return false;
    wchar_t *cmd = calloc(len, sizeof(wchar_t));
    if (!cmd) return false;
    swprintf(cmd, len, L"\"%ls\" --native-tool %ls", exe, args);
    STARTUPINFOEXW si = {0};
    si.StartupInfo.cb = section ? sizeof(si) : sizeof(STARTUPINFOW);
    if (section) si.StartupInfo.dwFlags = STARTF_FORCEOFFFEEDBACK;
    SIZE_T bytes = 0;
    bool ready = !section, allocated = false;
    if (section) {
        InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
        si.lpAttributeList = malloc(bytes);
        allocated = si.lpAttributeList && InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &bytes);
        ready = allocated && UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                                        &section, sizeof(section), NULL, NULL);
    }
    PROCESS_INFORMATION pi = {0};
    bool ok = ready && CreateProcessW(exe, cmd, NULL, NULL, section != NULL,
        section ? EXTENDED_STARTUPINFO_PRESENT : 0, NULL, NULL, &si.StartupInfo, &pi);
    if (allocated) DeleteProcThreadAttributeList(si.lpAttributeList);
    free(si.lpAttributeList);
    free(cmd);
    if (ok) {
        AllowSetForegroundWindow(pi.dwProcessId);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return ok;
}

typedef void (*StudioFrameWriter)(const void *context, BYTE *dst);

static bool studio_frame_with(const wchar_t *action, const void *pixels, int stride,
                              int x, int y, int w, int h, bool opaque, StudioFrameWriter writer) {
    if (!pixels || w <= 0 || h <= 0 || w > stride || (uint64_t)w*h > PP_MAX_CLIP_BYTES/4) return false;
    size_t bytes = (size_t)w*h*4;
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, (DWORD)bytes, NULL);
    if (!section) return false;
    uint32_t *dst = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, bytes);
    bool ok = false;
    if (dst) {
        if (writer) writer(pixels, (BYTE *)dst);
        else {
            const BYTE *src = pixels;
            for (int row = 0; row < h; ++row) {
                const uint32_t *in = (const uint32_t *)(src + (size_t)row*stride*4);
                uint32_t *out = dst + (size_t)row*w;
                if (opaque) {
                    for (int i = 0; i < w; ++i) out[i] = in[i] | 0xff000000u;
                } else memcpy(out, in, (size_t)w*4);
            }
        }
        UnmapViewOfFile(dst);
        HANDLE reader, self = GetCurrentProcess();
        if (DuplicateHandle(self, section, self, &reader, SECTION_MAP_READ, TRUE, 0)) {
            wchar_t args[256];
            swprintf(args, ARRAYSIZE(args), L"--frame %ls %d %d %d %d %llu", action, x, y, w, h,
                     (unsigned long long)(uintptr_t)reader);
            ok = studio_launch(args, reader);
            CloseHandle(reader);
        }
    }
    CloseHandle(section);
    return ok;
}

static inline bool studio_frame(const wchar_t *action, const void *pixels, int stride,
                                int x, int y, int w, int h, bool opaque) {
    return studio_frame_with(action, pixels, stride, x, y, w, h, opaque, NULL);
}
