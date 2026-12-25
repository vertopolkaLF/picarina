// SHCNE_ASSOCCHANGED can leave old image pixels in the persistent thumbnail
// cache. Re-extract only cache hits. Never delete cache databases, touch files
// or recursively walk a drive to discover candidates.
#include <exdisp.h>
#include <thumbcache.h>
#include <oledb.h>
#include <oledberr.h>
#include <msdasc.h>

// These IDs aren't in all MinGW uuid libraries.
static const CLSID refresh_cache_class = {0x50ef4544,0xac9f,0x4a8e,{0xb2,0x1b,0x8a,0x26,0x18,0x0d,0xb1,0x3f}};
static const IID refresh_cache_iid = {0xf676c15d,0x596a,0x4ce2,{0x82,0x34,0x33,0x99,0x6f,0x44,0x5d,0xb1}};
static const GUID refresh_sql = {0xc8b521fb,0x5cf3,0x11ce,{0xad,0xe5,0x00,0xaa,0x00,0x44,0x77,0x3d}};

typedef struct {
    IThumbnailCache *cache;
    int group;
    const wchar_t *ext;
    wchar_t directories[64][MAX_PATH];
    size_t count;
} ThumbnailRefresh;

static bool refresh_local_path(const wchar_t *path) {
    if (!path || !path[0] || path[1] != L':' || path[2] != L'\\') return false;
    wchar_t root[] = {path[0], L':', L'\\', 0};
    return GetDriveTypeW(root) == DRIVE_FIXED;
}

static bool refresh_candidate(const wchar_t *path, const wchar_t *ext) {
    const wchar_t *suffix = wcsrchr(path, L'.');
    if (!suffix || _wcsicmp(suffix, ext) || !refresh_local_path(path)) return false;
    DWORD attr = GetFileAttributesW(path);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & (FILE_ATTRIBUTE_DIRECTORY |
        FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS |
        FILE_ATTRIBUTE_RECALL_ON_OPEN));
}

static bool refresh_cached_item(ThumbnailRefresh *job, const wchar_t *path) {
    if (!refresh_candidate(path, job->ext)) return true;
    IShellItem *item = NULL;
    if (FAILED(SHCreateItemFromParsingName(path, NULL, &IID_IShellItem, (void **)&item))) return true;
    IThumbnailCache *cache = job->cache;
    ISharedBitmap *image = NULL;
    WTS_CACHEFLAGS flags = WTS_DEFAULT;
    HRESULT hr = cache->lpVtbl->GetThumbnail(cache, item, 256, WTS_INCACHEONLY, &image, &flags, NULL);
    bool active = true;
    if (hr == S_OK && image) {
        image->lpVtbl->Release(image);
        image = NULL;
        // The user can switch providers while a large index is being processed.
        active = pp_win_previews(job->group, -1) != 0;
        if (active) {
            hr = cache->lpVtbl->GetThumbnail(cache, item, 256, WTS_FORCEEXTRACTION, &image, &flags, NULL);
            if (hr == S_OK && image) {
                SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, path, NULL);
            }
        }
    }
    if (image) image->lpVtbl->Release(image);
    item->lpVtbl->Release(item);
    return active;
}

static bool refresh_seen(const ThumbnailRefresh *job, const wchar_t *path, size_t length) {
    for (size_t i = 0; i < job->count; ++i)
        if (wcslen(job->directories[i]) == length && !_wcsnicmp(job->directories[i], path, length))
            return true;
    return false;
}

static void refresh_folder(ThumbnailRefresh *job, const wchar_t *folder) {
    if (!refresh_local_path(folder)) return;
    size_t len = wcslen(folder);
    if (folder[len-1] == L'\\') --len;
    if (len + 7 >= MAX_PATH || refresh_seen(job, folder, len)) return;
    wchar_t path[MAX_PATH];
    wmemcpy(path, folder, len);
    swprintf(path + len, MAX_PATH - len, L"\\*%ls", job->ext);
    WIN32_FIND_DATAW entry;
    HANDLE scan = FindFirstFileExW(path, FindExInfoBasic, &entry, FindExSearchNameMatch, NULL, 0);
    if (scan == INVALID_HANDLE_VALUE) return;
    if (job->count < ARRAYSIZE(job->directories))
        wcsncpy_s(job->directories[job->count++], MAX_PATH, folder, len);
    do {
        if (len + 1 + wcslen(entry.cFileName) >= MAX_PATH) continue;
        wcscpy_s(path + len + 1, MAX_PATH - len - 1, entry.cFileName);
        if (!refresh_cached_item(job, path)) break;
    } while (FindNextFileW(scan, &entry));
    FindClose(scan);
}

