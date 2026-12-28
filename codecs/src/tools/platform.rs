//! Win32 system clipboard, Common Item file/folder pickers, and GDI printing.
//! Uses raw Win32/COM FFI (no .NET, no OLE delayed clipboard rendering).

use super::*;
use std::{
    ffi::{c_void, OsStr, OsString},
    mem::{size_of, zeroed},
    os::windows::ffi::{OsStrExt, OsStringExt},
    ptr,
    time::{Duration, Instant},
};

const MAX_IMAGE_BYTES: usize = 256 * 1024 * 1024;

// ---------------------------------------------------------------------------
// Win32 & COM FFI definitions
// ---------------------------------------------------------------------------

type Hwnd = *mut c_void;
type Hglobal = *mut c_void;
type Hdc = *mut c_void;
type Hinstance = *mut c_void;
type Hresult = i32;
type Bool = i32;

const S_OK: Hresult = 0;
const S_FALSE: Hresult = 1;
const RPC_E_CHANGED_MODE: Hresult = 0x8001_0106u32 as i32;
const HRESULT_CANCELLED: Hresult = 0x8007_04C7u32 as i32; // HRESULT_FROM_WIN32(ERROR_CANCELLED)

const COINIT_APARTMENTTHREADED: u32 = 0x2;
const COINIT_DISABLE_OLE1DDE: u32 = 0x4;
const CLSCTX_INPROC_SERVER: u32 = 0x1;

const HWND_MESSAGE: Hwnd = (-3isize) as Hwnd;
const WS_POPUP: u32 = 0x8000_0000;
const GA_ROOTOWNER: u32 = 3;

const CF_DIB: u32 = 8;
const CF_UNICODETEXT: u32 = 13;
const CF_HDROP: u32 = 15;
const CF_DIBV5: u32 = 17;
const GHND: u32 = 0x0042; // GMEM_MOVEABLE | GMEM_ZEROINIT

const FOS_OVERWRITEPROMPT: u32 = 0x0000_0002;
const FOS_PICKFOLDERS: u32 = 0x0000_0020;
const FOS_FORCEFILESYSTEM: u32 = 0x0000_0040;
const FOS_ALLOWMULTISELECT: u32 = 0x0000_0200;
const FOS_PATHMUSTEXIST: u32 = 0x0000_0800;
const FOS_FILEMUSTEXIST: u32 = 0x0000_1000;
const SIGDN_FILESYSPATH: u32 = 0x8005_8000;

const PD_NOSELECTION: u32 = 0x0000_0004;
const PD_NOPAGENUMS: u32 = 0x0000_0008;
const PD_RETURNDC: u32 = 0x0000_0100;
const PD_USEDEVMODECOPIESANDCOLLATE: u32 = 0x0004_0000;
const PD_NOCURRENTPAGE: u32 = 0x0080_0000;
const START_PAGE_GENERAL: u32 = 0xFFFF_FFFF;
const PD_RESULT_PRINT: u32 = 1;

const HORZRES: i32 = 8;
const VERTRES: i32 = 10;
const LOGPIXELSX: i32 = 88;
const LOGPIXELSY: i32 = 90;
const PHYSICALWIDTH: i32 = 110;
const PHYSICALHEIGHT: i32 = 111;
const PHYSICALOFFSETX: i32 = 112;
const PHYSICALOFFSETY: i32 = 113;
const HALFTONE: i32 = 4;
const DIB_RGB_COLORS: u32 = 0;
const SRCCOPY: u32 = 0x00CC_0020;
const BI_RGB: u32 = 0;
const BI_BITFIELDS: u32 = 3;
const BI_ALPHABITFIELDS: u32 = 6;
const GDI_ERROR: i32 = -1;

#[repr(C)]
#[derive(Clone, Copy)]
struct Guid {
    data1: u32,
    data2: u16,
    data3: u16,
    data4: [u8; 8],
}

const CLSID_FILE_OPEN_DIALOG: Guid = Guid {
    data1: 0xDC1C_5A9C,
    data2: 0xE88A,
    data3: 0x4DDE,
    data4: [0xA5, 0xA1, 0x60, 0xF8, 0x2A, 0x20, 0xAE, 0xF7],
};
const CLSID_FILE_SAVE_DIALOG: Guid = Guid {
    data1: 0xC0B4_E2F3,
    data2: 0xBA21,
    data3: 0x4773,
    data4: [0x8D, 0xBA, 0x33, 0x5E, 0xC9, 0x46, 0xEB, 0x8B],
};
const IID_IFILE_OPEN_DIALOG: Guid = Guid {
    data1: 0xD57C_7288,
    data2: 0xD4AD,
    data3: 0x4768,
    data4: [0xBE, 0x02, 0x9D, 0x96, 0x95, 0x32, 0xD9, 0x60],
};
const IID_IFILE_SAVE_DIALOG: Guid = Guid {
    data1: 0x84BC_CD23,
    data2: 0x5FDE,
    data3: 0x4CDB,
    data4: [0xAE, 0xA4, 0xAF, 0x64, 0xB8, 0x3D, 0x78, 0xAB],
};
const IID_ISHELL_ITEM: Guid = Guid {
    data1: 0x4382_6D1E,
    data2: 0xE718,
    data3: 0x42EE,
    data4: [0xBC, 0x55, 0xA1, 0xE2, 0x61, 0xC3, 0x7B, 0xFE],
};

#[repr(C)]
struct ComdlgFilterSpec {
    psz_name: *const u16,
    psz_spec: *const u16,
}

#[repr(C)]
struct IUnknownVtbl {
    query_interface:
        unsafe extern "system" fn(*mut c_void, *const Guid, *mut *mut c_void) -> Hresult,
    add_ref: unsafe extern "system" fn(*mut c_void) -> u32,
    release: unsafe extern "system" fn(*mut c_void) -> u32,
}

#[repr(C)]
struct IShellItem {
    vtbl: *const IShellItemVtbl,
}

#[repr(C)]
struct IShellItemVtbl {
    base: IUnknownVtbl,
    bind_to_handler: *const c_void,
    get_parent: *const c_void,
    get_display_name: unsafe extern "system" fn(*mut IShellItem, u32, *mut *mut u16) -> Hresult,
    get_attributes: *const c_void,
    compare: *const c_void,
}

#[repr(C)]
struct IShellItemArray {
    vtbl: *const IShellItemArrayVtbl,
}

#[repr(C)]
struct IShellItemArrayVtbl {
    base: IUnknownVtbl,
    bind_to_handler: *const c_void,
    get_property_store: *const c_void,
    get_property_description_list: *const c_void,
    get_attributes: *const c_void,
    get_count: unsafe extern "system" fn(*mut IShellItemArray, *mut u32) -> Hresult,
    get_item_at:
        unsafe extern "system" fn(*mut IShellItemArray, u32, *mut *mut IShellItem) -> Hresult,
    enum_items: *const c_void,
}

#[repr(C)]
struct IFileDialog {
    vtbl: *const IFileDialogVtbl,
}

#[repr(C)]
struct IFileDialogVtbl {
    base: IUnknownVtbl,
    show: unsafe extern "system" fn(*mut IFileDialog, Hwnd) -> Hresult,
    set_file_types:
        unsafe extern "system" fn(*mut IFileDialog, u32, *const ComdlgFilterSpec) -> Hresult,
    set_file_type_index: unsafe extern "system" fn(*mut IFileDialog, u32) -> Hresult,
    get_file_type_index: unsafe extern "system" fn(*mut IFileDialog, *mut u32) -> Hresult,
    advise: *const c_void,
    unadvise: *const c_void,
    set_options: unsafe extern "system" fn(*mut IFileDialog, u32) -> Hresult,
    get_options: unsafe extern "system" fn(*mut IFileDialog, *mut u32) -> Hresult,
    set_default_folder: unsafe extern "system" fn(*mut IFileDialog, *mut IShellItem) -> Hresult,
    set_folder: unsafe extern "system" fn(*mut IFileDialog, *mut IShellItem) -> Hresult,
    get_folder: *const c_void,
    get_current_selection: *const c_void,
    set_file_name: unsafe extern "system" fn(*mut IFileDialog, *const u16) -> Hresult,
    get_file_name: *const c_void,
    set_title: unsafe extern "system" fn(*mut IFileDialog, *const u16) -> Hresult,
    set_ok_button_label: *const c_void,
    set_file_name_label: *const c_void,
    get_result: unsafe extern "system" fn(*mut IFileDialog, *mut *mut IShellItem) -> Hresult,
    add_place: *const c_void,
    set_default_extension: unsafe extern "system" fn(*mut IFileDialog, *const u16) -> Hresult,
    close: *const c_void,
    set_client_guid: *const c_void,
    clear_client_data: *const c_void,
    set_filter: *const c_void,
}

#[repr(C)]
struct IFileOpenDialog {
    vtbl: *const IFileOpenDialogVtbl,
}

#[repr(C)]
struct IFileOpenDialogVtbl {
    base: IFileDialogVtbl,
    get_results:
        unsafe extern "system" fn(*mut IFileOpenDialog, *mut *mut IShellItemArray) -> Hresult,
    get_selected_items: *const c_void,
}

