//! OCR, QR decoding and pinned image overlays.
use super::*;
use std::{fs, sync::OnceLock, time::SystemTime};
use windows::Win32::System::Com::CoIncrementMTAUsage;

#[link(name = "user32")]
extern "system" {
    fn EnumWindows(func: unsafe extern "system" fn(isize, isize) -> i32, lparam: isize) -> i32;
    fn GetPropW(hwnd: isize, name: *const u16) -> isize;
    fn PostMessageW(hwnd: isize, msg: u32, wparam: usize, lparam: isize) -> i32;
}

fn ensure_mta() -> Res<()> {
    static MTA: OnceLock<bool> = OnceLock::new();
    if *MTA.get_or_init(|| unsafe { CoIncrementMTAUsage().is_ok() }) {
        Ok(())
    } else {
        Err(loc::tr_ocr_init(crate::ui_lang()).into())
    }
}

fn pref_bool(prefs: &Value, key: &str, default: bool) -> bool {
    prefs.get(key).and_then(Value::as_bool).unwrap_or(default)
}

fn pref_u32(prefs: &Value, key: &str, default: u32) -> u32 {
    prefs
        .get(key)
        .and_then(Value::as_u64)
        .and_then(|v| u32::try_from(v).ok())
        .unwrap_or(default)
}

fn pref_str<'a>(prefs: &'a Value, key: &str, default: &'a str) -> &'a str {
    prefs.get(key).and_then(Value::as_str).unwrap_or(default)
}

fn parse_rgb(s: &str, fallback: u32) -> u32 {
    let hex = s.trim().trim_start_matches('#');
    match hex.len() {
        6 => u32::from_str_radix(hex, 16).unwrap_or(fallback),
        8 => u32::from_str_radix(&hex[2..], 16).unwrap_or(fallback),
        3 => {
            let mut out = 0u32;
            for b in hex.bytes() {
                let Some(n) = (b as char).to_digit(16) else {
                    return fallback;
                };
                out = (out << 8) | (n * 17);
            }
            out
        }
        _ => fallback,
    }
}

fn is_cancel(err: &str) -> bool {
    let trimmed = err.trim();
    trimmed.is_empty()
        || trimmed.eq_ignore_ascii_case("canceled")
        || trimmed.eq_ignore_ascii_case("cancelled")
}

fn fit_image(img: &RgbaImage, edge: u32) -> Res<RgbaImage> {
    let (w, h) = img.dimensions();
    let max_dim = w.max(h);
    if max_dim == 0 || max_dim <= edge {
        return Ok(img.clone());
    }
    let factor = f64::from(edge) / f64::from(max_dim);
    let nw = ((f64::from(w) * factor).round() as u32).max(1);
    let nh = ((f64::from(h) * factor).round() as u32).max(1);
    let raw = crate::raster::scale(img.as_raw(), w, h, nw, nh)
        .ok_or_else(|| loc::tr_ocr_scale_error(crate::ui_lang()).to_string())?;
    RgbaImage::from_raw(nw, nh, raw)
        .ok_or_else(|| loc::tr_ocr_scale_error(crate::ui_lang()).to_string())
}

fn to_gray(img: &RgbaImage) -> Vec<u8> {
    let raw = img.as_raw();
    let mut out = Vec::with_capacity((img.width() as usize) * (img.height() as usize));
    for px in raw.chunks_exact(4) {
        let y = (u32::from(px[0]) * 77 + u32::from(px[1]) * 150 + u32::from(px[2]) * 29 + 128) >> 8;
        let a = u32::from(px[3]);
        out.push((255 - (255 - y) * a / 255) as u8);
    }
    out
}

fn recognize_text(
    gray: &[u8],
    w: u32,
    h: u32,
    join: bool,
    language: &str,
    scale: u32,
) -> Res<String> {
    if w == 0 || h == 0 || w.max(h) > 4096 || language.len() > 85 {
        return Err(loc::tr_ocr_unavailable(crate::ui_lang()).into());
    }
    let words = crate::ocr::recognize(gray, w, h, language, scale.clamp(0, 4))
        .map_err(|_| loc::tr_ocr_unavailable(crate::ui_lang()).to_string())?;
    let mut text = String::new();
    let mut previous = 0u32;
    for (line, _bounds, word) in words {
        if !text.is_empty() {
            text.push_str(if join || line == previous {
                " "
            } else {
                "\r\n"
            });
        }
        previous = line;
        text.push_str(&word);
    }
    Ok(text)
}

