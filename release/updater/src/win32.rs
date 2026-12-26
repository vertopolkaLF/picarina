use std::ffi::{c_void, OsStr, OsString};
use std::io::{self, Write};
use std::os::windows::ffi::{OsStrExt, OsStringExt};
use std::path::{Path, PathBuf};
use std::ptr;

type HKEY = *mut c_void;
type HANDLE = *mut c_void;
type HINTERNET = *mut c_void;

const HKEY_CURRENT_USER: HKEY = (0x8000_0001u32 as i32 as isize) as HKEY;

const ERROR_SUCCESS: i32 = 0;
const ERROR_FILE_NOT_FOUND: i32 = 2;

const KEY_READ: u32 = 0x0002_0019;
const KEY_WRITE: u32 = 0x0002_0006;
const KEY_WOW64_64KEY: u32 = 0x0100;
const REG_SZ: u32 = 1;

const INVALID_FILE_ATTRIBUTES: u32 = 0xFFFF_FFFF;
const FILE_ATTRIBUTE_DIRECTORY: u32 = 0x0000_0010;
const FILE_ATTRIBUTE_REPARSE_POINT: u32 = 0x0000_0400;

const REPLACEFILE_IGNORE_MERGE_ERRORS: u32 = 0x0000_0002;
const MOVEFILE_REPLACE_EXISTING: u32 = 0x0000_0001;

const PROCESS_QUERY_LIMITED_INFORMATION: u32 = 0x1000;
const SYNCHRONIZE: u32 = 0x0010_0000;
const WAIT_OBJECT_0: u32 = 0;

const CSTR_EQUAL: i32 = 2;

const BCRYPT_USE_SYSTEM_PREFERRED_RNG: u32 = 0x0000_0002;

const INTERNET_SCHEME_HTTPS: i32 = 2;
const WINHTTP_FLAG_SECURE: u32 = 0x0080_0000;
const WINHTTP_ACCESS_TYPE_DEFAULT_PROXY: u32 = 0;
const WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY: u32 = 4;
const WINHTTP_OPTION_URL: u32 = 34;
const WINHTTP_OPTION_SECURE_PROTOCOLS: u32 = 84;
const WINHTTP_OPTION_REDIRECT_POLICY: u32 = 88;
const WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP: u32 = 1;
const WINHTTP_QUERY_CONTENT_LENGTH: u32 = 5;
const WINHTTP_QUERY_STATUS_CODE: u32 = 19;
const WINHTTP_QUERY_FLAG_NUMBER: u32 = 0x2000_0000;
const WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2: u32 = 0x0000_0800;
const WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3: u32 = 0x0000_2000;

pub const CREATE_NO_WINDOW: u32 = 0x0800_0000;

#[repr(C)]
struct UrlComponentsW {
    dw_struct_size: u32,
    lpsz_scheme: *mut u16,
    dw_scheme_length: u32,
    n_scheme: i32,
    lpsz_host_name: *mut u16,
    dw_host_name_length: u32,
    n_port: u16,
    lpsz_user_name: *mut u16,
    dw_user_name_length: u32,
    lpsz_password: *mut u16,
    dw_password_length: u32,
    lpsz_url_path: *mut u16,
    dw_url_path_length: u32,
    lpsz_extra_info: *mut u16,
    dw_extra_info_length: u32,
}

#[link(name = "kernel32")]
extern "system" {
    fn GetFullPathNameW(
        lp_file_name: *const u16,
        n_buffer_length: u32,
        lp_buffer: *mut u16,
        lp_file_part: *mut *mut u16,
    ) -> u32;
    fn CompareStringOrdinal(
        lp_string1: *const u16,
        cch_count1: i32,
        lp_string2: *const u16,
        cch_count2: i32,
        b_ignore_case: i32,
    ) -> i32;
    fn GetFileAttributesW(lp_file_name: *const u16) -> u32;
    fn ReplaceFileW(
        lp_replaced_file_name: *const u16,
        lp_replacement_file_name: *const u16,
        lp_backup_file_name: *const u16,
        dw_replace_flags: u32,
        lp_exclude: *mut c_void,
        lp_reserved: *mut c_void,
    ) -> i32;
    fn MoveFileExW(
        lp_existing_file_name: *const u16,
        lp_new_file_name: *const u16,
        dw_flags: u32,
    ) -> i32;
    fn OpenProcess(dw_desired_access: u32, b_inherit_handle: i32, dw_process_id: u32) -> HANDLE;
    fn QueryFullProcessImageNameW(
        h_process: HANDLE,
        dw_flags: u32,
        lp_exe_name: *mut u16,
        lpdw_size: *mut u32,
    ) -> i32;
    fn WaitForSingleObject(h_handle: HANDLE, dw_milliseconds: u32) -> u32;
    fn CloseHandle(h_object: HANDLE) -> i32;
}

