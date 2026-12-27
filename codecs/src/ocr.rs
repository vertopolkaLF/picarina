//! Viewer and Studio call on an MTA worker. The cache holds no image or path.
use sha2::{Digest, Sha256};
use std::{
    ffi::c_void,
    fs,
    io::Read,
    path::{Path, PathBuf},
};
use windows::{
    core::{Array, IUnknown, IUnknown_Vtbl, Interface, Result, GUID, HRESULT, HSTRING},
    Globalization::Language,
    Graphics::Imaging::{BitmapBufferAccessMode, BitmapPixelFormat, SoftwareBitmap},
    Media::Ocr::OcrEngine,
    Security::Cryptography::{CryptographicBuffer, DataProtection::DataProtectionProvider},
    Win32::System::Com::CoIncrementMTAUsage,
};

// Line number, pixel bounds in the recognition bitmap, UTF-8 text.
type Word = (u32, [f32; 4], String);
const MAX_ENTRY: u64 = 512 * 1024;
const MAX_FILES: usize = 128;

#[repr(transparent)]
#[derive(Clone)]
struct MemoryBufferByteAccess(IUnknown);

#[repr(C)]
struct MemoryBufferByteAccessVtbl {
    _base: IUnknown_Vtbl,
    get_buffer: unsafe extern "system" fn(*mut c_void, *mut *mut u8, *mut u32) -> HRESULT,
}

unsafe impl Interface for MemoryBufferByteAccess {
    type Vtable = MemoryBufferByteAccessVtbl;
    const IID: GUID = GUID::from_u128(0x5b0d3235_4dba_4d44_865e_8f1d0e4fd04d);
}

impl MemoryBufferByteAccess {
    unsafe fn get_buffer(&self, value: *mut *mut u8, capacity: *mut u32) -> Result<()> {
        (self.vtable().get_buffer)(self.as_raw(), value, capacity).ok()
    }
}

// IMemoryBufferByteAccess is outside the enabled windows-rs features.
// The reference and the exclusive bitmap lock must outlive the raw writes.
fn fill_gray(bitmap: &SoftwareBitmap, gray: &[u8], w: u32, h: u32) -> Result<bool> {
    let locked = bitmap.LockBuffer(BitmapBufferAccessMode::Write)?;
    let plane = locked.GetPlaneDescription(0)?;
    let reference = locked.CreateReference()?;
    let copied = (|| -> Result<bool> {
        if plane.StartIndex < 0
            || plane.Width != w as i32
            || plane.Height != h as i32
            || plane.Stride < w as i32
            || w == 0
            || h == 0
            || gray.len() != w as usize * h as usize
        {
            return Ok(false);
        }
        let access = reference.cast::<MemoryBufferByteAccess>()?;
        let mut ptr = std::ptr::null_mut();
        let mut capacity = 0;
        unsafe { access.get_buffer(&mut ptr, &mut capacity)? };
        let start = plane.StartIndex as u64;
        let stride = plane.Stride as u64;
        if ptr.is_null() || start + (h - 1) as u64 * stride + w as u64 > capacity as u64 {
            return Ok(false);
        }
        // Gray8 may have padding at the end of each row.
        unsafe {
            let dst = ptr.add(start as usize);
            if stride == w as u64 {
                std::ptr::copy_nonoverlapping(gray.as_ptr(), dst, gray.len());
            } else {
                for (y, row) in gray.chunks_exact(w as usize).enumerate() {
                    std::ptr::copy_nonoverlapping(
                        row.as_ptr(),
                        dst.add(y * stride as usize),
                        row.len(),
                    );
                }
            }
        }
        Ok(true)
    })();
    reference.Close()?;
    locked.Close()?;
    copied
}

fn software_bitmap_from_gray(gray: &[u8], w: u32, h: u32) -> Result<SoftwareBitmap> {
    if let Ok(bitmap) = SoftwareBitmap::Create(BitmapPixelFormat::Gray8, w as i32, h as i32) {
        if fill_gray(&bitmap, gray, w, h).unwrap_or(false) {
            return Ok(bitmap);
        }
        let _ = bitmap.Close();
    }
    let buffer = CryptographicBuffer::CreateFromByteArray(gray)?;
    SoftwareBitmap::CreateCopyFromBuffer(&buffer, BitmapPixelFormat::Gray8, w as i32, h as i32)
}