#[cfg_attr(target_pointer_width = "32", repr(C, packed(1)))]
#[cfg_attr(not(target_pointer_width = "32"), repr(C))]
struct PrintDlgExW {
    l_struct_size: u32,
    hwnd_owner: Hwnd,
    h_dev_mode: Hglobal,
    h_dev_names: Hglobal,
    h_dc: Hdc,
    flags: u32,
    flags2: u32,
    exclusion_flags: u32,
    n_page_ranges: u32,
    n_max_page_ranges: u32,
    lp_page_ranges: *mut c_void,
    n_min_page: u32,
    n_max_page: u32,
    n_copies: u32,
    h_instance: Hinstance,
    lp_print_template_name: *const u16,
    lp_callback: *mut c_void,
    n_property_pages: u32,
    lph_property_pages: *mut *mut c_void,
    n_start_page: u32,
    dw_result_action: u32,
}

#[repr(C)]
struct DocInfoW {
    cb_size: i32,
    lpsz_doc_name: *const u16,
    lpsz_output: *const u16,
    lpsz_datatype: *const u16,
    fw_type: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct BitmapInfoHeader {
    bi_size: u32,
    bi_width: i32,
    bi_height: i32,
    bi_planes: u16,
    bi_bit_count: u16,
    bi_compression: u32,
    bi_size_image: u32,
    bi_x_pels_per_meter: i32,
    bi_y_pels_per_meter: i32,
    bi_clr_used: u32,
    bi_clr_important: u32,
}

#[link(name = "user32")]
extern "system" {
    fn CreateWindowExW(
        dw_ex_style: u32,
        lp_class_name: *const u16,
        lp_window_name: *const u16,
        dw_style: u32,
        x: i32,
        y: i32,
        n_width: i32,
        n_height: i32,
        hwnd_parent: Hwnd,
        h_menu: *mut c_void,
        h_instance: Hinstance,
        lp_param: *mut c_void,
    ) -> Hwnd;
    fn DestroyWindow(hwnd: Hwnd) -> Bool;
    fn GetActiveWindow() -> Hwnd;
    fn GetForegroundWindow() -> Hwnd;
    fn GetWindowThreadProcessId(hwnd: Hwnd, lpdw_process_id: *mut u32) -> u32;
    fn GetAncestor(hwnd: Hwnd, ga_flags: u32) -> Hwnd;
    fn OpenClipboard(hwnd_new_owner: Hwnd) -> Bool;
    fn EmptyClipboard() -> Bool;
    fn SetClipboardData(u_format: u32, h_mem: Hglobal) -> Hglobal;
    fn GetClipboardData(u_format: u32) -> Hglobal;
    fn IsClipboardFormatAvailable(format: u32) -> Bool;
    fn CloseClipboard() -> Bool;
    fn RegisterClipboardFormatW(lpsz_format: *const u16) -> u32;
}

#[link(name = "kernel32")]
extern "system" {
    fn GetCurrentProcessId() -> u32;
    fn GlobalAlloc(u_flags: u32, dw_bytes: usize) -> Hglobal;
    fn GlobalLock(h_mem: Hglobal) -> *mut c_void;
    fn GlobalUnlock(h_mem: Hglobal) -> Bool;
    fn GlobalFree(h_mem: Hglobal) -> Hglobal;
    fn GlobalSize(h_mem: Hglobal) -> usize;
}

#[link(name = "ole32")]
extern "system" {
    fn CoInitializeEx(pv_reserved: *const c_void, dw_coinit: u32) -> Hresult;
    fn CoUninitialize();
    fn CoCreateInstance(
        rclsid: *const Guid,
        p_unk_outer: *mut c_void,
        dw_cls_context: u32,
        riid: *const Guid,
        ppv: *mut *mut c_void,
    ) -> Hresult;
    fn CoTaskMemFree(pv: *mut c_void);
}

#[link(name = "shell32")]
extern "system" {
    fn SHCreateItemFromParsingName(
        psz_path: *const u16,
        pbc: *mut c_void,
        riid: *const Guid,
        ppv: *mut *mut c_void,
    ) -> Hresult;
}

#[link(name = "comdlg32")]
extern "system" {
    fn PrintDlgExW(lppd: *mut PrintDlgExW) -> Hresult;
}

#[link(name = "gdi32")]
extern "system" {
    fn DeleteDC(hdc: Hdc) -> Bool;
    fn GetDeviceCaps(hdc: Hdc, index: i32) -> i32;
    fn StartDocW(hdc: Hdc, lpdi: *const DocInfoW) -> i32;
    fn EndDoc(hdc: Hdc) -> i32;
    fn AbortDoc(hdc: Hdc) -> i32;
    fn StartPage(hdc: Hdc) -> i32;
    fn EndPage(hdc: Hdc) -> i32;
    fn SetStretchBltMode(hdc: Hdc, mode: i32) -> i32;
    fn SetBrushOrgEx(hdc: Hdc, x: i32, y: i32, lppt: *mut c_void) -> Bool;
    fn StretchDIBits(
        hdc: Hdc,
        x_dest: i32,
        y_dest: i32,
        dest_width: i32,
        dest_height: i32,
        x_src: i32,
        y_src: i32,
        src_width: i32,
        src_height: i32,
        lp_bits: *const c_void,
        lpbmi: *const BitmapInfoHeader,
        i_usage: u32,
        rop: u32,
    ) -> i32;
}

// ---------------------------------------------------------------------------
// RAII helpers & string conversion
// ---------------------------------------------------------------------------

fn to_wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(std::iter::once(0)).collect()
}

fn os_to_wide(s: &OsStr) -> Vec<u16> {
    s.encode_wide().chain(std::iter::once(0)).collect()
}

unsafe fn path_from_wide_ptr(ptr: *const u16) -> PathBuf {
    let mut len = 0usize;
    while *ptr.add(len) != 0 {
        len += 1;
    }
    let slice = std::slice::from_raw_parts(ptr, len);
    PathBuf::from(OsString::from_wide(slice))
}

struct ComPtr<T>(*mut T);

impl<T> ComPtr<T> {
    fn as_ptr(&self) -> *mut T {
        self.0
    }
}

impl<T> Drop for ComPtr<T> {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe {
                let vtbl = *(self.0 as *const *const IUnknownVtbl);
                ((*vtbl).release)(self.0 as *mut c_void);
            }
        }
    }
}

struct CoTaskMemStr(*mut u16);

impl Drop for CoTaskMemStr {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { CoTaskMemFree(self.0 as *mut c_void) };
        }
    }
}

struct GlobalMem(Hglobal);

impl GlobalMem {
    fn alloc_copy(bytes: &[u8]) -> Res<Self> {
        Self::fill(bytes.len(), |dst| dst.copy_from_slice(bytes))
    }

    fn fill(len: usize, write: impl FnOnce(&mut [u8])) -> Res<Self> {
        let h = unsafe { GlobalAlloc(GHND, len.max(1)) };
        if h.is_null() {
            return Err(loc::tr_platform_oom(crate::ui_lang()).into());
        }
        let guard = Self(h);
        let dst = unsafe { GlobalLock(h) };
        if dst.is_null() {
            return Err(loc::tr_platform_lock(crate::ui_lang()).into());
        }
        struct Unlock(Hglobal);
        impl Drop for Unlock {
            fn drop(&mut self) {
                unsafe {
                    GlobalUnlock(self.0);
                }
            }
        }
        let _unlock = Unlock(h);
        write(unsafe { std::slice::from_raw_parts_mut(dst.cast(), len) });
        Ok(guard)
    }

    fn take(&mut self) -> Hglobal {
        std::mem::replace(&mut self.0, ptr::null_mut())
    }
}

impl Drop for GlobalMem {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { GlobalFree(self.0) };
        }
    }
}

struct WindowGuard(Hwnd);

impl Drop for WindowGuard {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { DestroyWindow(self.0) };
        }
    }
}

struct DcGuard(Hdc);

impl Drop for DcGuard {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { DeleteDC(self.0) };
        }
    }
}

fn active_process_window() -> Hwnd {
    unsafe {
        let active = GetActiveWindow();
        if !active.is_null() {
            let root = GetAncestor(active, GA_ROOTOWNER);
            return if !root.is_null() { root } else { active };
        }
        let fg = GetForegroundWindow();
        if !fg.is_null() {
            let mut pid = 0u32;
            GetWindowThreadProcessId(fg, &mut pid);
            if pid == GetCurrentProcessId() {
                let root = GetAncestor(fg, GA_ROOTOWNER);
                return if !root.is_null() { root } else { fg };
            }
        }
        ptr::null_mut()
    }
}

fn create_message_owner() -> Res<WindowGuard> {
    let cls = to_wide("STATIC");
    let hwnd = unsafe {
        CreateWindowExW(
            0,
            cls.as_ptr(),
            ptr::null(),
            0,
            0,
            0,
            0,
            0,
            HWND_MESSAGE,
            ptr::null_mut(),
            ptr::null_mut(),
            ptr::null_mut(),
        )
    };
    if hwnd.is_null() {
        return Err(loc::tr_platform_owner(crate::ui_lang()).into());
    }
    Ok(WindowGuard(hwnd))
}

fn create_hidden_popup_owner() -> Res<WindowGuard> {
    let cls = to_wide("STATIC");
    let hwnd = unsafe {
        CreateWindowExW(
            0,
            cls.as_ptr(),
            ptr::null(),
            WS_POPUP,
            0,
            0,
            0,
            0,
            ptr::null_mut(),
            ptr::null_mut(),
            ptr::null_mut(),
            ptr::null_mut(),
        )
    };
    if hwnd.is_null() {
        return Err(loc::tr_platform_dialog(crate::ui_lang()).into());
    }
    Ok(WindowGuard(hwnd))
}