fn show_error(message: &str) {
    let height = if message.len() > 220 { 360 } else { 250 };
    let _ = dialog(
        json!({
            "kind": "dialog",
            "title": "Picarina",
            "body": message,
            "fields": [],
            "buttons": ["OK"],
            "width": 520,
            "height": height,
        }),
        None,
    );
}

fn open_preferences() -> Res<()> {
    app()?
        .arg("--capture-settings")
        .spawn()
        .map(|_| ())
        .map_err(|e| e.to_string())
}

/// Recognize text in `img` using Windows OCR on an MTA worker thread.
pub(super) fn ocr(img: &RgbaImage, prefs: &Value) -> Res<String> {
    if img.width() == 0 || img.height() == 0 {
        return Err(loc::tr_ocr_unavailable(crate::ui_lang()).into());
    }
    ensure_mta()?;
    let fitted = fit_image(img, 4096)?;
    let (w, h) = fitted.dimensions();
    let gray = to_gray(&fitted);
    let join = pref_bool(prefs, "JoinLines", false);
    let language = pref_str(prefs, "OcrLanguage", "").to_string();
    let scale = prefs
        .get("OcrScale")
        .and_then(Value::as_i64)
        .map(|v| v.clamp(0, 4) as u32)
        .unwrap_or(0);
    // Windows OCR and its DPAPI cache use WinRT async operations.
    // Complete them in the MTA, outside any calling STA thread.
    std::thread::spawn(move || recognize_text(&gray, w, h, join, &language, scale))
        .join()
        .map_err(|_| loc::tr_ocr_unavailable(crate::ui_lang()).to_string())?
}

/// Decode all QR codes in `img`, returning an empty string if none match.
pub(super) fn qr(img: &RgbaImage) -> Res<String> {
    if img.width() < 8 || img.height() < 8 {
        return Ok(String::new());
    }
    let fitted = fit_image(img, 4096)?;
    let (w, h) = (fitted.width() as usize, fitted.height() as usize);
    if w < 8 || h < 8 {
        return Ok(String::new());
    }
    let gray = to_gray(&fitted);
    let mut data = vec![0u16; 65536];
    let count = unsafe {
        crate::qr::pp_qr(
            gray.as_ptr(),
            w as u32,
            h as u32,
            data.as_mut_ptr(),
            data.len(),
        )
    };
    if count < 0 {
        return Err(loc::tr_ocr_qr_error(crate::ui_lang()).into());
    }
    Ok(data
        .split(|n| *n == 0)
        .take(count as usize)
        .map(String::from_utf16_lossy)
        .collect::<Vec<_>>()
        .join("\r\n"))
}

fn pin_model(
    img: &RgbaImage,
    preview: &RgbaImage,
    pos: Option<(i32, i32)>,
    settings: &Value,
) -> Value {
    let (px, py) = pos.unwrap_or((0, 0));
    json!({
        "kind": "dialog",
        "title": loc::tr_ocr_pinned(crate::ui_lang()),
        "body": "",
        "fields": [],
        "buttons": [],
        "width": 480,
        "height": 280,
        "panel": 1,
        "interval": 750,
        "done": false,
        "px": px,
        "py": py,
        "rw": img.width() as i32,
        "rh": img.height() as i32,
        "pw": preview.width(),
        "ph": preview.height(),
        "overlay": {
            "placed": pos.is_some(),
            "scale": pref_u32(settings, "PinScale", 100),
            "opacity": pref_u32(settings, "PinOpacity", 100),
            "top": pref_bool(settings, "PinTop", true),
            "border": pref_bool(settings, "PinBorder", false),
            "rim": parse_rgb(pref_str(settings, "PinBorderColor", "#78A8FF"), 0x78A8FF),
            "bg": parse_rgb(pref_str(settings, "PinBackColor", "#0E1016"), 0x0E1016),
            "step": pref_u32(settings, "PinStep", 10),
            "fade": pref_u32(settings, "PinFade", 5),
            "mini": pref_u32(settings, "PinMini", 104),
            "smooth": pref_bool(settings, "PinSmooth", true),
        },
    })
}

