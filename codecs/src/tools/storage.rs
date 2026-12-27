use super::*;
use std::{fs, io::Write, os::windows::ffi::OsStringExt};

pub(super) fn data_dir() -> PathBuf {
    PathBuf::from(std::env::var_os("LOCALAPPDATA").expect("Windows user profile")).join("Picarina")
}
#[link(name = "shell32")]
extern "system" {
    fn SHGetFolderPathW(owner: isize, folder: i32, token: isize, flags: u32, out: *mut u16) -> i32;
}
#[link(name = "kernel32")]
extern "system" {
    fn LocalFree(p: *mut u8) -> usize;
}
fn pictures() -> PathBuf {
    let mut path = [0u16; 260];
    if unsafe { SHGetFolderPathW(0, 39, 0, 0, path.as_mut_ptr()) } == 0 {
        return PathBuf::from(std::ffi::OsString::from_wide(
            &path[..path.iter().position(|c| *c == 0).unwrap_or(260)],
        ))
        .join("Picarina");
    }
    data_dir().join("Screenshots")
}
fn fill(dst: &mut Value, template: &Value) {
    if let Some(map) = template.as_object() {
        for (k, v) in map {
            if dst[k].is_null() {
                dst[k] = v.clone()
            } else if dst[k].is_object() {
                fill(&mut dst[k], v)
            }
        }
    }
}
pub(super) fn settings() -> Res<Value> {
    let mut prefs = crate::capture_config::read(&data_dir())?;
    let defaults: Value = serde_json::from_str(include_str!("../capture_defaults.json")).unwrap();
    fill(&mut prefs, &defaults);
    for flow in prefs["Flows"].as_array_mut().unwrap() {
        fill(flow, &defaults["Flows"][0]);
    }
    if prefs["Folder"].as_str().unwrap_or("").trim().is_empty() {
        prefs["Folder"] = json!(pictures())
    }
    Ok(prefs)
}
pub(super) fn load(path: &Path) -> Res<RgbaImage> {
    if fs::metadata(path).map_err(|e| e.to_string())?.len() > 512 * 1024 * 1024 {
        return Err(loc::tr_tools_limit(crate::ui_lang()).into());
    }
    let bytes = fs::read(path).map_err(|e| e.to_string())?;
    let (w, h, pixels) =
        crate::decode(crate::AUTO, &bytes).ok_or(loc::tr_tools_decode(crate::ui_lang()))?;
    RgbaImage::from_raw(w, h, pixels).ok_or(loc::tr_tools_pixels(crate::ui_lang()).into())
}
pub(super) fn encode(img: &RgbaImage, ext: &str, q: i32) -> Res<Vec<u8>> {
    let format = match ext.to_ascii_lowercase().as_str() {
        "png" => crate::PNG,
        "jpg" | "jpeg" => crate::JPEG,
        "webp" => crate::WEBP,
        "bmp" => crate::BMP,
        "gif" => crate::GIF,
        "tif" | "tiff" => crate::TIFF,
        "avif" => crate::AVIF,
        "jxl" => crate::JXL,
        "ico" => crate::ICO,
        _ => return Err(loc::tr_tools_format(crate::ui_lang()).into()),
    };
    crate::encode(
        format,
        img.width(),
        img.height(),
        q.clamp(1, 100) as u32,
        img,
    )
    .ok_or(loc::tr_tools_image_failed(crate::ui_lang()).into())
}
pub(super) fn write_image(img: &RgbaImage, path: &Path, quality: i32) -> Res<()> {
    let bytes = encode(
        img,
        path.extension().and_then(|x| x.to_str()).unwrap_or(""),
        quality,
    )?;
    let temp = path.with_file_name(format!(".picarina-{:032x}.tmp", guid()?));
    let mut file = fs::File::create_new(&temp).map_err(|e| e.to_string())?;
    let result = file.write_all(&bytes).and_then(|_| file.flush());
    drop(file);
    result.and_then(|_| fs::rename(&temp, path)).map_err(|e| {
        let _ = fs::remove_file(temp);
        e.to_string()
    })
}
fn guid() -> Res<u128> {
    unsafe { windows::Win32::System::Com::CoCreateGuid() }
        .map(|x| x.to_u128())
        .map_err(|e| e.to_string())
}
pub(super) fn name(img: &RgbaImage, prefs: &Value) -> String {
    let t = unsafe { windows::Win32::System::SystemInformation::GetLocalTime() };
    let (y, m, d, h, min, sec, ms) = (
        t.wYear,
        t.wMonth,
        t.wDay,
        t.wHour,
        t.wMinute,
        t.wSecond,
        t.wMilliseconds,
    );
    let mut s = prefs["Pattern"].as_str().unwrap_or("").to_string();
    for (k, v) in [
        ("yyyy", format!("{y:04}")),
        ("yy", format!("{:02}", y % 100)),
        ("MM", format!("{m:02}")),
        ("dd", format!("{d:02}")),
        ("HH", format!("{h:02}")),
        ("mm", format!("{min:02}")),
        ("ss", format!("{sec:02}")),
        ("fff", format!("{ms:03}")),
        ("date", format!("{y:04}-{m:02}-{d:02}")),
        ("time", format!("{h:02}-{min:02}-{sec:02}")),
        ("width", img.width().to_string()),
        ("height", img.height().to_string()),
        ("n", "001".into()),
    ] {
        s = s.replace(&format!("{{{k}}}"), &v);
    }
    let s: String = s
        .chars()
        .take(140)
        .map(|c| {
            if c.is_control() || "<>:\"/\\|?*".contains(c) {
                '_'
            } else {
                c
            }
        })
        .collect();
    let s = s.trim().trim_end_matches(['.', ' ']);
    let first = s.split('.').next().unwrap_or("").to_ascii_lowercase();
    if s.is_empty() {
        "Screenshot".into()
    } else if matches!(first.as_str(), "con" | "prn" | "aux" | "nul")
        || ((first.starts_with("lpt") || first.starts_with("com"))
            && first.len() == 4
            && first.as_bytes()[3].is_ascii_digit())
    {
        format!("_{s}")
    } else {
        s.into()
    }
}
pub(super) fn unique(dir: &Path, stem: &str, ext: &str, bytes: &[u8]) -> Res<PathBuf> {
    fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    for i in 1..=10000 {
        let path = dir.join(if i == 1 {
            format!("{stem}.{ext}")
        } else {
            format!("{stem} ({i}).{ext}")
        });
        let mut file = match fs::File::create_new(&path) {
            Ok(f) => f,
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(e) => return Err(e.to_string()),
        };
        if let Err(e) = file.write_all(bytes).and_then(|_| file.flush()) {
            drop(file);
            let _ = fs::remove_file(path);
            return Err(e.to_string());
        }
        return Ok(path);
    }
    Err(loc::tr_tools_another(crate::ui_lang()).into())
}
pub(super) fn save(img: &RgbaImage, prefs: &Value) -> Res<PathBuf> {
    let ext = prefs["Format"].as_str().unwrap_or("png");
    let bytes = encode(img, ext, prefs["Quality"].as_i64().unwrap_or(92) as i32)?;
    save_encoded(img, prefs, ext, &bytes)
}