fn cache_path(gray: &[u8], w: u32, h: u32, lang: &str) -> Option<PathBuf> {
    let base = std::env::var_os("LOCALAPPDATA")?;
    let mut key = Sha256::new();
    key.update(b"picarina-ocr-v3");
    key.update(w.to_le_bytes());
    key.update(h.to_le_bytes());
    key.update(gray);
    key.update(lang.as_bytes());
    Some(
        PathBuf::from(base)
            .join("Picarina")
            .join("OCR")
            .join(format!("{:x}.ocr", key.finalize())),
    )
}

fn read_cache(path: &Path) -> Option<Vec<Word>> {
    let file = fs::File::open(path).ok()?;
    let len = file.metadata().ok()?.len();
    if len > MAX_ENTRY {
        return None;
    }
    let mut bytes = Vec::with_capacity(len as usize);
    file.take(MAX_ENTRY + 1).read_to_end(&mut bytes).ok()?;
    if bytes.len() as u64 > MAX_ENTRY {
        return None;
    }
    let sealed = CryptographicBuffer::CreateFromByteArray(&bytes).ok()?;
    drop(bytes);
    let data = DataProtectionProvider::new()
        .ok()?
        .UnprotectAsync(&sealed)
        .ok()?
        .join()
        .ok()?;
    drop(sealed);
    let mut json = Array::new();
    CryptographicBuffer::CopyToByteArray(&data, &mut json).ok()?;
    serde_json::from_slice(&json).ok()
}

fn write_cache(path: &Path, words: &[Word]) -> Option<()> {
    let json = serde_json::to_vec(words).ok()?;
    if json.len() as u64 > MAX_ENTRY {
        return None;
    }
    let data = CryptographicBuffer::CreateFromByteArray(&json).ok()?;
    drop(json);
    let provider =
        DataProtectionProvider::CreateOverloadExplicit(&HSTRING::from("LOCAL=user")).ok()?;
    let sealed = provider.ProtectAsync(&data).ok()?.join().ok()?;
    drop(data);
    if sealed.Length().ok()? as u64 > MAX_ENTRY {
        return None;
    }
    let mut bytes = Array::new();
    CryptographicBuffer::CopyToByteArray(&sealed, &mut bytes).ok()?;
    drop(sealed);
    let dir = path.parent()?;
    fs::create_dir_all(dir).ok()?;
    // Concurrent viewers may write the same key. Only publish complete entries.
    static NEXT_WRITE: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    let id = NEXT_WRITE.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    let tmp = path.with_extension(format!("{}.{id}.tmp", std::process::id()));
    if fs::write(&tmp, &bytes[..])
        .and_then(|_| fs::rename(&tmp, path))
        .is_err()
    {
        let _ = fs::remove_file(tmp);
        return None;
    }
    let mut files: Vec<_> = fs::read_dir(dir)
        .ok()?
        .flatten()
        .filter_map(|entry| {
            let file = entry.path();
            if file.extension()? != "ocr" || file.file_stem()?.len() != 64 {
                return None;
            }
            Some((entry.metadata().ok()?.modified().ok()?, file))
        })
        .collect();
    if files.len() > MAX_FILES {
        files.sort_unstable_by(|a, b| b.0.cmp(&a.0));
        for (_, file) in files.into_iter().skip(MAX_FILES) {
            let _ = fs::remove_file(file);
        }
    }
    Some(())
}

fn read_words(engine: &OcrEngine, bitmap: &SoftwareBitmap) -> Result<Vec<Word>> {
    let result = engine.RecognizeAsync(bitmap)?.join()?;
    let mut words = Vec::new();
    for (i, line) in result.Lines()?.into_iter().enumerate() {
        for word in line.Words()? {
            let r = word.BoundingRect()?;
            let text = word.Text()?.to_string();
            if !text.is_empty() && r.Width > 0.0 && r.Height > 0.0 {
                words.push((i as u32, [r.X, r.Y, r.X + r.Width, r.Y + r.Height], text));
            }
        }
    }
    Ok(words)
}