fn with_sta<T: Send + 'static, F: FnOnce() -> Res<T> + Send + 'static>(f: F) -> Res<T> {
    struct ComUninit;
    impl Drop for ComUninit {
        fn drop(&mut self) {
            unsafe { CoUninitialize() };
        }
    }

    let hr = unsafe {
        CoInitializeEx(
            ptr::null(),
            COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE,
        )
    };
    if hr == S_OK || hr == S_FALSE {
        let _guard = ComUninit;
        f()
    } else if hr == RPC_E_CHANGED_MODE {
        // Common Item Dialogs and PrintDlgEx require STA; run on a fresh STA thread if caller is MTA.
        std::thread::spawn(move || {
            let hr = unsafe {
                CoInitializeEx(
                    ptr::null(),
                    COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE,
                )
            };
            if hr != S_OK && hr != S_FALSE {
                return Err(loc::tr_platform_sta(
                    crate::ui_lang(),
                    &format!("0x{:08X}", hr as u32),
                ));
            }
            let _guard = ComUninit;
            f()
        })
        .join()
        .map_err(|_| loc::tr_platform_dialog_thread(crate::ui_lang()).to_string())?
    } else {
        Err(loc::tr_platform_com(
            crate::ui_lang(),
            &format!("0x{:08X}", hr as u32),
        ))
    }
}

// ---------------------------------------------------------------------------
// File & Folder Pickers (IFileOpenDialog / IFileSaveDialog)
// ---------------------------------------------------------------------------

fn parse_filter(filter: &str) -> Vec<(String, String)> {
    parse_filter_lang(filter, crate::ui_lang())
}

fn parse_filter_lang(filter: &str, lang: loc::UiLang) -> Vec<(String, String)> {
    let parts: Vec<&str> = filter.split('|').collect();
    let mut specs = Vec::new();
    for pair in parts.chunks_exact(2) {
        let name = pair[0].trim();
        let spec = pair[1].trim();
        if !name.is_empty() && !spec.is_empty() {
            let label = match name {
                "Text" => loc::tr_platform_text(lang),
                "Images" => loc::tr_shell_pictures(lang),
                "All files" => loc::tr_shell_all(lang),
                "Windows icon" => loc::tr_tools_icon(lang),
                _ => name,
            };
            specs.push((label.to_string(), spec.to_string()));
        }
    }
    specs
}

fn first_concrete_ext(spec: &str) -> Option<String> {
    for pattern in spec.split(';') {
        let p = pattern.trim();
        let Some(rest) = p.strip_prefix("*.") else {
            continue;
        };
        if !rest.is_empty() && !rest.contains('*') && !rest.contains('?') {
            return Some(rest.to_ascii_lowercase());
        }
    }
    None
}

fn spec_matches_ext(spec: &str, ext: &str) -> bool {
    spec.split(';').any(|pattern| {
        pattern
            .trim()
            .strip_prefix("*.")
            .is_some_and(|e| e.eq_ignore_ascii_case(ext))
    })
}

/// Returns (1-based filter index, optional default extension without leading dot).
fn resolve_save_defaults(specs: &[(String, String)], default_name: &str) -> (u32, Option<String>) {
    let name_ext = Path::new(default_name)
        .extension()
        .and_then(|e| e.to_str())
        .map(|e| e.trim().to_ascii_lowercase())
        .filter(|e| !e.is_empty() && !e.contains('*') && !e.contains('?'));

    if let Some(ext) = name_ext {
        let idx = specs
            .iter()
            .position(|(_, spec)| spec_matches_ext(spec, &ext))
            .map(|i| (i + 1) as u32)
            .unwrap_or(1);
        return (idx, Some(ext));
    }

    let first_ext = specs.first().and_then(|(_, spec)| first_concrete_ext(spec));
    (1, first_ext)
}

unsafe fn shell_item_path(item: *mut IShellItem) -> Res<PathBuf> {
    let mut raw: *mut u16 = ptr::null_mut();
    let hr = ((*(*item).vtbl).get_display_name)(item, SIGDN_FILESYSPATH, &mut raw);
    if hr < 0 || raw.is_null() {
        return Err(loc::tr_platform_read(
            crate::ui_lang(),
            &format!("0x{:08X}", hr as u32),
        ));
    }
    let _guard = CoTaskMemStr(raw);
    Ok(path_from_wide_ptr(raw))
}

unsafe fn apply_filters(
    dlg: *mut IFileDialog,
    specs: &[(String, String)],
    index_1based: u32,
) -> Res<()> {
    if specs.is_empty() {
        return Ok(());
    }
    let wide: Vec<(Vec<u16>, Vec<u16>)> = specs
        .iter()
        .map(|(n, s)| (to_wide(n), to_wide(s)))
        .collect();
    let native: Vec<ComdlgFilterSpec> = wide
        .iter()
        .map(|(n, s)| ComdlgFilterSpec {
            psz_name: n.as_ptr(),
            psz_spec: s.as_ptr(),
        })
        .collect();
    let hr = ((*(*dlg).vtbl).set_file_types)(dlg, native.len() as u32, native.as_ptr());
    if hr < 0 {
        return Err(loc::tr_platform_filter(
            crate::ui_lang(),
            &format!("0x{:08X}", hr as u32),
        ));
    }
    let idx = index_1based.clamp(1, native.len() as u32);
    let _ = ((*(*dlg).vtbl).set_file_type_index)(dlg, idx);
    Ok(())
}

unsafe fn set_dialog_options(dlg: *mut IFileDialog, add: u32, remove: u32) -> Res<()> {
    let mut opts = 0u32;
    let hr = ((*(*dlg).vtbl).get_options)(dlg, &mut opts);
    if hr < 0 {
        return Err(loc::tr_platform_get_opts(
            crate::ui_lang(),
            &format!("0x{:08X}", hr as u32),
        ));
    }
    let next = (opts & !remove) | add;
    let hr = ((*(*dlg).vtbl).set_options)(dlg, next);
    if hr < 0 {
        return Err(loc::tr_platform_set_opts(
            crate::ui_lang(),
            &format!("0x{:08X}", hr as u32),
        ));
    }
    Ok(())
}

fn run_open_dialog(filter: &str, multi: bool, folder: bool) -> Res<Vec<PathBuf>> {
    let specs = if folder {
        Vec::new()
    } else {
        parse_filter(filter)
    };
    with_sta(move || unsafe {
        let mut raw_dlg: *mut c_void = ptr::null_mut();
        let hr = CoCreateInstance(
            &CLSID_FILE_OPEN_DIALOG,
            ptr::null_mut(),
            CLSCTX_INPROC_SERVER,
            &IID_IFILE_OPEN_DIALOG,
            &mut raw_dlg,
        );
        if hr < 0 || raw_dlg.is_null() {
            return Err(loc::tr_platform_open(
                crate::ui_lang(),
                &format!("0x{:08X}", hr as u32),
            ));
        }
        let open_dlg = ComPtr(raw_dlg as *mut IFileOpenDialog);
        let dlg = open_dlg.as_ptr() as *mut IFileDialog;

        let mut add = FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
        let mut remove = 0u32;
        if folder {
            add |= FOS_PICKFOLDERS;
            remove |= FOS_ALLOWMULTISELECT;
        } else {
            add |= FOS_FILEMUSTEXIST;
            remove |= FOS_PICKFOLDERS;
            if multi {
                add |= FOS_ALLOWMULTISELECT;
            } else {
                remove |= FOS_ALLOWMULTISELECT;
            }
        }
        set_dialog_options(dlg, add, remove)?;
        apply_filters(dlg, &specs, 1)?;

        let owner = active_process_window();
        let hr = ((*(*dlg).vtbl).show)(dlg, owner);
        if hr == HRESULT_CANCELLED {
            return Err(String::new());
        }
        if hr < 0 {
            return Err(loc::tr_platform_dialog_error(
                crate::ui_lang(),
                &format!("0x{:08X}", hr as u32),
            ));
        }

        if multi {
            let mut raw_arr: *mut IShellItemArray = ptr::null_mut();
            let hr = ((*(*open_dlg.as_ptr()).vtbl).get_results)(open_dlg.as_ptr(), &mut raw_arr);
            if hr < 0 || raw_arr.is_null() {
                return Err(loc::tr_platform_files_error(
                    crate::ui_lang(),
                    &format!("0x{:08X}", hr as u32),
                ));
            }
            let arr = ComPtr(raw_arr);
            let mut count = 0u32;
            let hr = ((*(*arr.as_ptr()).vtbl).get_count)(arr.as_ptr(), &mut count);
            if hr < 0 {
                return Err(loc::tr_platform_count(
                    crate::ui_lang(),
                    &format!("0x{:08X}", hr as u32),
                ));
            }
            let mut paths = Vec::with_capacity(count as usize);
            for i in 0..count {
                let mut raw_item: *mut IShellItem = ptr::null_mut();
                let hr = ((*(*arr.as_ptr()).vtbl).get_item_at)(arr.as_ptr(), i, &mut raw_item);
                if hr < 0 || raw_item.is_null() {
                    return Err(loc::tr_platform_access(
                        crate::ui_lang(),
                        &format!("0x{:08X}", hr as u32),
                    ));
                }
                let item = ComPtr(raw_item);
                paths.push(shell_item_path(item.as_ptr())?);
            }
            if paths.is_empty() {
                return Err(String::new());
            }
            Ok(paths)
        } else {
            let mut raw_item: *mut IShellItem = ptr::null_mut();
            let hr = ((*(*dlg).vtbl).get_result)(dlg, &mut raw_item);
            if hr < 0 || raw_item.is_null() {
                return Err(loc::tr_platform_item(
                    crate::ui_lang(),
                    &format!("0x{:08X}", hr as u32),
                ));
            }
            let item = ComPtr(raw_item);
            Ok(vec![shell_item_path(item.as_ptr())?])
        }
    })
}

