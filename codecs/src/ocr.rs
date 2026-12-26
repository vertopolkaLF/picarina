//! Viewer and Studio call on an MTA worker. The cache holds no image or path.
use sha2::{Digest, Sha256};
use std::{
    ffi::c_void,
    fs,
    path::{Path, PathBuf},
};
use windows::{
    core::{Array, Result, HSTRING},
    Graphics::Imaging::{BitmapPixelFormat, SoftwareBitmap},
    Media::Ocr::OcrEngine,
    Security::Cryptography::{CryptographicBuffer, DataProtection::DataProtectionProvider},
    Win32::System::Com::CoIncrementMTAUsage,
};

// Line number, pixel bounds in the recognition bitmap, UTF-8 text.
type Word = (u32, [f32; 4], String);
const MAX_ENTRY: u64 = 512 * 1024;
const MAX_FILES: usize = 128;

fn cache_path(gray: &[u8], w: u32, h: u32, lang: &str) -> Option<PathBuf> {
    let mut key = Sha256::new();
    key.update(b"picarina-ocr-v3");
    key.update(w.to_le_bytes());
    key.update(h.to_le_bytes());
    key.update(gray);
    key.update(lang.as_bytes());
    Some(
        PathBuf::from(std::env::var_os("LOCALAPPDATA")?)
            .join("Picarina")
            .join("OCR")
            .join(format!("{:x}.ocr", key.finalize())),
    )
}

fn read_cache(path: &Path) -> Option<Vec<Word>> {
    if fs::metadata(path).ok()?.len() > MAX_ENTRY {
        return None;
    }
    let bytes = fs::read(path).ok()?;
    let sealed = CryptographicBuffer::CreateFromByteArray(&bytes).ok()?;
    let data = DataProtectionProvider::new()
        .ok()?
        .UnprotectAsync(&sealed)
        .ok()?
        .join()
        .ok()?;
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
    let provider =
        DataProtectionProvider::CreateOverloadExplicit(&HSTRING::from("LOCAL=user")).ok()?;
    let sealed = provider.ProtectAsync(&data).ok()?.join().ok()?;
    let mut bytes = Array::new();
    CryptographicBuffer::CopyToByteArray(&sealed, &mut bytes).ok()?;
    if bytes.len() as u64 > MAX_ENTRY {
        return None;
    }
    let dir = path.parent()?;
    fs::create_dir_all(dir).ok()?;
    // Concurrent viewers may write the same key. Only publish complete entries.
    let tmp = path.with_extension(format!("{}.tmp", std::process::id()));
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
    files.sort_unstable_by(|a, b| b.0.cmp(&a.0));
    for (_, file) in files.into_iter().skip(MAX_FILES) {
        let _ = fs::remove_file(file);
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

pub(crate) fn recognize(gray: &[u8], w: u32, h: u32, language: &str, requested: u32) -> Result<Vec<Word>> {
    let languages = OcrEngine::AvailableRecognizerLanguages()?;
    let profile = if language.is_empty() {
        OcrEngine::TryCreateFromUserProfileLanguages()
            .or_else(|_| OcrEngine::TryCreateFromLanguage(&languages.GetAt(0)?))?
    } else {
        let lang = windows::Globalization::Language::CreateLanguage(&HSTRING::from(language))?;
        OcrEngine::TryCreateFromLanguage(&lang)?
    };
    let tag = profile.RecognizerLanguage()?.LanguageTag()?.to_string();
    let alternate = match tag.split('-').next().filter(|_| language.is_empty()) {
        Some("en") => "ru",
        Some("ru") => "en",
        _ => "",
    };
    let other = languages.into_iter().find(|lang| {
        lang.LanguageTag()
            .is_ok_and(|s| s.to_string().split('-').next() == Some(alternate))
    });
    let mut key = tag.clone();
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
    let enlarged;
    let input = if scale > 1 {
        let image = image::ImageBuffer::<image::Luma<u8>, _>::from_raw(w, h, gray).unwrap();
        enlarged = image::imageops::resize(&image, w * scale, h * scale, image::imageops::Triangle);
        enlarged.as_raw().as_slice()
    } else {
        gray
    };
    let buffer = CryptographicBuffer::CreateFromByteArray(input)?;
    let bitmap = SoftwareBitmap::CreateCopyFromBuffer(
        &buffer,
        BitmapPixelFormat::Gray8,
        (w * scale) as i32,
        (h * scale) as i32,
    )?;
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
        for (line, bounds, text) in recognize(pixels, w, h, language, scale).ok()? {
            let wide: Vec<_> = text.encode_utf16().collect();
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
