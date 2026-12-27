// Folder snapshots are built on the gallery thread. The UI exchanges the
// entire list during WM_FOLDER_READY, while that thread is in SendMessage.
static int file_index(const FolderScan *scan, const wchar_t *path) {
    if (path) for (int i = 0; i < scan->count; ++i)
        if (!_wcsicmp(scan->files[i].path, path)) return i;
    return -1;
}

static int compare_paths(const void *a, const void *b) {
    return _wcsicmp(((const GalleryFile *)a)->path, ((const GalleryFile *)b)->path);
}

static int rank_shell_items(FolderScan *scan, IShellItemArray *items, DWORD count) {
    int matches = 0;
    for (DWORD i = 0; i < count && !gallery.stop; ++i) {
        IShellItem *item = NULL;
        PWSTR file = NULL;
        if (SUCCEEDED(IShellItemArray_GetItemAt(items, i, &item))) {
            if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &file))) {
                GalleryFile key = {.path = file};
                GalleryFile *hit = bsearch(&key, scan->files, scan->count, sizeof(key), compare_paths);
                if (hit) hit->rank = ++matches;
                CoTaskMemFree(file);
            }
            IShellItem_Release(item);
        }
    }
    return matches;
}

// Trust only the order, never a path from a different folder or a shell
// namespace. Items not yet visible in Explorer follow the configured sort.
static bool order_from_view(IDispatch *window, FolderScan *scan, size_t directory, bool foreground) {
    IServiceProvider *services = NULL;
    IShellBrowser *browser = NULL;
    IShellView *view = NULL;
    IFolderView *folder = NULL;
    IPersistFolder2 *persist = NULL;
    PIDLIST_ABSOLUTE parent = NULL;
    IShellItemArray *items = NULL;
    HWND root = NULL;
    DWORD count = 0;
    int matches = 0;
    wchar_t path[MAX_PATH];
    if (FAILED(IDispatch_QueryInterface(window, &IID_IServiceProvider, (void **)&services)) ||
        FAILED(IServiceProvider_QueryService(services, &SID_STopLevelBrowser, &IID_IShellBrowser, (void **)&browser)) ||
        FAILED(IShellBrowser_GetWindow(browser, &root)) ||
        (GetAncestor(root, GA_ROOT) == gallery.origin) != foreground ||
        FAILED(IShellBrowser_QueryActiveShellView(browser, &view)) || !view ||
        FAILED(IShellView_QueryInterface(view, &IID_IFolderView, (void **)&folder)) ||
        FAILED(IFolderView_GetFolder(folder, &IID_IPersistFolder2, (void **)&persist)) ||
        FAILED(IPersistFolder2_GetCurFolder(persist, &parent)) || !parent ||
        !SHGetPathFromIDListW(parent, path)) goto done;
    size_t n = wcslen(path);
    if (n && path[n-1] == L'\\') --n;
    if (n + 1 != directory || _wcsnicmp(scan->path, path, n) ||
        FAILED(IFolderView_Items(folder, SVGIO_ALLVIEW | SVGIO_FLAG_VIEWORDER,
                                 &IID_IShellItemArray, (void **)&items)) ||
        FAILED(IShellItemArray_GetCount(items, &count))) goto done;
    matches = rank_shell_items(scan, items, count);
done:
    if (items) IShellItemArray_Release(items);
    CoTaskMemFree(parent);
    if (persist) IPersistFolder2_Release(persist);
    if (folder) IFolderView_Release(folder);
    if (view) IShellView_Release(view);
    if (browser) IShellBrowser_Release(browser);
    if (services) IServiceProvider_Release(services);
    return matches != 0;
}

static void explorer_order(FolderScan *scan, size_t directory) {
    IShellWindows *windows = NULL;
    if (FAILED(CoCreateInstance(&CLSID_ShellWindows, NULL, CLSCTX_LOCAL_SERVER,
                                &IID_IShellWindows, (void **)&windows))) return;
    qsort(scan->files, scan->count, sizeof(GalleryFile), compare_paths);
    for (int i = 0; i < scan->count; ++i) scan->files[i].rank = INT_MAX;
    LONG count = 0;
    IShellWindows_get_Count(windows, &count);
    bool found = false;
    for (int pass = 0; pass < 2 && !found; ++pass) {
        for (LONG i = 0; i < count && !found && !gallery.stop; ++i) {
            VARIANT index = {.vt = VT_I4};
            V_I4(&index) = i;
            IDispatch *window = NULL;
            if (IShellWindows_Item(windows, index, &window) == S_OK && window) {
                found = order_from_view(window, scan, directory, pass == 0);
                IDispatch_Release(window);
            }
        }
    }
    IShellWindows_Release(windows);
}

static bool same_version(const GalleryFile *a, const GalleryFile *b) {
    return a->size == b->size && !CompareFileTime(&a->created, &b->created) &&
           !CompareFileTime(&a->modified, &b->modified);
}

static void queue_scan(ScanMode mode, const wchar_t *path, bool force) {
    if (!gallery.wake) return;
    FolderScan *scan = calloc(1, sizeof(*scan));
    if (!scan) return;
    if (path) {
        DWORD n = GetFullPathNameW(path, 0, NULL, NULL);
        scan->path = n ? calloc(n + 1, sizeof(wchar_t)) : NULL;
        DWORD len = scan->path ? GetFullPathNameW(path, n, scan->path, NULL) : 0;
        if (!len || len >= n) { free_scan(scan); return; }
        if (mode == OPEN_PATH && scan->path[len-1] != L'\\') {
            DWORD attr = GetFileAttributesW(scan->path);
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY))
                scan->path[len] = L'\\';
        }
    }
    scan->mode = mode;
    scan->current_id = gallery.current_id;
    scan->force = force;
    scan->serial = ++gallery.serial;
    gallery.scanning = true;
    free_scan(InterlockedExchangePointer(&gallery.pending, scan));
    SetEvent(gallery.wake);
}

static void watch_folder(HWND hwnd, const wchar_t *path) {
    if (gallery.watch) {
        FindCloseChangeNotification(gallery.watch);
        gallery.watch = NULL;
        KillTimer(hwnd, watch_timer);
    }
    KillTimer(hwnd, refresh_timer);
    if (!path || !viewer_options.watch_folder) return;
    wchar_t *root = _wcsdup(path);
    if (!root) return;
    root[file_title(root) - root] = 0;
    HANDLE watch = FindFirstChangeNotificationW(root, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME |
        FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_ATTRIBUTES);
    free(root);
    if (watch != INVALID_HANDLE_VALUE) {
        gallery.watch = watch;
        SetTimer(hwnd, watch_timer, 180, NULL);
    }
}

static void folder_tick(HWND hwnd, Picture *pic, UINT_PTR timer) {
    if (timer == watch_timer) {
        if (gallery.watch && WaitForSingleObject(gallery.watch, 0) == WAIT_OBJECT_0) {
            if (!FindNextChangeNotification(gallery.watch)) watch_folder(hwnd, gallery.path);
            SetTimer(hwnd, refresh_timer, 220, NULL);
        }
    } else if (!gallery.scanning && !gallery.modal && !pic->pin.active &&
               gallery.wanted == gallery.active && GetCapture() != hwnd) {
        KillTimer(hwnd, refresh_timer);
        if (gallery.path) queue_scan(REFRESH_LIST, pic->path ? pic->path : gallery.path, gallery.retry);
        gallery.retry = false;
    }
}