pub(super) fn pick(filter: &str) -> Res<PathBuf> {
    let mut paths = run_open_dialog(filter, false, false)?;
    paths.pop().ok_or_else(String::new)
}

pub(super) fn pick_many(filter: &str) -> Res<Vec<PathBuf>> {
    run_open_dialog(filter, true, false)
}

pub(super) fn pick_folder() -> Res<PathBuf> {
    let mut paths = run_open_dialog("", false, true)?;
    paths.pop().ok_or_else(String::new)
}

pub(super) fn choose_save(filter: &str, default_name: &str) -> Res<PathBuf> {
    let specs = parse_filter(filter);
    let default_name = default_name.to_string();
    with_sta(move || unsafe {
        let mut raw_dlg: *mut c_void = ptr::null_mut();
        let hr = CoCreateInstance(
            &CLSID_FILE_SAVE_DIALOG,
            ptr::null_mut(),
            CLSCTX_INPROC_SERVER,
            &IID_IFILE_SAVE_DIALOG,
            &mut raw_dlg,
        );
        if hr < 0 || raw_dlg.is_null() {
            return Err(loc::tr_platform_save(
                crate::ui_lang(),
                &format!("0x{:08X}", hr as u32),
            ));
        }
        let save_dlg = ComPtr(raw_dlg as *mut IFileDialog);
        let dlg = save_dlg.as_ptr();

        set_dialog_options(
            dlg,
            FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_OVERWRITEPROMPT,
            FOS_PICKFOLDERS | FOS_ALLOWMULTISELECT,
        )?;

        let (filter_idx, default_ext) = resolve_save_defaults(&specs, &default_name);
        apply_filters(dlg, &specs, filter_idx)?;
        if let Some(ext) = default_ext {
            let ext_w = to_wide(&ext);
            let _ = ((*(*dlg).vtbl).set_default_extension)(dlg, ext_w.as_ptr());
        }

        if !default_name.is_empty() {
            let candidate = Path::new(&default_name);
            let name_only = if let Some(parent) = candidate.parent() {
                if !parent.as_os_str().is_empty() && parent.is_dir() {
                    let parent_w = os_to_wide(parent.as_os_str());
                    let mut raw_folder: *mut c_void = ptr::null_mut();
                    let hr = SHCreateItemFromParsingName(
                        parent_w.as_ptr(),
                        ptr::null_mut(),
                        &IID_ISHELL_ITEM,
                        &mut raw_folder,
                    );
                    if hr >= 0 && !raw_folder.is_null() {
                        let folder_item = ComPtr(raw_folder as *mut IShellItem);
                        let _ = ((*(*dlg).vtbl).set_folder)(dlg, folder_item.as_ptr());
                    }
                    candidate.file_name().unwrap_or(candidate.as_os_str())
                } else {
                    candidate.as_os_str()
                }
            } else {
                candidate.as_os_str()
            };
            let name_w = os_to_wide(name_only);
            let _ = ((*(*dlg).vtbl).set_file_name)(dlg, name_w.as_ptr());
        }

        let owner = active_process_window();
        let hr = ((*(*dlg).vtbl).show)(dlg, owner);
        if hr == HRESULT_CANCELLED {
            return Err(String::new());
        }
        if hr < 0 {
            return Err(loc::tr_platform_save_error(
                crate::ui_lang(),
                &format!("0x{:08X}", hr as u32),
            ));
        }

        let mut raw_item: *mut IShellItem = ptr::null_mut();
        let hr = ((*(*dlg).vtbl).get_result)(dlg, &mut raw_item);
        if hr < 0 || raw_item.is_null() {
            return Err(loc::tr_platform_path(
                crate::ui_lang(),
                &format!("0x{:08X}", hr as u32),
            ));
        }
        let item = ComPtr(raw_item);
        shell_item_path(item.as_ptr())
    })
}

// ---------------------------------------------------------------------------
// System Clipboard (Atomic Win32 publication, contention retries, no OLE)
// ---------------------------------------------------------------------------

trait ClipboardBackend {
    fn open(&mut self, owner: Hwnd) -> bool;
    fn empty(&mut self) -> bool;
    fn set(&mut self, format: u32, data: Hglobal) -> Hglobal;
    fn get(&mut self, format: u32) -> Hglobal;
    fn is_available(&mut self, format: u32) -> bool;
    fn close(&mut self);
    fn register_format(&mut self, name: &str) -> u32;
    fn sleep(&mut self, delay: Duration) {
        std::thread::sleep(delay);
    }
}

struct Win32Clipboard;

impl ClipboardBackend for Win32Clipboard {
    fn open(&mut self, owner: Hwnd) -> bool {
        unsafe { OpenClipboard(owner) != 0 }
    }
    fn empty(&mut self) -> bool {
        unsafe { EmptyClipboard() != 0 }
    }
    fn set(&mut self, format: u32, data: Hglobal) -> Hglobal {
        unsafe { SetClipboardData(format, data) }
    }
    fn get(&mut self, format: u32) -> Hglobal {
        unsafe { GetClipboardData(format) }
    }
    fn is_available(&mut self, format: u32) -> bool {
        format != 0 && unsafe { IsClipboardFormatAvailable(format) != 0 }
    }
    fn close(&mut self) {
        unsafe {
            CloseClipboard();
        }
    }
    fn register_format(&mut self, name: &str) -> u32 {
        let wide = to_wide(name);
        unsafe { RegisterClipboardFormatW(wide.as_ptr()) }
    }
}

fn open_with_retry<B: ClipboardBackend>(backend: &mut B, owner: Hwnd) -> Res<()> {
    let start = Instant::now();
    let mut delay_ms = 25u64;
    loop {
        if backend.open(owner) {
            return Ok(());
        }
        if delay_ms > 400 || start.elapsed().as_millis() as u64 + delay_ms > 1200 {
            return Err(loc::tr_platform_busy(crate::ui_lang()).into());
        }
        backend.sleep(Duration::from_millis(delay_ms));
        delay_ms *= 2;
    }
}

/// Publish all formats in one atomic Win32 clipboard transaction.
/// Every `HGLOBAL` is prepared before opening or clearing the clipboard.
fn publish<B: ClipboardBackend>(backend: &mut B, formats: &[(u32, &[u8])]) -> Res<()> {
    let mut blocks = Vec::with_capacity(formats.len());
    for &(format, bytes) in formats {
        blocks.push((format, GlobalMem::alloc_copy(bytes)?));
    }
    publish_blocks(backend, &mut blocks)
}

fn publish_blocks<B: ClipboardBackend>(
    backend: &mut B,
    blocks: &mut [(u32, GlobalMem)],
) -> Res<()> {
    // EmptyClipboard requires a real owner window; a message-only window suffices even headless.
    let owner = create_message_owner()?;
    open_with_retry(backend, owner.0)?;

    struct CloseGuard<'a, B: ClipboardBackend>(&'a mut B);
    impl<B: ClipboardBackend> Drop for CloseGuard<'_, B> {
        fn drop(&mut self) {
            self.0.close();
        }
    }
    let guard = CloseGuard(backend);

    if !guard.0.empty() {
        return Err(loc::tr_platform_clear(crate::ui_lang()).into());
    }

    let mut copied = false;
    for (format, block) in blocks {
        if *format == 0 {
            continue;
        }
        if !guard.0.set(*format, block.0).is_null() {
            // Ownership transferred to Windows; do not GlobalFree.
            let _ = block.take();
            copied = true;
        }
    }
    if !copied {
        return Err(loc::tr_platform_write(crate::ui_lang()).into());
    }
    Ok(())
}

fn encode_utf16_nul(text: &str) -> Vec<u8> {
    let mut bytes = Vec::with_capacity((text.len() + 1) * 2);
    for unit in text.encode_utf16().chain(std::iter::once(0)) {
        bytes.extend_from_slice(&unit.to_le_bytes());
    }
    bytes
}

fn encode_dropfiles(paths: &[PathBuf]) -> Res<Vec<u8>> {
    let mut wide_bytes = Vec::new();
    let mut count = 0usize;
    for path in paths {
        if path.as_os_str().is_empty() {
            continue;
        }
        for unit in path.as_os_str().encode_wide().chain(std::iter::once(0)) {
            wide_bytes.extend_from_slice(&unit.to_le_bytes());
        }
        count += 1;
    }
    if count == 0 {
        return Err(loc::tr_platform_files(crate::ui_lang()).into());
    }
    wide_bytes.extend_from_slice(&0u16.to_le_bytes()); // double-NUL terminator

    // DROPFILES header: pFiles=20, pt=(0,0), fNC=0, fWide=1.
    let mut drop = vec![0u8; 20 + wide_bytes.len()];
    drop[0..4].copy_from_slice(&20u32.to_le_bytes());
    drop[16..20].copy_from_slice(&1u32.to_le_bytes());
    drop[20..].copy_from_slice(&wide_bytes);
    Ok(drop)
}