#[link(name = "advapi32")]
extern "system" {
    fn RegOpenKeyExW(
        h_key: HKEY,
        lp_sub_key: *const u16,
        ul_options: u32,
        sam_desired: u32,
        phk_result: *mut HKEY,
    ) -> i32;
    fn RegQueryValueExW(
        h_key: HKEY,
        lp_value_name: *const u16,
        lp_reserved: *mut u32,
        lp_type: *mut u32,
        lp_data: *mut u8,
        lpcb_data: *mut u32,
    ) -> i32;
    fn RegSetValueExW(
        h_key: HKEY,
        lp_value_name: *const u16,
        reserved: u32,
        dw_type: u32,
        lp_data: *const u8,
        cb_data: u32,
    ) -> i32;
    fn RegDeleteValueW(h_key: HKEY, lp_value_name: *const u16) -> i32;
    fn RegCloseKey(h_key: HKEY) -> i32;
    #[cfg(test)]
    fn RegCreateKeyExW(
        h_key: HKEY,
        lp_sub_key: *const u16,
        reserved: u32,
        lp_class: *const u16,
        dw_options: u32,
        sam_desired: u32,
        lp_security_attributes: *const c_void,
        phk_result: *mut HKEY,
        lpdw_disposition: *mut u32,
    ) -> i32;
    #[cfg(test)]
    fn RegDeleteTreeW(h_key: HKEY, lp_sub_key: *const u16) -> i32;
}

#[link(name = "bcrypt")]
extern "system" {
    fn BCryptGenRandom(
        h_algorithm: *mut c_void,
        pb_buffer: *mut u8,
        cb_buffer: u32,
        dw_flags: u32,
    ) -> i32;
}

#[link(name = "winhttp")]
extern "system" {
    fn WinHttpCrackUrl(
        pwsz_url: *const u16,
        dw_url_length: u32,
        dw_flags: u32,
        lp_url_components: *mut UrlComponentsW,
    ) -> i32;
    fn WinHttpOpen(
        psz_agent_w: *const u16,
        dw_access_type: u32,
        psz_proxy_w: *const u16,
        psz_proxy_bypass_w: *const u16,
        dw_flags: u32,
    ) -> HINTERNET;
    fn WinHttpSetTimeouts(
        h_internet: HINTERNET,
        n_resolve_timeout: i32,
        n_connect_timeout: i32,
        n_send_timeout: i32,
        n_receive_timeout: i32,
    ) -> i32;
    fn WinHttpSetOption(
        h_internet: HINTERNET,
        dw_option: u32,
        lp_buffer: *const c_void,
        dw_buffer_length: u32,
    ) -> i32;
    fn WinHttpQueryOption(
        h_internet: HINTERNET,
        dw_option: u32,
        lp_buffer: *mut c_void,
        lpdw_buffer_length: *mut u32,
    ) -> i32;
    fn WinHttpConnect(
        h_session: HINTERNET,
        pswz_server_name: *const u16,
        n_server_port: u16,
        dw_reserved: u32,
    ) -> HINTERNET;
    fn WinHttpOpenRequest(
        h_connect: HINTERNET,
        pwsz_verb: *const u16,
        pwsz_object_name: *const u16,
        pwsz_version: *const u16,
        pwsz_referrer: *const u16,
        ppwsz_accept_types: *const *const u16,
        dw_flags: u32,
    ) -> HINTERNET;
    fn WinHttpSendRequest(
        h_request: HINTERNET,
        lpsz_headers: *const u16,
        dw_headers_length: u32,
        lp_optional: *mut c_void,
        dw_optional_length: u32,
        dw_total_length: u32,
        dw_context: usize,
    ) -> i32;
    fn WinHttpReceiveResponse(h_request: HINTERNET, lp_reserved: *mut c_void) -> i32;
    fn WinHttpQueryHeaders(
        h_request: HINTERNET,
        dw_info_level: u32,
        pwsz_name: *const u16,
        lp_buffer: *mut c_void,
        lpdw_buffer_length: *mut u32,
        lpdw_index: *mut u32,
    ) -> i32;
    fn WinHttpReadData(
        h_request: HINTERNET,
        lp_buffer: *mut c_void,
        dw_number_of_bytes_to_read: u32,
        lpdw_number_of_bytes_read: *mut u32,
    ) -> i32;
    fn WinHttpCloseHandle(h_internet: HINTERNET) -> i32;
}