// Russian OCR can substitute Cyrillic lookalikes in English words. Use the
// English reading of predominantly Latin lines when both engines agree on
// their location. Never overlay a second set of hit targets.
fn prefer_english(words: &mut [Word], english: &[Word]) {
    let mut next = 0;
    for line in words.chunk_by_mut(|a, b| a.0 == b.0) {
        let mut balance = 0;
        for ch in line.iter().flat_map(|w| w.2.chars()) {
            if ch.is_ascii_alphabetic() {
                balance += 1;
            }
            if ('\u{400}'..='\u{4ff}').contains(&ch) {
                balance -= 1;
            }
        }
        if balance <= 0 {
            continue;
        }
        for (_, rect, text) in line {
            if let Some((offset, (_, _, value))) = english[next..]
                .iter()
                .enumerate()
                .find(|(_, (_, r, _))| rect.iter().zip(r).all(|(a, b)| (a - b).abs() <= 3.0))
            {
                text.clone_from(value);
                next += offset + 1;
            }
        }
    }
}

pub(crate) fn recognize(
    gray: &[u8],
    w: u32,
    h: u32,
    language: &str,
    requested: u32,
) -> Result<Vec<Word>> {
    let profile = if language.is_empty() {
        OcrEngine::TryCreateFromUserProfileLanguages().or_else(|_| {
            OcrEngine::TryCreateFromLanguage(&OcrEngine::AvailableRecognizerLanguages()?.GetAt(0)?)
        })?
    } else {
        let lang = Language::CreateLanguage(&HSTRING::from(language))?;
        OcrEngine::TryCreateFromLanguage(&lang)?
    };
    let tag = profile.RecognizerLanguage()?.LanguageTag()?.to_string();
    let alternate = match tag.split('-').next().filter(|_| language.is_empty()) {
        Some("en") => "ru",
        Some("ru") => "en",
        _ => "",
    };
    let other = if alternate.is_empty() {
        None
    } else {
        OcrEngine::AvailableRecognizerLanguages()?
            .into_iter()
            .find(|lang| {
                lang.LanguageTag()
                    .is_ok_and(|s| s.to_string().split('-').next() == Some(alternate))
            })
    };
    let mut key = tag;
    if let Some(lang) = &other {
        key.push_str(&format!("+{}", lang.LanguageTag()?));
    }
    let scale = if requested == 0 {
        if w.max(h) <= 1400 {
            2
        } else {
            1
        }
    } else {
        requested.min(4096 / w.max(h))
    };
    if requested != 0 {
        key.push_str(&format!("@{scale}"));
    }
    let path = cache_path(gray, w, h, &key);
    if let Some(words) = path.as_deref().and_then(read_cache) {
        return Ok(words);
    }
    // Enlarge small screenshots for UI fonts. Restore bounds before caching.
    let bitmap = if scale > 1 {
        let image = image::ImageBuffer::<image::Luma<u8>, _>::from_raw(w, h, gray).unwrap();
        let enlarged =
            image::imageops::resize(&image, w * scale, h * scale, image::imageops::Triangle);
        software_bitmap_from_gray(enlarged.as_raw(), w * scale, h * scale)?
    } else {
        software_bitmap_from_gray(gray, w, h)?
    };
    let mut words = read_words(&profile, &bitmap)?;
    if let Some(lang) = other {
        let Ok(mut second) =
            OcrEngine::TryCreateFromLanguage(&lang).and_then(|engine| read_words(&engine, &bitmap))
        else {
            normalize_bounds(&mut words, scale);
            return Ok(words);
        };
        if alternate == "ru" {
            std::mem::swap(&mut words, &mut second);
        }
        if words.is_empty() {
            words = second;
        } else {
            prefer_english(&mut words, &second);
        }
    }
    drop(bitmap);
    normalize_bounds(&mut words, scale);
    if let Some(path) = path {
        write_cache(&path, &words);
    }
    Ok(words)
}