// Resolve the filesystem folder through the view, without activating a tab
// or navigating the user's Explorer window.
static void refresh_view(ThumbnailRefresh *job, IDispatch *window) {
    IServiceProvider *services = NULL;
    IShellBrowser *browser = NULL;
    IShellView *view = NULL;
    IFolderView *folder = NULL;
    IPersistFolder2 *persist = NULL;
    PIDLIST_ABSOLUTE id = NULL;
    wchar_t path[MAX_PATH];
    if (SUCCEEDED(window->lpVtbl->QueryInterface(window, &IID_IServiceProvider, (void **)&services)) &&
        SUCCEEDED(services->lpVtbl->QueryService(services, &SID_STopLevelBrowser, &IID_IShellBrowser, (void **)&browser)) &&
        SUCCEEDED(browser->lpVtbl->QueryActiveShellView(browser, &view)) && view &&
        SUCCEEDED(view->lpVtbl->QueryInterface(view, &IID_IFolderView, (void **)&folder)) &&
        SUCCEEDED(folder->lpVtbl->GetFolder(folder, &IID_IPersistFolder2, (void **)&persist)) &&
        SUCCEEDED(persist->lpVtbl->GetCurFolder(persist, &id)) && id && SHGetPathFromIDListW(id, path))
        refresh_folder(job, path);
    CoTaskMemFree(id);
    if (persist) persist->lpVtbl->Release(persist);
    if (folder) folder->lpVtbl->Release(folder);
    if (view) view->lpVtbl->Release(view);
    if (browser) browser->lpVtbl->Release(browser);
    if (services) services->lpVtbl->Release(services);
}

static void refresh_open_folders(ThumbnailRefresh *job) {
    wchar_t desktop[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_DESKTOPDIRECTORY, NULL, SHGFP_TYPE_CURRENT, desktop)))
        refresh_folder(job, desktop);
    IShellWindows *windows = NULL;
    if (FAILED(CoCreateInstance(&CLSID_ShellWindows, NULL, CLSCTX_LOCAL_SERVER,
                                &IID_IShellWindows, (void **)&windows))) return;
    LONG count = 0;
    windows->lpVtbl->get_Count(windows, &count);
    for (LONG i = 0; i < count; ++i) {
        VARIANT index = {0};
        V_VT(&index) = VT_I4;
        V_I4(&index) = i;
        IDispatch *window = NULL;
        if (windows->lpVtbl->Item(windows, index, &window) == S_OK && window) {
            refresh_view(job, window);
            window->lpVtbl->Release(window);
        }
    }
    windows->lpVtbl->Release(windows);
}