fn parse_first_dropfile(bytes: &[u8]) -> Option<PathBuf> {
    if bytes.len() < 20 {
        return None;
    }
    let offset = u32::from_le_bytes(bytes[0..4].try_into().ok()?) as usize;
    let wide = u32::from_le_bytes(bytes[16..20].try_into().ok()?) != 0;
    let payload = bytes.get(offset..)?;
    if wide {
        let mut units = Vec::new();
        for chunk in payload.chunks_exact(2) {
            let u = u16::from_le_bytes([chunk[0], chunk[1]]);
            if u == 0 {
                break;
            }
            units.push(u);
        }
        if units.is_empty() {
            None
        } else {
            Some(PathBuf::from(OsString::from_wide(&units)))
        }
    } else {
        let end = payload
            .iter()
            .position(|&b| b == 0)
            .unwrap_or(payload.len());
        if end == 0 {
            None
        } else {
            Some(PathBuf::from(
                String::from_utf8_lossy(&payload[..end]).into_owned(),
            ))
        }
    }
}

fn copy_text_with<B: ClipboardBackend>(backend: &mut B, text: &str) -> Res<()> {
    let bytes = encode_utf16_nul(text);
    publish(backend, &[(CF_UNICODETEXT, &bytes)])
}

fn copy_image_with<B: ClipboardBackend>(backend: &mut B, img: &RgbaImage) -> Res<()> {
    let (w, h) = img.dimensions();
    if w == 0 || h == 0 {
        return Err(loc::tr_platform_empty(crate::ui_lang()).into());
    }
    let png = crate::encode(crate::PNG, w, h, 92, img.as_raw())
        .ok_or_else(|| loc::tr_platform_encode(crate::ui_lang()).to_string())?;
    publish_image(backend, img, &png)
}

pub(super) fn copy_png(img: &RgbaImage, png: &[u8]) -> Res<()> {
    publish_image(&mut Win32Clipboard, img, png)
}

fn publish_image<B: ClipboardBackend>(backend: &mut B, img: &RgbaImage, png: &[u8]) -> Res<()> {
    let png_fmt = backend.register_format("PNG");
    let primary = GlobalMem::alloc_copy(png)?;
    // Write directly to the memory Windows will own. There is no intermediate
    // RGB image, BMP file header, or extra copy of the finished DIB.
    let (header, stride) = dib_layout(img)?;
    let size = size_of::<BitmapInfoHeader>();
    let dib = GlobalMem::fill(size + header.bi_size_image as usize, |buf| {
        let (fields, pixels) = buf.split_at_mut(size);
        // BITMAPINFOHEADER has no padding (ten explicitly initialized fields).
        unsafe {
            ptr::write_unaligned(fields.as_mut_ptr().cast::<BitmapInfoHeader>(), header);
        }
        fill_dib(img, pixels, stride);
    })?;
    publish_blocks(backend, &mut [(png_fmt, primary), (CF_DIB, dib)])
}

fn copy_files_with<B: ClipboardBackend>(backend: &mut B, paths: &[PathBuf]) -> Res<()> {
    let drop = encode_dropfiles(paths)?;
    publish(backend, &[(CF_HDROP, &drop)])
}

unsafe fn copy_hglobal_bytes(h: Hglobal) -> Option<Vec<u8>> {
    if h.is_null() {
        return None;
    }
    let size = GlobalSize(h);
    if size == 0 || size > MAX_IMAGE_BYTES {
        return None;
    }
    let ptr = GlobalLock(h);
    if ptr.is_null() {
        return None;
    }
    let bytes = std::slice::from_raw_parts(ptr as *const u8, size).to_vec();
    GlobalUnlock(h);
    Some(bytes)
}

fn dib_to_bmp(dib: &[u8]) -> Option<Vec<u8>> {
    if dib.len() < 12 {
        return None;
    }
    let header_size = u32::from_le_bytes(dib[0..4].try_into().ok()?) as usize;
    let pixel_offset = if header_size == 12 {
        let bpp = u16::from_le_bytes(dib[10..12].try_into().ok()?);
        let palette = if bpp > 0 && bpp <= 8 {
            (1usize << bpp).checked_mul(3)?
        } else {
            0
        };
        14usize.checked_add(12)?.checked_add(palette)?
    } else if header_size >= 40 && dib.len() >= header_size {
        let bpp = u16::from_le_bytes(dib[14..16].try_into().ok()?);
        let compression = u32::from_le_bytes(dib[16..20].try_into().ok()?);
        let clr_used = u32::from_le_bytes(dib[32..36].try_into().ok()?) as usize;
        // BITMAPINFOHEADER (40) stores bitfield masks after the header; V2/V3/V4/V5 embed them inside.
        let masks = if header_size == 40 {
            match compression {
                BI_BITFIELDS => 12,
                BI_ALPHABITFIELDS => 16,
                _ => 0,
            }
        } else {
            0
        };
        let palette_entries = if clr_used > 0 {
            clr_used
        } else if bpp > 0 && bpp <= 8 {
            1usize << bpp
        } else {
            0
        };
        let palette_bytes = palette_entries.checked_mul(4)?;
        14usize
            .checked_add(header_size)?
            .checked_add(masks)?
            .checked_add(palette_bytes)?
    } else {
        return None;
    };

    let total_len = 14usize.checked_add(dib.len())?;
    if pixel_offset > total_len || total_len > u32::MAX as usize {
        return None;
    }
    let mut bmp = Vec::with_capacity(total_len);
    bmp.extend_from_slice(b"BM");
    bmp.extend_from_slice(&(total_len as u32).to_le_bytes());
    bmp.extend_from_slice(&0u32.to_le_bytes());
    bmp.extend_from_slice(&(pixel_offset as u32).to_le_bytes());
    bmp.extend_from_slice(dib);
    Some(bmp)
}

fn dib_has_no_alpha_channel(dib: &[u8]) -> bool {
    if dib.len() < 40 {
        return false;
    }
    let header_size = u32::from_le_bytes(dib[0..4].try_into().unwrap_or([0; 4])) as usize;
    let bpp = u16::from_le_bytes(dib[14..16].try_into().unwrap_or([0; 2]));
    let compression = u32::from_le_bytes(dib[16..20].try_into().unwrap_or([0; 4]));
    if bpp != 32 {
        return false;
    }
    if header_size == 40 && compression == BI_RGB {
        return true;
    }
    if header_size >= 56 && dib.len() >= 56 {
        let alpha_mask = u32::from_le_bytes(dib[52..56].try_into().unwrap_or([0; 4]));
        if alpha_mask == 0 {
            return true;
        }
    }
    false
}

fn decode_clipboard_dib(dib: &[u8]) -> Option<RgbaImage> {
    let bmp = dib_to_bmp(dib)?;
    let (w, h, mut rgba) =
        crate::decode(crate::BMP, &bmp).or_else(|| crate::decode(crate::WIC, &bmp))?;
    // Many Win32 apps write 32bpp BI_RGB DIBs with 0 in the unused high byte (BGRX).
    if dib_has_no_alpha_channel(dib) && rgba.chunks_exact(4).all(|px| px[3] == 0) {
        for px in rgba.chunks_exact_mut(4) {
            px[3] = 255;
        }
    }
    RgbaImage::from_raw(w, h, rgba)
}

enum ClipboardPayload {
    Png(Vec<u8>),
    File(PathBuf),
    Dib(Vec<u8>),
}

fn read_clipboard_payload<B: ClipboardBackend>(backend: &mut B) -> Res<ClipboardPayload> {
    let png_fmt = backend.register_format("PNG");
    open_with_retry(backend, ptr::null_mut())?;

    struct CloseGuard<'a, B: ClipboardBackend>(&'a mut B);
    impl<B: ClipboardBackend> Drop for CloseGuard<'_, B> {
        fn drop(&mut self) {
            self.0.close();
        }
    }
    let guard = CloseGuard(backend);

    if png_fmt != 0 && guard.0.is_available(png_fmt) {
        if let Some(bytes) = unsafe { copy_hglobal_bytes(guard.0.get(png_fmt)) } {
            return Ok(ClipboardPayload::Png(bytes));
        }
    }
    if guard.0.is_available(CF_HDROP) {
        if let Some(bytes) = unsafe { copy_hglobal_bytes(guard.0.get(CF_HDROP)) } {
            if let Some(path) = parse_first_dropfile(&bytes) {
                return Ok(ClipboardPayload::File(path));
            }
        }
    }
    for fmt in [CF_DIBV5, CF_DIB] {
        if guard.0.is_available(fmt) {
            if let Some(bytes) = unsafe { copy_hglobal_bytes(guard.0.get(fmt)) } {
                return Ok(ClipboardPayload::Dib(bytes));
            }
        }
    }
    Err(loc::tr_platform_copy(crate::ui_lang()).into())
}

fn decode_image_bytes(bytes: &[u8]) -> Res<RgbaImage> {
    let (w, h, rgba) = crate::decode(crate::AUTO, bytes)
        .ok_or_else(|| loc::tr_platform_corrupt(crate::ui_lang()).to_string())?;
    RgbaImage::from_raw(w, h, rgba)
        .ok_or_else(|| loc::tr_platform_buffer(crate::ui_lang()).to_string())
}