pub fn to_wide(s: &OsStr) -> Vec<u16> {
    s.encode_wide().chain(std::iter::once(0)).collect()
}

pub fn str_to_wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(std::iter::once(0)).collect()
}

pub fn full_path(path: &Path) -> io::Result<PathBuf> {
    let input = to_wide(path.as_os_str());
    let mut cap = 260u32;
    loop {
        let mut buf = vec![0u16; cap as usize];
        let n = unsafe { GetFullPathNameW(input.as_ptr(), cap, buf.as_mut_ptr(), ptr::null_mut()) };
        if n == 0 {
            return Err(io::Error::last_os_error());
        }
        if n < cap {
            buf.truncate(n as usize);
            return Ok(PathBuf::from(OsString::from_wide(&buf)));
        }
        cap = n + 1;
    }
}

pub fn normalize_dir_path(path: &Path) -> io::Result<Vec<u16>> {
    let full = full_path(path)?;
    let mut wide: Vec<u16> = full.as_os_str().encode_wide().collect();
    while wide.last() == Some(&(b'\\' as u16)) {
        wide.pop();
    }
    Ok(wide)
}

pub fn equals_ignore_case_wide(a: &[u16], b: &[u16]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    let len = match i32::try_from(a.len()) {
        Ok(v) => v,
        Err(_) => return false,
    };
    unsafe { CompareStringOrdinal(a.as_ptr(), len, b.as_ptr(), len, 1) == CSTR_EQUAL }
}

pub fn equals_ignore_case_str(a: &str, b: &str) -> bool {
    let wa: Vec<u16> = a.encode_utf16().collect();
    let wb: Vec<u16> = b.encode_utf16().collect();
    equals_ignore_case_wide(&wa, &wb)
}

pub fn paths_equal_ignore_case(a: &Path, b: &Path) -> io::Result<bool> {
    let wa = normalize_dir_path(a)?;
    let wb = normalize_dir_path(b)?;
    Ok(equals_ignore_case_wide(&wa, &wb))
}

pub fn file_attributes(path: &Path) -> Option<u32> {
    let w = to_wide(path.as_os_str());
    let attrs = unsafe { GetFileAttributesW(w.as_ptr()) };
    if attrs == INVALID_FILE_ATTRIBUTES {
        None
    } else {
        Some(attrs)
    }
}