/// Pin `img` on screen using the Blood floating panel protocol, reloading pin options on change.
pub(super) fn pin(img: &RgbaImage, pos: Option<(i32, i32)>, prefs: &Value) -> Res<()> {
    if img.width() == 0 || img.height() == 0 {
        return Err(loc::tr_ocr_empty(crate::ui_lang()).into());
    }
    let preview = fit_image(img, 4096)?;
    let root = data_dir();
    let config_path = root.join("Capture.json");
    let mut modified: Option<SystemTime> =
        fs::metadata(&config_path).and_then(|m| m.modified()).ok();
    let mut settings = prefs.clone();
    let initial = pin_model(img, &preview, pos, &settings);

    live(initial, Some(&preview), |code, _reply| {
        match code {
            20 => {
                let stamp = fs::metadata(&config_path).and_then(|m| m.modified()).ok();
                if stamp != modified {
                    if let Ok(reloaded) = crate::capture_config::read(&root) {
                        settings = reloaded;
                        modified = stamp;
                    }
                }
            }
            21 => {
                if let Err(e) = copy_image(img) {
                    if !is_cancel(&e) {
                        show_error(&e);
                    }
                }
            }
            22 => {
                let edit_img = img.clone();
                let edit_prefs = settings.clone();
                open_child_tool(move || {
                    editor::edit(edit_img, None, "edit", &edit_prefs).map(|_| ())
                })?;
            }
            23 => {
                if let Err(e) = save_as(img, &settings) {
                    if !is_cancel(&e) {
                        show_error(&e);
                    }
                }
            }
            24 => {
                if let Err(e) = open_preferences() {
                    show_error(&e);
                }
            }
            _ => {}
        }
        Ok(Some((pin_model(img, &preview, pos, &settings), None)))
    })?;
    Ok(())
}

struct UnpinState {
    flag: *const u16,
    found: bool,
    failed: bool,
}

impl UnpinState {
    fn result(&self, lang: loc::UiLang) -> Res<()> {
        if self.failed {
            Err(loc::tr_ocr_unpin_failed(lang).into())
        } else if !self.found {
            Err(loc::tr_ocr_no_pins(lang).into())
        } else {
            Ok(())
        }
    }
}

unsafe extern "system" fn close_pinned_window(hwnd: isize, lparam: isize) -> i32 {
    // EnumWindows invokes callbacks synchronously while the state and flag are live.
    let state = &mut *(lparam as *mut UnpinState);
    if GetPropW(hwnd, state.flag) == 1 {
        state.found = true;
        state.failed |= PostMessageW(hwnd, 0x0010, 0, 0) == 0;
    }
    1
}

/// Close all pinned image windows owned by Picarina (Blood panels and viewer pins).
pub(super) fn unpin() -> Res<()> {
    let flag: Vec<u16> = "Picarina.PinnedImage.v1\0".encode_utf16().collect();
    let mut state = UnpinState {
        flag: flag.as_ptr(),
        found: false,
        failed: false,
    };
    if unsafe { EnumWindows(close_pinned_window, &mut state as *mut _ as isize) } == 0 {
        state.failed = true;
    }
    state.result(crate::ui_lang())
}

#[cfg(test)]
mod localization_tests {
    use super::*;
    #[test]
    fn unpin_distinguishes_empty_success_and_partial_failure() {
        let mut state = UnpinState {
            flag: std::ptr::null(),
            found: false,
            failed: false,
        };
        assert_eq!(state.result(loc::UiLang::En).unwrap_err(), "No images are pinned.");
        state.found = true;
        assert!(state.result(loc::UiLang::Ru).is_ok());
        state.failed = true;
        assert_eq!(
            state.result(loc::UiLang::Ru).unwrap_err(),
            "Не удалось закрыть все закреплённые изображения."
        );
    }

    #[test]
    fn cancellation_does_not_match_arbitrary_file_names() {
        assert!(is_cancel(""));
        assert!(!is_cancel("Cannot decode canceled-document.png"));
    }
}