// Stream a single column from Windows Search. No search service is required
// for the desktop and currently open folders.
static void refresh_index(ThumbnailRefresh *job) {
    IDataInitialize *data = NULL;
    IDBInitialize *db = NULL;
    IDBCreateSession *sessions = NULL;
    IDBCreateCommand *commands = NULL;
    ICommandText *cmd = NULL;
    IRowset *rows = NULL;
    IAccessor *reader = NULL;
    HACCESSOR accessor = 0;
    struct Result { DBSTATUS status; wchar_t path[MAX_PATH]; } result;
    DBBINDING column = {0};
    column.iOrdinal = 1;
    column.obValue = offsetof(struct Result, path);
    column.dwPart = DBPART_STATUS | DBPART_VALUE;
    column.cbMaxLen = sizeof(result.path);
    column.wType = DBTYPE_WSTR;
    DBBINDSTATUS status;
    wchar_t sql[180];
    swprintf(sql, ARRAYSIZE(sql), L"SELECT System.ItemPathDisplay FROM SYSTEMINDEX "
             L"WHERE System.FileExtension='%ls' AND System.ItemUrl LIKE 'file:%%'", job->ext);
    if (FAILED(CoCreateInstance(&CLSID_MSDAINITIALIZE, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IDataInitialize, (void **)&data)) ||
        FAILED(data->lpVtbl->GetDataSource(data, NULL, CLSCTX_INPROC_SERVER,
            L"Provider=Search.CollatorDSO;Extended Properties='Application=Windows';",
            &IID_IDBInitialize, (IUnknown **)&db)) ||
        FAILED(db->lpVtbl->Initialize(db)) ||
        FAILED(db->lpVtbl->QueryInterface(db, &IID_IDBCreateSession, (void **)&sessions)) ||
        FAILED(sessions->lpVtbl->CreateSession(sessions, NULL, &IID_IDBCreateCommand, (IUnknown **)&commands)) ||
        FAILED(commands->lpVtbl->CreateCommand(commands, NULL, &IID_ICommandText, (IUnknown **)&cmd)) ||
        FAILED(cmd->lpVtbl->SetCommandText(cmd, &refresh_sql, sql)) ||
        FAILED(cmd->lpVtbl->Execute(cmd, NULL, &IID_IRowset, NULL, NULL, (IUnknown **)&rows)) || !rows ||
        FAILED(rows->lpVtbl->QueryInterface(rows, &IID_IAccessor, (void **)&reader)) ||
        FAILED(reader->lpVtbl->CreateAccessor(reader, DBACCESSOR_ROWDATA, 1, &column,
                                              sizeof(result), &accessor, &status))) goto done;
    while (pp_win_previews(job->group, -1)) {
        HROW *batch = NULL;
        DBCOUNTITEM n = 0;
        HRESULT hr = rows->lpVtbl->GetNextRows(rows, 0, 0, 64, &n, &batch);
        if (FAILED(hr) || !n) { CoTaskMemFree(batch); break; }
        for (DBCOUNTITEM i = 0; i < n; ++i) {
            if (FAILED(rows->lpVtbl->GetData(rows, batch[i], accessor, &result)) ||
                result.status != DBSTATUS_S_OK) continue;
            const wchar_t *slash = wcsrchr(result.path, L'\\');
            if (!slash || refresh_seen(job, result.path, slash - result.path)) continue;
            if (!refresh_cached_item(job, result.path)) break;
        }
        rows->lpVtbl->ReleaseRows(rows, n, batch, NULL, NULL, NULL);
        CoTaskMemFree(batch);
        if (hr == DB_S_ENDOFROWSET) break;
    }
done:
    if (accessor) reader->lpVtbl->ReleaseAccessor(reader, accessor, NULL);
    if (reader) reader->lpVtbl->Release(reader);
    if (rows) rows->lpVtbl->Release(rows);
    if (cmd) cmd->lpVtbl->Release(cmd);
    if (commands) commands->lpVtbl->Release(commands);
    if (sessions) sessions->lpVtbl->Release(sessions);
    if (db) { db->lpVtbl->Uninitialize(db); db->lpVtbl->Release(db); }
    if (data) data->lpVtbl->Release(data);
}

int32_t pp_win_refresh_thumbnails(int32_t group) {
    if ((group != 1 && group != 2) || !pp_win_previews(group, -1)) return 0;
    HANDLE lock = CreateMutexW(NULL, FALSE, group == 1 ? L"Local\\PicarinaRefreshSvg" : L"Local\\PicarinaRefreshJxl");
    if (!lock) return 0;
    if (GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(lock); return 1; }
    ThumbnailRefresh job = {.group = group, .ext = group == 1 ? L".svg" : L".jxl"};
    bool ok = SUCCEEDED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED));
    if (ok) {
        ok = SUCCEEDED(CoCreateInstance(&refresh_cache_class, NULL, CLSCTX_INPROC_SERVER,
                                        &refresh_cache_iid, (void **)&job.cache));
        if (ok) {
            refresh_open_folders(&job);
            refresh_index(&job);
            job.cache->lpVtbl->Release(job.cache);
        }
        CoUninitialize();
    }
    CloseHandle(lock);
    return ok;
}