pub fn is_reparse_point(path: &Path) -> bool {
    file_attributes(path).is_some_and(|a| (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
}

pub fn is_regular_file(path: &Path) -> bool {
    file_attributes(path)
        .is_some_and(|a| (a & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0)
}

pub fn replace_file(dest: &Path, source: &Path, backup: Option<&Path>) -> io::Result<()> {
    let w_dest = to_wide(dest.as_os_str());
    let w_source = to_wide(source.as_os_str());
    let w_backup = backup.map(|p| to_wide(p.as_os_str()));
    let backup_ptr = w_backup.as_ref().map_or(ptr::null(), |v| v.as_ptr());
    let ok = unsafe {
        ReplaceFileW(
            w_dest.as_ptr(),
            w_source.as_ptr(),
            backup_ptr,
            REPLACEFILE_IGNORE_MERGE_ERRORS,
            ptr::null_mut(),
            ptr::null_mut(),
        )
    };
    if ok == 0 {
        Err(io::Error::last_os_error())
    } else {
        Ok(())
    }
}

pub fn move_file_replace(source: &Path, dest: &Path) -> io::Result<()> {
    let w_source = to_wide(source.as_os_str());
    let w_dest = to_wide(dest.as_os_str());
    let ok = unsafe { MoveFileExW(w_source.as_ptr(), w_dest.as_ptr(), MOVEFILE_REPLACE_EXISTING) };
    if ok == 0 {
        Err(io::Error::last_os_error())
    } else {
        Ok(())
    }
}

pub fn random_hex_128() -> io::Result<String> {
    let mut bytes = [0u8; 16];
    let status = unsafe {
        BCryptGenRandom(
            ptr::null_mut(),
            bytes.as_mut_ptr(),
            bytes.len() as u32,
            BCRYPT_USE_SYSTEM_PREFERRED_RNG,
        )
    };
    if status != 0 {
        return Err(io::Error::other(format!("BCryptGenRandom failed: {status:#x}")));
    }
    let mut out = String::with_capacity(32);
    for b in bytes {
        use std::fmt::Write as _;
        let _ = write!(&mut out, "{b:02x}");
    }
    Ok(out)
}

pub struct ProcessHandle(HANDLE);

impl ProcessHandle {
    pub fn open(pid: u32) -> io::Result<Self> {
        if pid == 0 {
            return Err(io::Error::new(io::ErrorKind::InvalidInput, "invalid pid"));
        }
        let h = unsafe { OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, 0, pid) };
        if h.is_null() {
            Err(io::Error::last_os_error())
        } else {
            Ok(Self(h))
        }
    }

    pub fn image_path(&self) -> io::Result<PathBuf> {
        let mut cap = 4096u32;
        loop {
            let mut buf = vec![0u16; cap as usize];
            let mut len = cap;
            let ok = unsafe { QueryFullProcessImageNameW(self.0, 0, buf.as_mut_ptr(), &mut len) };
            if ok != 0 {
                buf.truncate(len as usize);
                return Ok(PathBuf::from(OsString::from_wide(&buf)));
            }
            let err = io::Error::last_os_error();
            if err.raw_os_error() == Some(122) && cap < 32768 {
                cap *= 2;
                continue;
            }
            return Err(err);
        }
    }

    pub fn wait_for_exit(&self, timeout_ms: u32) -> bool {
        unsafe { WaitForSingleObject(self.0, timeout_ms) == WAIT_OBJECT_0 }
    }
}

impl Drop for ProcessHandle {
    fn drop(&mut self) {
        unsafe {
            CloseHandle(self.0);
        }
    }
}

pub struct RegKey(HKEY);

impl RegKey {
    pub fn open_hkcu(subkey: &str, writable: bool) -> io::Result<Option<Self>> {
        let wide = str_to_wide(subkey);
        let access = if writable {
            KEY_READ | KEY_WRITE | KEY_WOW64_64KEY
        } else {
            KEY_READ | KEY_WOW64_64KEY
        };
        let mut handle: HKEY = ptr::null_mut();
        let rc = unsafe { RegOpenKeyExW(HKEY_CURRENT_USER, wide.as_ptr(), 0, access, &mut handle) };
        if rc == ERROR_FILE_NOT_FOUND {
            return Ok(None);
        }
        if rc != ERROR_SUCCESS {
            return Err(io::Error::from_raw_os_error(rc));
        }
        Ok(Some(Self(handle)))
    }

    #[cfg(test)]
    pub fn create_hkcu(subkey: &str) -> io::Result<Self> {
        let wide = str_to_wide(subkey);
        let mut handle: HKEY = ptr::null_mut();
        let rc = unsafe {
            RegCreateKeyExW(
                HKEY_CURRENT_USER,
                wide.as_ptr(),
                0,
                ptr::null(),
                0,
                KEY_READ | KEY_WRITE | KEY_WOW64_64KEY,
                ptr::null(),
                &mut handle,
                ptr::null_mut(),
            )
        };
        if rc != ERROR_SUCCESS {
            return Err(io::Error::from_raw_os_error(rc));
        }
        Ok(Self(handle))
    }

    #[cfg(test)]
    pub fn delete_tree_hkcu(subkey: &str) {
        let wide = str_to_wide(subkey);
        unsafe {
            let _ = RegDeleteTreeW(HKEY_CURRENT_USER, wide.as_ptr());
        }
    }

    pub fn get_string(&self, name: Option<&str>) -> io::Result<Option<String>> {
        let wide_name = name.map(str_to_wide);
        let name_ptr = wide_name.as_ref().map_or(ptr::null(), |v| v.as_ptr());
        let mut reg_type = 0u32;
        let mut bytes = 0u32;
        let rc = unsafe {
            RegQueryValueExW(
                self.0,
                name_ptr,
                ptr::null_mut(),
                &mut reg_type,
                ptr::null_mut(),
                &mut bytes,
            )
        };
        if rc == ERROR_FILE_NOT_FOUND {
            return Ok(None);
        }
        if rc != ERROR_SUCCESS {
            return Err(io::Error::from_raw_os_error(rc));
        }
        if reg_type != REG_SZ {
            return Ok(None);
        }
        if bytes == 0 {
            return Ok(Some(String::new()));
        }
        let words = (bytes as usize).div_ceil(2);
        let mut buf = vec![0u16; words];
        let mut actual = (words * 2) as u32;
        let rc = unsafe {
            RegQueryValueExW(
                self.0,
                name_ptr,
                ptr::null_mut(),
                &mut reg_type,
                buf.as_mut_ptr() as *mut u8,
                &mut actual,
            )
        };
        if rc != ERROR_SUCCESS {
            return Err(io::Error::from_raw_os_error(rc));
        }
        if reg_type != REG_SZ {
            return Ok(None);
        }
        let used_words = (actual as usize) / 2;
        let slice = &buf[..used_words.min(buf.len())];
        let end = slice.iter().position(|&c| c == 0).unwrap_or(slice.len());
        String::from_utf16(&slice[..end])
            .map(Some)
            .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "invalid utf-16 registry string"))
    }

    pub fn set_string(&self, name: Option<&str>, value: &str) -> io::Result<()> {
        let wide_name = name.map(str_to_wide);
        let name_ptr = wide_name.as_ref().map_or(ptr::null(), |v| v.as_ptr());
        let wide_val = str_to_wide(value);
        let bytes = u32::try_from(wide_val.len() * 2)
            .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "registry string too long"))?;
        let rc = unsafe {
            RegSetValueExW(
                self.0,
                name_ptr,
                0,
                REG_SZ,
                wide_val.as_ptr() as *const u8,
                bytes,
            )
        };
        if rc != ERROR_SUCCESS {
            return Err(io::Error::from_raw_os_error(rc));
        }
        Ok(())
    }

    pub fn delete_value(&self, name: &str) -> io::Result<()> {
        let wide_name = str_to_wide(name);
        let rc = unsafe { RegDeleteValueW(self.0, wide_name.as_ptr()) };
        if rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND {
            Ok(())
        } else {
            Err(io::Error::from_raw_os_error(rc))
        }
    }
}

