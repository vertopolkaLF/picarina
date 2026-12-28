#pragma once
#include <mmdeviceapi.h>
#include <propsys.h>

// Use the in-process codec library's JSON support. No Studio window or IPC.
int64_t pp_win_capture_config(int32_t save, const uint8_t *data, size_t len) {
    if (!InitOnceExecuteOnce(&codec_once, load_codecs, NULL, NULL) || !codec_capture_config) return -1;
    if (save) return codec_capture_config(save, data, len);
    wchar_t folder[MAX_PATH + 16];
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_MYPICTURES, NULL, SHGFP_TYPE_CURRENT, folder))) return -1;
    wcscat_s(folder, ARRAYSIZE(folder), L"\\Picarina");
    uint8_t utf8[4 * ARRAYSIZE(folder)];
    int64_t n = copy_wide_to_utf8_buf(folder, utf8, sizeof(utf8));
    return n > 0 ? codec_capture_config(0, utf8, n) : -1;
}

// Only change the per-user URL association when this installation owns it.
int32_t pp_win_capture_links(int32_t mode) {
    const wchar_t *root = L"Software\\Classes\\picarina";
    const wchar_t *verb = L"Software\\Classes\\picarina\\shell\\open\\command";
    wchar_t exe[4096], command[4200];
    DWORD n = GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
    if (!n || n >= ARRAYSIZE(exe)) return -1;
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (!slash) return -1;
    swprintf(command, ARRAYSIZE(command), L"\"%ls\" --link \"%%1\"", exe);
    // Migrate only a handler owned by this exact install, never claim another app's scheme.
    *slash = 0;
    wchar_t previous[4200];
    swprintf(previous, ARRAYSIZE(previous), L"\"%ls\\Picarina.Studio.exe\" --link \"%%1\"", exe);
    if (viewer_matches(HKEY_CURRENT_USER, verb, NULL, previous) &&
        !menu_string(HKEY_CURRENT_USER, verb, NULL, command)) return 0;
    bool ours = viewer_matches(HKEY_CURRENT_USER, verb, NULL, command);
    if (mode < 0) return ours;
    if (!mode) return !ours || RegDeleteTreeW(HKEY_CURRENT_USER, root) == ERROR_SUCCESS;
    if (ours) return 1;
    HKEY key;
    DWORD disposition;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, root, 0, NULL, 0, KEY_WRITE, NULL, &key, &disposition)) return 0;
    RegCloseKey(key);
    if (disposition != REG_CREATED_NEW_KEY) return 0;
    bool ok = menu_string(HKEY_CURRENT_USER, root, NULL, L"URL:Picarina") &&
              menu_string(HKEY_CURRENT_USER, root, L"URL Protocol", L"") &&
              menu_string(HKEY_CURRENT_USER, verb, NULL, command);
    if (!ok) RegDeleteTreeW(HKEY_CURRENT_USER, root);
    return ok;
}

int32_t pp_win_capture_color(uint32_t rgb) {
    static COLORREF custom[16];
    CHOOSECOLORW dialog = {.lStructSize=sizeof(dialog), .hwndOwner=g_settings_hwnd,
        .lpCustColors=custom, .rgbResult=RGB(rgb>>16, rgb>>8, rgb), .Flags=CC_FULLOPEN|CC_RGBINIT};
    if (!ChooseColorW(&dialog)) return -1;
    return RGB(GetBValue(dialog.rgbResult), GetGValue(dialog.rgbResult), GetRValue(dialog.rgbResult));
}