fn normalize_bounds(words: &mut [Word], scale: u32) {
    for (_, rect, _) in words {
        for n in rect {
            *n /= scale as f32;
        }
    }
}

type Emit = extern "C" fn(*mut c_void, u32, *const f32, *const u16, usize) -> i32;

/// # Safety
/// The viewer owns w*h grayscale bytes and a valid callback context for this call.
/// Bounds and UTF-16 slices are borrowed only until each callback returns.
#[no_mangle]
pub unsafe extern "C" fn pp_ocr(
    gray: *const u8,
    w: u32,
    h: u32,
    ctx: *mut c_void,
    emit: Emit,
) -> i32 {
    pp_ocr_options(gray, w, h, ctx, emit, std::ptr::null(), 0, 0)
}

/// # Safety
/// As for pp_ocr. A non-empty language tag is a borrowed UTF-8 slice of
/// tag_len bytes. Zero scale lets the recognizer choose its own enlargement.
#[no_mangle]
pub unsafe extern "C" fn pp_ocr_options(
    gray: *const u8,
    w: u32,
    h: u32,
    ctx: *mut c_void,
    emit: Emit,
    tag: *const u8,
    tag_len: usize,
    scale: u32,
) -> i32 {
    // windows-rs keeps agile activation factories for the process lifetime.
    // Keep the MTA alive just as long, including gaps between gallery jobs.
    static MTA: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    std::panic::catch_unwind(|| {
        if gray.is_null() || w == 0 || h == 0 || w.max(h) > 4096 {
            return None;
        }
        if !*MTA.get_or_init(|| CoIncrementMTAUsage().is_ok()) {
            return None;
        }
        if scale > 4 || tag_len > 85 || (tag_len != 0 && tag.is_null()) {
            return None;
        }
        let language = if tag_len == 0 {
            ""
        } else {
            std::str::from_utf8(std::slice::from_raw_parts(tag, tag_len)).ok()?
        };
        let pixels = std::slice::from_raw_parts(gray, w as usize * h as usize);
        let mut wide = Vec::new();
        for (line, bounds, text) in recognize(pixels, w, h, language, scale).ok()? {
            wide.clear();
            wide.extend(text.encode_utf16());
            if emit(ctx, line, bounds.as_ptr(), wide.as_ptr(), wide.len()) == 0 {
                return None;
            }
        }
        Some(1)
    })
    .ok()
    .flatten()
    .unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn legacy_cache_keys() {
        // Only calculate filenames. Never open the user's OCR directory.
        for (language, expected) in [
            (
                "en-US+ru-RU",
                "663fd405d2927adc38d2a39f8f7c9fe3be0fe79998d9ea9469fea86fa4a5378b.ocr",
            ),
            (
                "ru-RU@2",
                "6f07046dca86180b6ef210468074a7a7d678974bbb14cb9d5a70469a612cd6be.ocr",
            ),
        ] {
            let path = cache_path(&[0, 255], 2, 1, language).unwrap();
            assert_eq!(path.file_name().unwrap(), expected);
        }
    }

    #[test]
    fn gray_bitmap_round_trip() -> Result<()> {
        let _mta = unsafe { CoIncrementMTAUsage()? };
        for width in [1, 17, 64, 4095] {
            let gray: Vec<u8> = (0..width * 7).map(|i| (i * 37) as u8).collect();
            let bitmap = SoftwareBitmap::Create(BitmapPixelFormat::Gray8, width, 7)?;
            assert!(fill_gray(&bitmap, &gray, width as u32, 7)?);
            let buffer = CryptographicBuffer::CreateFromByteArray(&vec![0; gray.len()])?;
            bitmap.CopyToBuffer(&buffer)?;
            let mut bytes = Array::new();
            CryptographicBuffer::CopyToByteArray(&buffer, &mut bytes)?;
            assert_eq!(&bytes[..], &gray);
        }
        Ok(())
    }
}
