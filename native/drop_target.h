// The single settings window lives on the UI apartment. Its static target
// outlives all COM references. Never retain the source's storage medium.
static bool drop_registered, drop_enabled;
static UINT drag_count;

uint32_t pp_win_drag_count(int32_t enabled) {
    drop_enabled = enabled != 0;
    if (!drop_enabled) drag_count = 0;
    return drag_count;
}

static ULONG STDMETHODCALLTYPE drop_addref(IDropTarget *self) { (void)self; return 2; }
static ULONG STDMETHODCALLTYPE drop_release(IDropTarget *self) { (void)self; return 1; }

static HRESULT STDMETHODCALLTYPE drop_query(IDropTarget *self, REFIID iid, void **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IDropTarget))
        return E_NOINTERFACE;
    *out = self;
    drop_addref(self);
    return S_OK;
}

static UINT drop_files(IDataObject *data, bool commit) {
    FORMATETC format = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM medium = {0};
    if (!data || FAILED(data->lpVtbl->GetData(data, &format, &medium))) return 0;
    UINT count = medium.tymed == TYMED_HGLOBAL && medium.hGlobal
        ? DragQueryFileW((HDROP)medium.hGlobal, 0xFFFFFFFF, NULL, 0) : 0;
    if (count && commit) {
        HDROP copy = (HDROP)OleDuplicateData(medium.hGlobal, CF_HDROP, 0);
        if (copy) {
            if (g_image_drop) DragFinish(g_image_drop);
            g_image_drop = copy;
        } else count = 0;
    }
    ReleaseStgMedium(&medium);
    return count;
}

static HRESULT STDMETHODCALLTYPE drop_over(IDropTarget *self, DWORD keys, POINTL pt, DWORD *effect) {
    (void)self; (void)keys; (void)pt;
    *effect = drop_enabled && drag_count ? (*effect & DROPEFFECT_COPY) : DROPEFFECT_NONE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE drop_enter(IDropTarget *self, IDataObject *data, DWORD keys,
                                             POINTL pt, DWORD *effect) {
    drag_count = drop_enabled && (*effect & DROPEFFECT_COPY) ? drop_files(data, false) : 0;
    return drop_over(self, keys, pt, effect);
}

static HRESULT STDMETHODCALLTYPE drop_leave(IDropTarget *self) {
    (void)self;
    drag_count = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE drop_commit(IDropTarget *self, IDataObject *data, DWORD keys,
                                              POINTL pt, DWORD *effect) {
    drop_over(self, keys, pt, effect);
    drag_count = 0;
    if (*effect && !drop_files(data, true)) *effect = DROPEFFECT_NONE;
    return S_OK;
}

static IDropTargetVtbl drop_methods = {
    drop_query, drop_addref, drop_release, drop_enter, drop_over, drop_leave, drop_commit
};
static IDropTarget settings_drop_target = { &drop_methods };

static void enable_window_drop(HWND hwnd) {
    if (SUCCEEDED(OleInitialize(NULL))) {
        drop_registered = SUCCEEDED(RegisterDragDrop(hwnd, &settings_drop_target));
        if (drop_registered) return;
        OleUninitialize();
    }
    DragAcceptFiles(hwnd, TRUE);
}

static void disable_window_drop(HWND hwnd) {
    drop_enabled = false;
    drag_count = 0;
    if (drop_registered) {
        RevokeDragDrop(hwnd);
        drop_registered = false;
        OleUninitialize();
    }
}