pub(super) fn save_encoded(
    img: &RgbaImage,
    prefs: &Value,
    ext: &str,
    bytes: &[u8],
) -> Res<PathBuf> {
    unique(
        Path::new(
            prefs["Folder"]
                .as_str()
                .ok_or(loc::tr_tools_output(crate::ui_lang()))?,
        ),
        &name(img, prefs),
        ext,
        bytes,
    )
}
pub(super) fn save_as(img: &RgbaImage, prefs: &Value) -> Res<PathBuf> {
    let ext = prefs["Format"].as_str().unwrap_or("png");
    let filename = format!("{}.{ext}", name(img, prefs));
    let suggested = Path::new(prefs["Folder"].as_str().unwrap_or("")).join(filename);
    let path=choose_save("PNG|*.png|JPEG|*.jpg;*.jpeg|WebP|*.webp|BMP|*.bmp|GIF|*.gif|TIFF|*.tiff|AVIF|*.avif|JPEG XL|*.jxl|Windows icon|*.ico",&suggested.to_string_lossy())?;
    write_image(img, &path, prefs["Quality"].as_i64().unwrap_or(92) as i32)?;
    Ok(path)
}

#[repr(C)]
struct Blob {
    n: u32,
    p: *mut u8,
}
#[link(name = "crypt32")]
extern "system" {
    fn CryptUnprotectData(
        input: *const Blob,
        desc: usize,
        entropy: usize,
        reserved: usize,
        prompt: usize,
        flags: u32,
        output: *mut Blob,
    ) -> i32;
    fn CryptProtectData(
        input: *const Blob,
        desc: usize,
        entropy: usize,
        reserved: usize,
        prompt: usize,
        flags: u32,
        output: *mut Blob,
    ) -> i32;
}
pub(super) fn unprotect_project(mut bytes: Vec<u8>) -> Res<Vec<u8>> {
    let blob = Blob {
        n: bytes.len() as u32,
        p: bytes.as_mut_ptr(),
    };
    let mut result = Blob {
        n: 0,
        p: std::ptr::null_mut(),
    };
    unsafe {
        if CryptUnprotectData(&blob, 0, 0, 0, 0, 1, &mut result) == 0 {
            return Err(loc::tr_tools_decrypt(crate::ui_lang()).into());
        }
        let data = std::slice::from_raw_parts(result.p, result.n as usize).to_vec();
        LocalFree(result.p);
        Ok(data)
    }
}
// Keep the version 2 project layout and Windows per-user encryption for existing archives.
pub(super) fn history_bytes(png: std::borrow::Cow<'_, [u8]>) -> Vec<u8> {
    let desc = br#"{"Background":{"Mode":0},"Marks":[]}"#;
    let prefix = 9 + desc.len();
    let len = png.len();
    let total = prefix + len + 4;
    let mut bytes = match png {
        std::borrow::Cow::Owned(mut data) if data.capacity() >= total => {
            data.resize(total, 0);
            data.copy_within(..len, prefix);
            data
        }
        data => {
            let mut out = Vec::with_capacity(total);
            out.resize(prefix, 0);
            out.extend_from_slice(&data);
            out.extend([0; 4]);
            out
        }
    };
    bytes[..4].copy_from_slice(&2i32.to_le_bytes());
    bytes[4] = desc.len() as u8;
    bytes[5..prefix - 4].copy_from_slice(desc);
    bytes[prefix - 4..prefix].copy_from_slice(&(len as u32).to_le_bytes());
    bytes
}
pub(super) fn history(png: std::borrow::Cow<'_, [u8]>, prefs: &Value) -> Res<()> {
    protect_project(history_bytes(png), prefs)
}
pub(super) fn protect_project(mut bytes: Vec<u8>, prefs: &Value) -> Res<()> {
    let mut protected = Blob {
        n: 0,
        p: std::ptr::null_mut(),
    };
    let input = Blob {
        n: bytes.len() as u32,
        p: bytes.as_mut_ptr(),
    };
    let t = unsafe { windows::Win32::System::SystemInformation::GetSystemTime() };
    let (y, m, d, h, min, s, ms) = (
        t.wYear,
        t.wMonth,
        t.wDay,
        t.wHour,
        t.wMinute,
        t.wSecond,
        t.wMilliseconds,
    );
    let stem = format!(
        "{y:04}{m:02}{d:02}{h:02}{min:02}{s:02}{ms:03}0000-{:032x}",
        guid()?
    );
    let dir = data_dir().join("History");
    unsafe {
        if CryptProtectData(&input, 0, 0, 0, 0, 1, &mut protected) == 0 {
            return Err(loc::tr_tools_protect(crate::ui_lang()).into());
        }
        drop(bytes);
        let res = unique(
            &dir,
            &stem,
            "pic",
            std::slice::from_raw_parts(protected.p, protected.n as usize),
        );
        LocalFree(protected.p);
        res?;
    }
    let mut files: Vec<_> = fs::read_dir(&dir)
        .map_err(|e| e.to_string())?
        .flatten()
        .map(|f| f.path())
        .filter(|p| {
            let Some(n) = p.file_name().and_then(|s| s.to_str()) else {
                return false;
            };
            n.len() == 58
                && n.is_ascii()
                && n.ends_with(".pic")
                && n[..21].bytes().all(|b| b.is_ascii_digit())
                && n.as_bytes()[21] == b'-'
                && n[22..54].bytes().all(|b| b.is_ascii_hexdigit())
        })
        .collect();
    files.sort();
    for p in files
        .into_iter()
        .rev()
        .skip(prefs["HistoryLimit"].as_u64().unwrap_or(30).clamp(1, 200) as usize)
    {
        let _ = fs::remove_file(p);
    }
    Ok(())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn safe_name() {
        let image = RgbaImage::new(10, 20);
        for (pattern, out) in [
            ("CON", "_CON"),
            ("../test {width}x{height}", ".._test 10x20"),
            ("...", "Screenshot"),
        ] {
            assert_eq!(name(&image, &json!({"Pattern":pattern})), out);
        }
    }
    #[test]
    fn no_overwrite() {
        let dir = std::env::temp_dir().join(format!("pic-test-{}", guid().unwrap()));
        let a = unique(&dir, "img", "png", &[1]).unwrap();
        let b = unique(&dir, "img", "png", &[2]).unwrap();
        assert_ne!(a, b);
        assert_eq!(fs::read(&a).unwrap(), [1]);
        fs::remove_file(a).unwrap();
        fs::remove_file(b).unwrap();
        fs::remove_dir(dir).unwrap();
    }
}