fn clipboard_image_with<B: ClipboardBackend>(backend: &mut B) -> Res<RgbaImage> {
    // Copy raw bytes and release the OS clipboard lock before decoding or reading disk files.
    match read_clipboard_payload(backend)? {
        ClipboardPayload::Png(bytes) => decode_image_bytes(&bytes),
        ClipboardPayload::File(path) => {
            let meta = std::fs::metadata(&path).map_err(|e| e.to_string())?;
            if meta.len() as usize > MAX_IMAGE_BYTES {
                return Err(loc::tr_platform_limit(crate::ui_lang()).into());
            }
            let bytes = std::fs::read(&path).map_err(|e| e.to_string())?;
            decode_image_bytes(&bytes)
        }
        ClipboardPayload::Dib(bytes) => decode_clipboard_dib(&bytes)
            .ok_or_else(|| loc::tr_platform_decode(crate::ui_lang()).to_string()),
    }
}

pub(super) fn copy_text(text: &str) -> Res<()> {
    copy_text_with(&mut Win32Clipboard, text)
}

pub(super) fn copy_image(img: &RgbaImage) -> Res<()> {
    copy_image_with(&mut Win32Clipboard, img)
}

pub(super) fn clipboard_image() -> Res<RgbaImage> {
    clipboard_image_with(&mut Win32Clipboard)
}

pub(super) fn copy_files(paths: &[PathBuf]) -> Res<()> {
    copy_files_with(&mut Win32Clipboard, paths)
}

// ---------------------------------------------------------------------------
// System Printing (PrintDlgExW + GDI StretchDIBits)
// ---------------------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct PageMetrics {
    horz_res: i32,
    vert_res: i32,
    dpi_x: i32,
    dpi_y: i32,
    phys_w: i32,
    phys_h: i32,
    off_x: i32,
    off_y: i32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct PrintRect {
    x: i32,
    y: i32,
    w: i32,
    h: i32,
}

fn compute_print_rect(img_w: u32, img_h: u32, page: PageMetrics) -> Option<PrintRect> {
    if img_w == 0 || img_h == 0 || page.horz_res <= 0 || page.vert_res <= 0 {
        return None;
    }
    let dpi_x = if page.dpi_x > 0 {
        page.dpi_x as f64
    } else {
        96.0
    };
    let dpi_y = if page.dpi_y > 0 {
        page.dpi_y as f64
    } else {
        dpi_x
    };

    // Apply a 0.5-inch page margin when the physical page is large enough; otherwise use full printable area.
    let (area_x, area_y, area_w, area_h) = if page.phys_w > 0 && page.phys_h > 0 {
        let margin_x = (0.5 * dpi_x).round() as i32;
        let margin_y = (0.5 * dpi_y).round() as i32;
        let left = (margin_x - page.off_x).max(0);
        let right = (page.phys_w - margin_x - page.off_x).min(page.horz_res);
        let top = (margin_y - page.off_y).max(0);
        let bottom = (page.phys_h - margin_y - page.off_y).min(page.vert_res);
        if right > left && bottom > top {
            (left, top, right - left, bottom - top)
        } else {
            (0, 0, page.horz_res, page.vert_res)
        }
    } else {
        (0, 0, page.horz_res, page.vert_res)
    };

    // Scale in physical inches so aspect ratio stays exact even on non-square printer DPI.
    let img_wf = f64::from(img_w);
    let img_hf = f64::from(img_h);
    let scale = (f64::from(area_w) / (img_wf * dpi_x)).min(f64::from(area_h) / (img_hf * dpi_y));
    let dst_w = (img_wf * dpi_x * scale).round().max(1.0) as i32;
    let dst_h = (img_hf * dpi_y * scale).round().max(1.0) as i32;
    let dst_x = area_x + (area_w - dst_w) / 2;
    let dst_y = area_y + (area_h - dst_h) / 2;
    Some(PrintRect {
        x: dst_x,
        y: dst_y,
        w: dst_w,
        h: dst_h,
    })
}

/// Convert straight RGBA8 into a bottom-up 24bpp BGR DIB flattened onto white paper.
fn dib_layout(img: &RgbaImage) -> Res<(BitmapInfoHeader, usize)> {
    let (w, h) = img.dimensions();
    if w == 0 || h == 0 {
        return Err(loc::tr_platform_empty(crate::ui_lang()).into());
    }
    let w_usize = w as usize;
    let h_usize = h as usize;
    let stride = w_usize
        .checked_mul(3)
        .and_then(|n| n.checked_add(3))
        .map(|n| n & !3)
        .ok_or_else(|| loc::tr_platform_overflow(crate::ui_lang()).to_string())?;
    let total = stride
        .checked_mul(h_usize)
        .filter(|&n| n <= u32::MAX as usize)
        .ok_or_else(|| loc::tr_platform_large(crate::ui_lang()).to_string())?;
    let header = BitmapInfoHeader {
        bi_size: size_of::<BitmapInfoHeader>() as u32,
        bi_width: w as i32,
        bi_height: h as i32,
        bi_planes: 1,
        bi_bit_count: 24,
        bi_compression: BI_RGB,
        bi_size_image: total as u32,
        bi_x_pels_per_meter: 0,
        bi_y_pels_per_meter: 0,
        bi_clr_used: 0,
        bi_clr_important: 0,
    };
    Ok((header, stride))
}

fn fill_dib(img: &RgbaImage, pixels: &mut [u8], stride: usize) {
    let (w_usize, h_usize) = (img.width() as usize, img.height() as usize);
    let src = img.as_raw();
    for y in 0..h_usize {
        let src_row = &src[y * w_usize * 4..(y + 1) * w_usize * 4];
        let dst_row = &mut pixels[(h_usize - 1 - y) * stride..][..w_usize * 3];
        for (px, dst) in src_row.chunks_exact(4).zip(dst_row.chunks_exact_mut(3)) {
            let a = u16::from(px[3]);
            let (r, g, b) = if a == 255 {
                (px[0], px[1], px[2])
            } else if a == 0 {
                (255, 255, 255)
            } else {
                let inv = 255 - a;
                (
                    ((u16::from(px[0]) * a + 255 * inv + 127) / 255) as u8,
                    ((u16::from(px[1]) * a + 255 * inv + 127) / 255) as u8,
                    ((u16::from(px[2]) * a + 255 * inv + 127) / 255) as u8,
                )
            };
            dst[0] = b;
            dst[1] = g;
            dst[2] = r;
        }
    }
}

fn rgba_to_print_dib24(img: &RgbaImage) -> Res<(BitmapInfoHeader, Vec<u8>)> {
    let (header, stride) = dib_layout(img)?;
    let mut pixels = vec![0; header.bi_size_image as usize];
    fill_dib(img, &mut pixels, stride);
    Ok((header, pixels))
}

pub(super) fn print_image(img: &RgbaImage) -> Res<()> {
    let (header, pixels) = rgba_to_print_dib24(img)?;
    let (img_w, img_h) = img.dimensions();

    with_sta(move || unsafe {
        let existing_owner = active_process_window();
        let _temp_owner = if existing_owner.is_null() {
            Some(create_hidden_popup_owner()?)
        } else {
            None
        };
        let owner = _temp_owner.as_ref().map_or(existing_owner, |w| w.0);

        let mut pd: PrintDlgExW = zeroed();
        pd.l_struct_size = size_of::<PrintDlgExW>() as u32;
        pd.hwnd_owner = owner;
        pd.flags = PD_RETURNDC
            | PD_NOPAGENUMS
            | PD_NOSELECTION
            | PD_NOCURRENTPAGE
            | PD_USEDEVMODECOPIESANDCOLLATE;
        pd.n_min_page = 1;
        pd.n_max_page = 1;
        pd.n_copies = 1;
        pd.n_start_page = START_PAGE_GENERAL;

        let hr = PrintDlgExW(&mut pd);
        let _dev_mode = GlobalMem(pd.h_dev_mode);
        let _dev_names = GlobalMem(pd.h_dev_names);
        let dc = DcGuard(pd.h_dc);

        if hr < 0 {
            return Err(loc::tr_platform_print(
                crate::ui_lang(),
                &format!("0x{:08X}", hr as u32),
            ));
        }
        if pd.dw_result_action != PD_RESULT_PRINT {
            return Err(String::new());
        }
        if dc.0.is_null() {
            return Err(loc::tr_platform_printer(crate::ui_lang()).into());
        }

        let metrics = PageMetrics {
            horz_res: GetDeviceCaps(dc.0, HORZRES),
            vert_res: GetDeviceCaps(dc.0, VERTRES),
            dpi_x: GetDeviceCaps(dc.0, LOGPIXELSX),
            dpi_y: GetDeviceCaps(dc.0, LOGPIXELSY),
            phys_w: GetDeviceCaps(dc.0, PHYSICALWIDTH),
            phys_h: GetDeviceCaps(dc.0, PHYSICALHEIGHT),
            off_x: GetDeviceCaps(dc.0, PHYSICALOFFSETX),
            off_y: GetDeviceCaps(dc.0, PHYSICALOFFSETY),
        };
        let rect = compute_print_rect(img_w, img_h, metrics)
            .ok_or_else(|| loc::tr_platform_page(crate::ui_lang()).to_string())?;

        let doc_name = to_wide(loc::tr_platform_doc(crate::ui_lang()));
        let doc_info = DocInfoW {
            cb_size: size_of::<DocInfoW>() as i32,
            lpsz_doc_name: doc_name.as_ptr(),
            lpsz_output: ptr::null(),
            lpsz_datatype: ptr::null(),
            fw_type: 0,
        };
        if StartDocW(dc.0, &doc_info) <= 0 {
            return Err(loc::tr_platform_job_start(crate::ui_lang()).into());
        }

        struct PrintJobGuard(Hdc, bool);
        impl Drop for PrintJobGuard {
            fn drop(&mut self) {
                if self.1 {
                    unsafe { AbortDoc(self.0) };
                }
            }
        }
        let mut job = PrintJobGuard(dc.0, true);

        let copies = pd.n_copies.max(1);
        for _ in 0..copies {
            if StartPage(dc.0) <= 0 {
                return Err(loc::tr_platform_page_start(crate::ui_lang()).into());
            }
            SetStretchBltMode(dc.0, HALFTONE);
            SetBrushOrgEx(dc.0, 0, 0, ptr::null_mut());
            let drawn = StretchDIBits(
                dc.0,
                rect.x,
                rect.y,
                rect.w,
                rect.h,
                0,
                0,
                img_w as i32,
                img_h as i32,
                pixels.as_ptr() as *const c_void,
                &header,
                DIB_RGB_COLORS,
                SRCCOPY,
            );
            if drawn == GDI_ERROR || drawn <= 0 {
                return Err(loc::tr_platform_render(crate::ui_lang()).into());
            }
            if EndPage(dc.0) <= 0 {
                return Err(loc::tr_platform_page_end(crate::ui_lang()).into());
            }
        }

        job.1 = false;
        if EndDoc(dc.0) <= 0 {
            return Err(loc::tr_platform_job_end(crate::ui_lang()).into());
        }
        Ok(())
    })
}