impl Drop for RegKey {
    fn drop(&mut self) {
        unsafe {
            RegCloseKey(self.0);
        }
    }
}

struct WinHttpHandle(HINTERNET);

impl Drop for WinHttpHandle {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe {
                WinHttpCloseHandle(self.0);
            }
        }
    }
}

#[derive(Debug, PartialEq, Eq)]
pub struct ParsedHttpsUrl {
    pub host: String,
    pub port: u16,
    pub object: String,
}

pub fn crack_https_url(url: &str) -> io::Result<ParsedHttpsUrl> {
    let wide = str_to_wide(url);
    let url_len = u32::try_from(wide.len().saturating_sub(1))
        .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "url too long"))?;
    let mut comp = UrlComponentsW {
        dw_struct_size: std::mem::size_of::<UrlComponentsW>() as u32,
        lpsz_scheme: ptr::null_mut(),
        dw_scheme_length: 0,
        n_scheme: 0,
        lpsz_host_name: ptr::null_mut(),
        dw_host_name_length: u32::MAX,
        n_port: 0,
        lpsz_user_name: ptr::null_mut(),
        dw_user_name_length: u32::MAX,
        lpsz_password: ptr::null_mut(),
        dw_password_length: u32::MAX,
        lpsz_url_path: ptr::null_mut(),
        dw_url_path_length: u32::MAX,
        lpsz_extra_info: ptr::null_mut(),
        dw_extra_info_length: u32::MAX,
    };
    let ok = unsafe { WinHttpCrackUrl(wide.as_ptr(), url_len, 0, &mut comp) };
    if ok == 0 {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "invalid url"));
    }
    if comp.n_scheme != INTERNET_SCHEME_HTTPS
        || comp.lpsz_host_name.is_null()
        || comp.dw_host_name_length == 0
        || comp.dw_user_name_length != 0
        || comp.dw_password_length != 0
    {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "non-https or invalid url"));
    }
    let host_slice =
        unsafe { std::slice::from_raw_parts(comp.lpsz_host_name, comp.dw_host_name_length as usize) };
    let host = String::from_utf16(host_slice)
        .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "invalid host"))?;
    let mut object = String::new();
    if !comp.lpsz_url_path.is_null() && comp.dw_url_path_length > 0 {
        let s = unsafe {
            std::slice::from_raw_parts(comp.lpsz_url_path, comp.dw_url_path_length as usize)
        };
        object.push_str(
            &String::from_utf16(s)
                .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "invalid path"))?,
        );
    } else {
        object.push('/');
    }
    if !comp.lpsz_extra_info.is_null() && comp.dw_extra_info_length > 0 {
        let s = unsafe {
            std::slice::from_raw_parts(comp.lpsz_extra_info, comp.dw_extra_info_length as usize)
        };
        object.push_str(
            &String::from_utf16(s)
                .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "invalid query"))?,
        );
    }
    Ok(ParsedHttpsUrl {
        host,
        port: comp.n_port,
        object,
    })
}

