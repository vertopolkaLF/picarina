#pragma once
// Private implementation included by pp_win.c. Only the UI thread owns these handles.
static wchar_t update_title[64] = L"Picarina";
static bool update_available;
static HANDLE update_process, update_read, update_write;
static bool update_install;

static void update_close(void) {
    if (update_process) CloseHandle(update_process);
    if (update_read) CloseHandle(update_read);
    if (update_write) CloseHandle(update_write);
    update_process = update_read = update_write = NULL;
}

static bool update_start(bool install, const wchar_t *version) {
    wchar_t path[4096], helper[4096], worker[4096], cmd[8192];
    DWORD n = GetModuleFileNameW(NULL, path, 4096);
    if (!n || n >= 4000 || !wcsrchr(path, L'\\')) return false;
    bool legacy = !_wcsicmp(wcsrchr(path, L'\\') + 1, L"picpaster.exe");
    *wcsrchr(path, L'\\') = 0;
    swprintf(helper, 4096, L"%ls\\%ls.Update.exe", path, legacy ? L"PicPaster" : L"Picarina");
    swprintf(worker, 4096, L"%ls\\.%ls.Worker.exe", path, legacy ? L"PicPaster" : L"Picarina");
    // Windows locks running images. Run a disposable copy when replacing the helper.
    DeleteFileW(worker);
    if (install && !CopyFileW(helper, worker, TRUE)) return false;
    const wchar_t *exe = install ? worker : helper;
    swprintf(cmd, 8192, L"\"%ls\" %ls %lu %ls", exe, install ? L"install" : L"check", GetCurrentProcessId(), version);
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE in = NULL, out = NULL;
    STARTUPINFOW si = {0};
    PROCESS_INFORMATION pi = {0};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    bool ok = false;
    if (CreatePipe(&update_read, &out, &sa, 0) &&
        SetHandleInformation(update_read, HANDLE_FLAG_INHERIT, 0) &&
        CreatePipe(&in, &update_write, &sa, 0) &&
        SetHandleInformation(update_write, HANDLE_FLAG_INHERIT, 0)) {
        si.hStdInput = in;
        si.hStdOutput = out;
        si.hStdError = NULL;
        if (CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, path, &si, &pi)) {
            CloseHandle(pi.hThread);
            update_process = pi.hProcess;
            update_install = install;
            ok = true;
        }
    }
    if (in) CloseHandle(in);
    if (out) CloseHandle(out);
    if (!ok) update_close();
    return ok;
}

// 0 initialize, 1 check, 2 stage, 3 poll, 4/6 commit visible/hidden, 5 cancel.
// Poll returns -1 while busy, -2 on failure, 0 if current, or a version length.
int32_t pp_win_update_control(int32_t action, const uint8_t *version, size_t len, uint8_t *result, size_t cap) {
    wchar_t current[40] = {0};
    if (!len || len >= 40) return -2;
    for (size_t i = 0; i < len; i++) current[i] = version[i];
    swprintf(update_title, 64, L"Picarina v%ls", current);
    if (action == 0) return 0;
    if (action == 5) { update_close(); return 0; }
    if (action == 1 || action == 2)
        return !update_process && update_start(action == 2, current) ? 0 : -2;
    if (!update_process) return -2;
    DWORD size = 0, code = 0;
    if (action == 4 || action == 6) {
        bool ok = update_install && WriteFile(update_write, action == 4 ? "V" : "B", 1, &size, NULL) && size == 1;
        update_close();
        return ok ? 0 : -2;
    }
    bool running = WaitForSingleObject(update_process, 0) == WAIT_TIMEOUT;
    if (update_install && running) {
        if (!PeekNamedPipe(update_read, NULL, 0, NULL, &size, NULL)) { update_close(); return -2; }
        return size ? 1 : -1;
    }
    if (running) return -1;
    int32_t rc = -2;
    if (!update_install && GetExitCodeProcess(update_process, &code) && code == 0) {
        if (!PeekNamedPipe(update_read, NULL, 0, NULL, &size, NULL)) size = 0;
        if (!size || (size <= cap && ReadFile(update_read, result, size, &size, NULL))) {
            update_available = size > 0;
            rc = (int32_t)size;
        }
    }
    update_close();
    return rc;
}