// ---------------------------------------------------------------------------
// Headless unit tests (no real clipboard writes, no visible windows/focus)
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashMap;

    const MOCK_PNG_FMT: u32 = 0xC123;

    struct MockClipboard {
        opens: usize,
        clears: usize,
        closes: usize,
        busy_attempts: usize,
        reject_dib: bool,
        fail_empty: bool,
        sleeps: Vec<Duration>,
        formats: HashMap<u32, Vec<u8>>,
        live_handles: Vec<GlobalMem>,
    }

    impl MockClipboard {
        fn new() -> Self {
            Self {
                opens: 0,
                clears: 0,
                closes: 0,
                busy_attempts: 0,
                reject_dib: false,
                fail_empty: false,
                sleeps: Vec::new(),
                formats: HashMap::new(),
                live_handles: Vec::new(),
            }
        }

        fn insert_raw(&mut self, fmt: u32, bytes: Vec<u8>) {
            self.formats.insert(fmt, bytes);
        }
    }

    impl ClipboardBackend for MockClipboard {
        fn open(&mut self, owner: Hwnd) -> bool {
            assert_eq!(self.closes, 0, "Do not reopen clipboard after closing");
            let _ = owner;
            self.opens += 1;
            self.opens > self.busy_attempts
        }
        fn empty(&mut self) -> bool {
            if self.fail_empty {
                return false;
            }
            self.clears += 1;
            self.formats.clear();
            self.clears == 1
        }
        fn set(&mut self, format: u32, data: Hglobal) -> Hglobal {
            assert_eq!(self.clears, 1, "Must clear before writing");
            assert_eq!(self.closes, 0, "Must write while holding clipboard");
            if self.reject_dib && format == CF_DIB {
                return ptr::null_mut();
            }
            let bytes = unsafe { copy_hglobal_bytes(data).expect("valid HGLOBAL") };
            unsafe { GlobalFree(data) };
            self.formats.insert(format, bytes);
            data
        }
        fn get(&mut self, format: u32) -> Hglobal {
            let Some(bytes) = self.formats.get(&format) else {
                return ptr::null_mut();
            };
            let mem = GlobalMem::alloc_copy(bytes).unwrap();
            let handle = mem.0;
            self.live_handles.push(mem);
            handle
        }
        fn is_available(&mut self, format: u32) -> bool {
            self.formats.contains_key(&format)
        }
        fn close(&mut self) {
            self.closes += 1;
        }
        fn register_format(&mut self, name: &str) -> u32 {
            if name == "PNG" {
                MOCK_PNG_FMT
            } else {
                0
            }
        }
        fn sleep(&mut self, delay: Duration) {
            self.sleeps.push(delay);
        }
    }

    #[test]
    fn win32_struct_sizes_match_sdk() {
        assert_eq!(size_of::<BitmapInfoHeader>(), 40);
        #[cfg(target_pointer_width = "64")]
        {
            assert_eq!(size_of::<PrintDlgExW>(), 136);
            assert_eq!(size_of::<DocInfoW>(), 40);
            assert_eq!(size_of::<ComdlgFilterSpec>(), 16);
        }
    }

    #[test]
    fn filter_parsing_and_save_defaults() {
        let input = "Images|*.png;*.jpg|SVG|*.svg|All files|*.*";
        let specs = parse_filter_lang(input, loc::UiLang::En);
        let ru = parse_filter_lang(input, loc::UiLang::Ru);
        assert_eq!(ru[0].0, "Изображения");
        assert_eq!(ru[2].0, "Все файлы");
        assert_eq!(ru.len(), specs.len());
        for (localized, original) in ru.iter().zip(&specs) {
            assert_eq!(localized.1, original.1);
        }
        assert_eq!(
            resolve_save_defaults(&ru, "Фото.svg"),
            (2, Some("svg".into()))
        );
        assert_eq!(
            specs,
            vec![
                ("Images".to_string(), "*.png;*.jpg".to_string()),
                ("SVG".to_string(), "*.svg".to_string()),
                ("All files".to_string(), "*.*".to_string()),
            ]
        );
        assert!(parse_filter("").is_empty());
        assert!(parse_filter("OrphanOnly").is_empty());

        assert_eq!(
            resolve_save_defaults(&specs, "shot.svg"),
            (2, Some("svg".into()))
        );
        assert_eq!(
            resolve_save_defaults(&specs, "shot.JPG"),
            (1, Some("jpg".into()))
        );
        assert_eq!(
            resolve_save_defaults(&specs, "untitled"),
            (1, Some("png".into()))
        );
        assert_eq!(
            resolve_save_defaults(&[("All".into(), "*.*".into())], "untitled"),
            (1, None)
        );
    }

    #[test]
    fn atomic_clipboard_image_publish_retries_and_fallback() {
        // 13x9 image with straight semi-transparent alpha.
        let mut img = RgbaImage::new(13, 9);
        for (x, y, px) in img.enumerate_pixels_mut() {
            *px = image::Rgba([200, 90, 30, if (x + y) % 2 == 0 { 128 } else { 0 }]);
        }

        let mut mock = MockClipboard::new();
        mock.busy_attempts = 2;
        copy_image_with(&mut mock, &img).unwrap();
        assert_eq!(mock.opens, 3);
        assert_eq!(mock.clears, 1);
        assert_eq!(mock.closes, 1);
        assert_eq!(
            mock.sleeps,
            vec![Duration::from_millis(25), Duration::from_millis(50)]
        );

        // PNG payload preserves exact straight RGBA alpha.
        let png = mock.formats.get(&MOCK_PNG_FMT).unwrap();
        let decoded = decode_image_bytes(png).unwrap();
        assert_eq!(decoded.dimensions(), img.dimensions());
        assert_eq!(decoded.as_raw(), img.as_raw());

        // CF_DIB starts at 40-byte BITMAPINFOHEADER with exact width/height.
        let dib = mock.formats.get(&CF_DIB).unwrap();
        assert_eq!(u32::from_le_bytes(dib[0..4].try_into().unwrap()), 40);
        assert_eq!(i32::from_le_bytes(dib[4..8].try_into().unwrap()), 13);
        assert_eq!(i32::from_le_bytes(dib[8..12].try_into().unwrap()), 9);

        // Fallback format failure still succeeds if PNG succeeded.
        let mut mock_reject = MockClipboard::new();
        mock_reject.reject_dib = true;
        copy_image_with(&mut mock_reject, &img).unwrap();
        assert!(mock_reject.formats.contains_key(&MOCK_PNG_FMT));
        assert!(!mock_reject.formats.contains_key(&CF_DIB));
        assert_eq!(mock_reject.closes, 1);

        // Persistent contention fails cleanly without clearing or closing another owner's clipboard.
        let mut mock_busy = MockClipboard::new();
        mock_busy.busy_attempts = 100;
        let err = copy_image_with(&mut mock_busy, &img).unwrap_err();
        assert_eq!(err, loc::tr_platform_busy(crate::ui_lang()));
        assert_eq!(mock_busy.clears, 0);
        assert_eq!(mock_busy.closes, 0);
        assert_eq!(
            mock_busy.sleeps,
            vec![
                Duration::from_millis(25),
                Duration::from_millis(50),
                Duration::from_millis(100),
                Duration::from_millis(200),
                Duration::from_millis(400),
            ]
        );
    }

    #[test]
    fn empty_unicode_text_allows_image_preview() {
        let mut mock = MockClipboard::new();
        mock.insert_raw(CF_UNICODETEXT, vec![0, 0, 65, 0]);
        assert_eq!(clipboard_text_with(&mut mock).unwrap(), None);
        assert_eq!(mock.closes, 1);
    }

    #[test]
    fn clipboard_text_and_files_encoding() {
        let mut mock = MockClipboard::new();
        copy_text_with(&mut mock, "Привет").unwrap();
        let raw = mock.formats.get(&CF_UNICODETEXT).unwrap();
        let units: Vec<u16> = raw
            .chunks_exact(2)
            .map(|c| u16::from_le_bytes([c[0], c[1]]))
            .collect();
        assert_eq!(units, "Привет\0".encode_utf16().collect::<Vec<_>>());

        let mut mock_files = MockClipboard::new();
        let p1 = PathBuf::from(r"C:\Фото\1.png");
        let p2 = PathBuf::from(r"C:\Фото\2.jpg");
        copy_files_with(&mut mock_files, &[p1.clone(), p2.clone()]).unwrap();
        let drop = mock_files.formats.get(&CF_HDROP).unwrap();
        assert_eq!(u32::from_le_bytes(drop[0..4].try_into().unwrap()), 20);
        assert_eq!(u32::from_le_bytes(drop[16..20].try_into().unwrap()), 1);
        let expected: Vec<u16> = format!("{}\0{}\0\0", p1.display(), p2.display())
            .encode_utf16()
            .collect();
        let actual: Vec<u16> = drop[20..]
            .chunks_exact(2)
            .map(|c| u16::from_le_bytes([c[0], c[1]]))
            .collect();
        assert_eq!(actual, expected);
        assert_eq!(parse_first_dropfile(drop), Some(p1));

        let mut video = MockClipboard::new();
        let clip = PathBuf::from(r"C:\Видео\Запись 1.mp4");
        copy_files_with(&mut video, std::slice::from_ref(&clip)).unwrap();
        assert_eq!(parse_first_dropfile(&video.formats[&CF_HDROP]), Some(clip));
        assert!(!video.formats.contains_key(&CF_UNICODETEXT));

        let mut mock_empty = MockClipboard::new();
        assert!(copy_files_with(&mut mock_empty, &[]).is_err());
        assert_eq!(mock_empty.opens, 0);
    }

    #[test]
    fn share_capture_png_and_publish_padded_dib() {
        let img = RgbaImage::from_fn(7, 3, |x, y| {
            image::Rgba([x as u8 * 21, y as u8 * 60, 51, if x == 0 { 0 } else { 255 }])
        });
        let png = crate::encode_png(7, 3, &img).unwrap();
        let mut mock = MockClipboard::new();
        publish_image(&mut mock, &img, &png).unwrap();
        assert_eq!(&mock.formats[&MOCK_PNG_FMT][..png.len()], &png);
        let bitmap = decode_clipboard_dib(&mock.formats[&CF_DIB]).unwrap();
        assert_eq!(bitmap.dimensions(), img.dimensions());
        for (x, y, p) in bitmap.enumerate_pixels() {
            let expected = if x == 0 {
                image::Rgba([255; 4])
            } else {
                img[(x, y)]
            };
            assert_eq!(*p, expected);
        }
        assert_eq!((mock.opens, mock.clears, mock.closes), (1, 1, 1));
    }

    #[test]
    fn clipboard_image_reads_png_dib_and_hdrop_without_os_clipboard() {
        // 1. Lossless PNG with alpha (plus simulated GlobalSize trailing zero padding).
        let mut img = RgbaImage::new(4, 3);
        img.put_pixel(0, 0, image::Rgba([12, 34, 56, 77]));
        img.put_pixel(3, 2, image::Rgba([200, 150, 100, 255]));
        let mut png = crate::encode(crate::PNG, 4, 3, 92, img.as_raw()).unwrap();
        png.extend_from_slice(&[0u8; 12]); // simulate GlobalAlloc granularity padding

        let mut mock = MockClipboard::new();
        mock.busy_attempts = 1;
        mock.insert_raw(MOCK_PNG_FMT, png);
        let read = clipboard_image_with(&mut mock).unwrap();
        assert_eq!(read.as_raw(), img.as_raw());
        assert_eq!(mock.closes, 1);

        // 2. CF_DIB fallback (24bpp BMP without 14-byte header).
        let bmp = crate::encode(crate::BMP, 4, 3, 92, img.as_raw()).unwrap();
        let mut mock_dib = MockClipboard::new();
        mock_dib.insert_raw(CF_DIB, bmp[14..].to_vec());
        let dib_img = clipboard_image_with(&mut mock_dib).unwrap();
        assert_eq!(dib_img.dimensions(), (4, 3));
        assert_eq!(dib_img.get_pixel(3, 2).0, [200, 150, 100, 255]);

        // 3. 32bpp BI_RGB CF_DIB with zeroed unused alpha byte -> opaque alpha fixup.
        let mut dib32 = vec![0u8; 40 + 4];
        dib32[0..4].copy_from_slice(&40u32.to_le_bytes());
        dib32[4..8].copy_from_slice(&1i32.to_le_bytes());
        dib32[8..12].copy_from_slice(&1i32.to_le_bytes());
        dib32[12..14].copy_from_slice(&1u16.to_le_bytes());
        dib32[14..16].copy_from_slice(&32u16.to_le_bytes());
        dib32[40..44].copy_from_slice(&[10, 20, 30, 0]); // BGRX
        let fixed = decode_clipboard_dib(&dib32).unwrap();
        assert_eq!(fixed.get_pixel(0, 0).0, [30, 20, 10, 255]);

        // 4. CF_HDROP referencing a temporary PNG file.
        let tmp =
            std::env::temp_dir().join(format!("picarina-platform-test-{}.png", std::process::id()));
        let clean_png = crate::encode(crate::PNG, 4, 3, 92, img.as_raw()).unwrap();
        std::fs::write(&tmp, &clean_png).unwrap();
        let drop = encode_dropfiles(&[tmp.clone()]).unwrap();
        let mut mock_hdrop = MockClipboard::new();
        mock_hdrop.insert_raw(CF_HDROP, drop);
        let from_file = clipboard_image_with(&mut mock_hdrop).unwrap();
        let _ = std::fs::remove_file(&tmp);
        assert_eq!(from_file.as_raw(), img.as_raw());

        // 5. Empty clipboard returns expected error message.
        let mut mock_none = MockClipboard::new();
        let err = clipboard_image_with(&mut mock_none).unwrap_err();
        assert_eq!(err, loc::tr_platform_copy(crate::ui_lang()));
    }

    #[test]
    fn print_layout_and_dib24_conversion() {
        // 8.5x11" page at 600 DPI with 0.25" hardware margins -> 7.5x10" (4500x6000 px) target area.
        let page = PageMetrics {
            horz_res: 4800,
            vert_res: 6300,
            dpi_x: 600,
            dpi_y: 600,
            phys_w: 5100,
            phys_h: 6600,
            off_x: 150,
            off_y: 150,
        };
        let rect = compute_print_rect(2000, 1000, page).unwrap();
        assert_eq!(
            rect,
            PrintRect {
                x: 150,
                y: 2025,
                w: 4500,
                h: 2250
            }
        );

        // Non-square DPI (600x300): square image must take twice as many X device pixels as Y.
        let nonsquare = PageMetrics {
            horz_res: 4800,
            vert_res: 3150,
            dpi_x: 600,
            dpi_y: 300,
            phys_w: 5100,
            phys_h: 3300,
            off_x: 150,
            off_y: 75,
        };
        let sq = compute_print_rect(100, 100, nonsquare).unwrap();
        assert_eq!(sq.w, sq.h * 2);

        // 3x2 image checks 4-byte row padding (3*3=9 -> 12 bytes/row), white flattening, and bottom-up order.
        let mut img = RgbaImage::new(3, 2);
        img.put_pixel(0, 0, image::Rgba([200, 40, 20, 128])); // top-left semi-transparent
        img.put_pixel(2, 1, image::Rgba([10, 20, 30, 0])); // bottom-right transparent -> white
        let (hdr, buf) = rgba_to_print_dib24(&img).unwrap();
        assert_eq!(hdr.bi_width, 3);
        assert_eq!(hdr.bi_height, 2);
        assert_eq!(hdr.bi_bit_count, 24);
        assert_eq!(buf.len(), 24);
        // Bottom row (y=1) is stored first in bottom-up DIB: pixel (2,1) at offset 6..9 is white.
        assert_eq!(&buf[6..9], &[255, 255, 255]);
        // Top row (y=0) is stored second at offset 12: pixel (0,0) blended onto white in BGR order.
        assert_eq!(&buf[12..15], &[137, 147, 227]);
    }
}

pub(super) fn clipboard_text() -> Res<Option<String>> {
    clipboard_text_with(&mut Win32Clipboard)
}

fn clipboard_text_with<B: ClipboardBackend>(clipboard: &mut B) -> Res<Option<String>> {
    open_with_retry(clipboard, ptr::null_mut())?;
    let bytes = unsafe { copy_hglobal_bytes(clipboard.get(CF_UNICODETEXT)) };
    clipboard.close();
    let Some(bytes) = bytes else { return Ok(None) };
    let words = bytes
        .chunks_exact(2)
        .map(|c| u16::from_le_bytes([c[0], c[1]]))
        .take_while(|c| *c != 0)
        .collect::<Vec<_>>();
    Ok((!words.is_empty()).then(|| String::from_utf16_lossy(&words)))
}