// WASAPI capture endpoints, matching the friendly names used by Clot.
int64_t pp_win_capture_audio(uint8_t *result, size_t cap) {
    static const GUID cls = {0xbcde0395,0xe52f,0x467c,{0x8e,0x3d,0xc4,0x57,0x92,0x91,0x69,0x2e}};
    static const GUID iid = {0xa95664d2,0x9614,0x4f35,{0xa7,0x46,0xde,0x8d,0xb6,0x36,0x17,0xe6}};
    static const PROPERTYKEY friendly = {{0xa45c254e,0xdf1c,0x4efd,{0x80,0x20,0x67,0xd1,0x46,0xa8,0x50,0xe0}},14};
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) return -1;
    IMMDeviceEnumerator *dev = NULL;
    IMMDeviceCollection *list = NULL;
    UINT count = 0;
    size_t offset = 0;
    HRESULT hr = CoCreateInstance(&cls, NULL, CLSCTX_INPROC_SERVER, &iid, (void **)&dev);
    if (SUCCEEDED(hr)) hr = dev->lpVtbl->EnumAudioEndpoints(dev, eCapture, DEVICE_STATE_ACTIVE, &list);
    if (SUCCEEDED(hr)) hr = list->lpVtbl->GetCount(list, &count);
    for (UINT i = 0; i < count && offset + 1 < cap; ++i) {
        IMMDevice *item = NULL;
        IPropertyStore *store = NULL;
        PROPVARIANT name = {0};
        if (SUCCEEDED(list->lpVtbl->Item(list, i, &item)) &&
            SUCCEEDED(item->lpVtbl->OpenPropertyStore(item, STGM_READ, &store)) &&
            SUCCEEDED(store->lpVtbl->GetValue(store, &friendly, &name)) && name.vt == VT_LPWSTR) {
            int64_t n = copy_wide_to_utf8_buf(name.pwszVal, result + offset, cap - offset - 1);
            if (n > 0) { offset += n; result[offset++] = '\n'; }
        }
        PropVariantClear(&name);
        if (store) store->lpVtbl->Release(store);
        if (item) item->lpVtbl->Release(item);
    }
    if (list) list->lpVtbl->Release(list);
    if (dev) dev->lpVtbl->Release(dev);
    if (SUCCEEDED(init)) CoUninitialize();
    return FAILED(hr) ? -1 : (int64_t)offset;
}

int64_t pp_win_capture_example(const uint8_t *pattern, size_t len, uint8_t *result, size_t cap) {
    if (!len || len > 32768) return 0;
    wchar_t *text = utf8_to_wide_alloc(pattern, len);
    if (!text) return 0;
    SYSTEMTIME t;
    GetLocalTime(&t);
    const wchar_t *tokens[] = {L"{date}",L"{time}",L"{yyyy}",L"{yy}",L"{MM}",L"{dd}",L"{HH}",L"{mm}",L"{ss}",L"{fff}",L"{width}",L"{height}",L"{n}"};
    const wchar_t *formats[] = {L"yyyy-MM-dd",L"HH-mm-ss",L"yyyy",L"yy",L"MM",L"dd",L"HH",L"mm",L"ss"};
    wchar_t out[180] = {0};
    size_t at = 0;
    for (wchar_t *p=text; *p && at<140;) {
        size_t i=0;
        while (i<ARRAYSIZE(tokens) && wcsncmp(p,tokens[i],wcslen(tokens[i]))) ++i;
        if (i==ARRAYSIZE(tokens)) {
            out[at++] = *p<32 || wcschr(L"<>:\"/\\|?*",*p) ? L'_' : *p;
            ++p;
        } else {
            wchar_t part[32]={0};
            if (i==1 || (i>=6 && i<=8)) GetTimeFormatW(LOCALE_INVARIANT,0,&t,formats[i],part,32);
            else if (i<=5) GetDateFormatW(LOCALE_INVARIANT,0,&t,formats[i],part,32);
            else swprintf(part,32,L"%03u",i==9?t.wMilliseconds:i==10?1280:i==11?720:1);
            wcscpy_s(out+at,ARRAYSIZE(out)-at,part);
            at+=wcslen(part);
            p+=wcslen(tokens[i]);
        }
    }
    free(text);
    out[140]=0;
    return copy_wide_to_utf8_buf(out,result,cap);
}