pub fn download_https(url: &str, user_agent: &str, dest: &mut dyn Write, limit: usize) -> io::Result<()> {
    let parsed = crack_https_url(url)?;
    let w_agent = str_to_wide(user_agent);
    let mut session = unsafe {
        WinHttpOpen(
            w_agent.as_ptr(),
            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
            ptr::null(),
            ptr::null(),
            0,
        )
    };
    if session.is_null() {
        session = unsafe {
            WinHttpOpen(
                w_agent.as_ptr(),
                WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                ptr::null(),
                ptr::null(),
                0,
            )
        };
    }
    if session.is_null() {
        return Err(io::Error::last_os_error());
    }
    let session = WinHttpHandle(session);

    if unsafe { WinHttpSetTimeouts(session.0, 30_000, 30_000, 30_000, 30_000) } == 0 {
        return Err(io::Error::last_os_error());
    }

    let tls12_13: u32 = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    let tls_ok = unsafe {
        WinHttpSetOption(
            session.0,
            WINHTTP_OPTION_SECURE_PROTOCOLS,
            &tls12_13 as *const u32 as *const c_void,
            std::mem::size_of::<u32>() as u32,
        )
    };
    if tls_ok == 0 {
        let tls12: u32 = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        if unsafe {
            WinHttpSetOption(
                session.0,
                WINHTTP_OPTION_SECURE_PROTOCOLS,
                &tls12 as *const u32 as *const c_void,
                std::mem::size_of::<u32>() as u32,
            )
        } == 0
        {
            return Err(io::Error::last_os_error());
        }
    }

    let w_host = str_to_wide(&parsed.host);
    let connect = unsafe { WinHttpConnect(session.0, w_host.as_ptr(), parsed.port, 0) };
    if connect.is_null() {
        return Err(io::Error::last_os_error());
    }
    let connect = WinHttpHandle(connect);

    let w_verb = str_to_wide("GET");
    let w_object = str_to_wide(&parsed.object);
    let request = unsafe {
        WinHttpOpenRequest(
            connect.0,
            w_verb.as_ptr(),
            w_object.as_ptr(),
            ptr::null(),
            ptr::null(),
            ptr::null(),
            WINHTTP_FLAG_SECURE,
        )
    };
    if request.is_null() {
        return Err(io::Error::last_os_error());
    }
    let request = WinHttpHandle(request);

    let redirect_policy: u32 = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    if unsafe {
        WinHttpSetOption(
            request.0,
            WINHTTP_OPTION_REDIRECT_POLICY,
            &redirect_policy as *const u32 as *const c_void,
            std::mem::size_of::<u32>() as u32,
        )
    } == 0
    {
        return Err(io::Error::last_os_error());
    }

    if unsafe { WinHttpSendRequest(request.0, ptr::null(), 0, ptr::null_mut(), 0, 0, 0) } == 0 {
        return Err(io::Error::last_os_error());
    }
    if unsafe { WinHttpReceiveResponse(request.0, ptr::null_mut()) } == 0 {
        return Err(io::Error::last_os_error());
    }

    // Verify final URL after any redirects is still HTTPS.
    let mut url_bytes = 0u32;
    let _ = unsafe {
        WinHttpQueryOption(
            request.0,
            WINHTTP_OPTION_URL,
            ptr::null_mut(),
            &mut url_bytes,
        )
    };
    if url_bytes < 16 {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "missing response url"));
    }
    let mut final_url = vec![0u16; (url_bytes as usize).div_ceil(2)];
    let mut query_len = (final_url.len() * 2) as u32;
    if unsafe {
        WinHttpQueryOption(
            request.0,
            WINHTTP_OPTION_URL,
            final_url.as_mut_ptr() as *mut c_void,
            &mut query_len,
        )
    } == 0
    {
        return Err(io::Error::last_os_error());
    }
    let used = (query_len as usize) / 2;
    let final_slice = &final_url[..used.min(final_url.len())];
    let end = final_slice
        .iter()
        .position(|&c| c == 0)
        .unwrap_or(final_slice.len());
    let final_str = String::from_utf16(&final_slice[..end])
        .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "invalid final url"))?;
    if !final_str
        .get(..8)
        .is_some_and(|prefix| prefix.eq_ignore_ascii_case("https://"))
    {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "non-https redirect"));
    }

    let mut status_code = 0u32;
    let mut status_size = std::mem::size_of::<u32>() as u32;
    if unsafe {
        WinHttpQueryHeaders(
            request.0,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            ptr::null(),
            &mut status_code as *mut u32 as *mut c_void,
            &mut status_size,
            ptr::null_mut(),
        )
    } == 0
    {
        return Err(io::Error::last_os_error());
    }
    if status_code == 404 {
        return Err(io::Error::new(io::ErrorKind::NotFound, "HTTP 404"));
    }
    if status_code != 200 {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "http status error"));
    }

    // Check Content-Length header when present.
    let mut cl_buf = [0u16; 64];
    let mut cl_bytes = (cl_buf.len() * 2) as u32;
    if unsafe {
        WinHttpQueryHeaders(
            request.0,
            WINHTTP_QUERY_CONTENT_LENGTH,
            ptr::null(),
            cl_buf.as_mut_ptr() as *mut c_void,
            &mut cl_bytes,
            ptr::null_mut(),
        )
    } != 0
    {
        let words = (cl_bytes as usize) / 2;
        let slice = &cl_buf[..words.min(cl_buf.len())];
        let end = slice.iter().position(|&c| c == 0).unwrap_or(slice.len());
        let text = String::from_utf16(&slice[..end])
            .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "invalid content-length"))?;
        let content_length: u64 = text
            .trim()
            .parse()
            .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "invalid content-length"))?;
        if content_length > limit as u64 {
            return Err(io::Error::new(io::ErrorKind::InvalidData, "content too large"));
        }
    }

    let mut remaining = limit;
    let mut buf = vec![0u8; 65536];
    loop {
        let mut read = 0u32;
        if unsafe {
            WinHttpReadData(
                request.0,
                buf.as_mut_ptr() as *mut c_void,
                buf.len() as u32,
                &mut read,
            )
        } == 0
        {
            return Err(io::Error::last_os_error());
        }
        if read == 0 {
            break;
        }
        let n = read as usize;
        if n > remaining {
            return Err(io::Error::new(io::ErrorKind::InvalidData, "response exceeded limit"));
        }
        remaining -= n;
        dest.write_all(&buf[..n])?;
    }
    Ok(())
}
