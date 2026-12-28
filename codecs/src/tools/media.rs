//! Video, GIF, and screen recording tools for the native worker.
//! Uses Blood UI JSON dialogs/panels, user-supplied FFmpeg, pure-Rust GIF codec,
//! and native Windows Media Foundation playback.

use super::*;
pub(self) use crate::localized::*;
pub(self) use crate::ui_lang;
use std::fs::{self, OpenOptions};
use std::io::Write;
use std::process::Command;

mod convert;
mod ffmpeg;
mod gif_codec;
mod gif_trim;
#[cfg(test)]
#[path = "media_tests.rs"]
mod native_tests;
mod player;
pub(super) mod record;
mod sheet;
mod video_trim;

pub(self) fn videos_filter(lang: UiLang) -> String {
    format!(
        "{}|*.mp4;*.mkv;*.mov;*.avi;*.webm;*.gif;*.webp;*.apng;*.m4v;*.wmv;*.mpeg;*.mpg|{}|*.*",
        tr_media_filter_video_and_animation(lang),
        tr_media_filter_all_files(lang),
    )
}
pub(self) fn image_filter(lang: UiLang) -> String {
    format!(
        "{}|*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tiff;*.tif;*.webp;*.ico;*.jxl;*.avif;*.svg;*.heic|{}|*.*",
        tr_media_filter_images(lang),
        tr_media_filter_all_files(lang),
    )
}
pub(self) const FORMATS: &[&str] = &[
    "png", "jpg", "webp", "bmp", "gif", "tiff", "avif", "jxl", "ico",
];
pub(self) const MAX_PIXELS: u64 = 64 * 1024 * 1024;
pub(self) const MAX_SIDE: u32 = 65535;
#[cfg(windows)]
pub(self) const CREATE_NO_WINDOW: u32 = 0x0800_0000;

pub(super) fn run(cmd: &str, prefs: &Value) -> Res<()> {
    match cmd {
        "record" => record::record(prefs, false),
        "gif" => record::record(prefs, true),
        "video" => convert::convert_video(prefs),
        "trim" => convert::trim(prefs),
        "gif-maker" => make_gif(prefs),
        "video-thumbs" => sheet::video_sheet(prefs),
        "play" => player::play(prefs),
        "gif-trim" => gif_trim::open(prefs, None),
        _ => Err(tr_media_error_unknown_command(ui_lang(), cmd)),
    }
}

#[allow(dead_code)]
pub(super) fn encode_gif(
    frames: &[&RgbaImage],
    delay_ms: u32,
    loop_anim: bool,
    delays: Option<&[u32]>,
    repetitions: u16,
    flatten_white: bool,
) -> Res<Vec<u8>> {
    gif_codec::encode_gif(
        frames,
        delay_ms,
        loop_anim,
        delays,
        repetitions,
        flatten_white,
    )
}

#[allow(dead_code)]
pub(self) fn before_after_model(lang: UiLang, delay: &str, loop_anim: bool, error: &str) -> Value {
    dialog_model(
        tr_media_gif_before_after_title(lang),
        error,
        vec![
            number_field(tr_media_gif_frame_delay_ms(lang), delay, 20..=600_000, 10, loc::tr_settings_common_unit_ms(lang)),
            field_switch(tr_media_gif_loop_continuously(lang), loop_anim, true),
            field_label(tr_media_gif_before_after_warning(lang)),
        ],
        &[tr_media_action_cancel(lang), tr_media_action_save_as(lang)],
        486,
        288,
    )
}

#[allow(dead_code)]
pub(super) fn before_after(before: &RgbaImage, after: &RgbaImage, prefs: &Value) -> Res<()> {
    let lang = ui_lang();
    let mut delay = String::from("800");
    let mut loop_anim = true;
    let mut error = String::new();
    let ms: u32 = loop {
        let model = before_after_model(lang, &delay, loop_anim, &error);
        let (code, reply) = dialog(model, None)?;
        if code != 11 {
            return Ok(());
        }
        let vals = reply_values(&reply);
        if let Some(v) = vals.first() {
            delay = v.clone();
        }
        if let Some(v) = vals.get(1) {
            loop_anim = v == "true";
        }
        match parse_number(&delay, 20, 600_000) {
            Ok(n) => break n as u32,
            Err(e) => error = e,
        }
    };
    let _ = prefs;
    let path = choose_gif("Comparison.gif", &[])?;
    let bytes = gif_codec::animation(&[before, after], ms, loop_anim, None, 0)?;
    atomic_write(&path, &bytes)
}

fn validate_gif_output(path: &Path, sources: &[PathBuf]) -> Res<()> {
    if !path
        .extension()
        .and_then(|ext| ext.to_str())
        .is_some_and(|ext| ext.eq_ignore_ascii_case("gif"))
    {
        return Err(tr_media_gif_trim_error_choose_gif_file(ui_lang()).into());
    }
    if path.exists() && sources.iter().any(|source| paths_equal(path, source)) {
        return Err(tr_media_gif_trim_error_choose_different_file(ui_lang()).into());
    }
    Ok(())
}

fn choose_gif(name: &str, sources: &[PathBuf]) -> Res<PathBuf> {
    loop {
        let path = choose_save("GIF|*.gif", name)?;
        match validate_gif_output(&path, sources) {
            Ok(()) => return Ok(path),
            Err(error) => report("Picarina", &error)?,
        }
    }
}

fn make_gif_model(
    lang: UiLang,
    images: &[PathBuf],
    selected: usize,
    delay: &str,
    loop_anim: bool,
    error: &str,
) -> Value {
    let names: Vec<String> = images
        .iter()
        .map(|p| p.to_string_lossy().into_owned())
        .collect();
    let refs: Vec<&str> = names.iter().map(String::as_str).collect();
    dialog_model(
        tr_media_encoder_animated_gif(lang),
        error,
        vec![
            field_choice("", selected, &refs, true),
            field_buttons(0, &[tr_media_action_up(lang), tr_media_action_down(lang)]),
            number_field(tr_media_gif_frame_delay_ms(lang), delay, 20..=600_000, 10, loc::tr_settings_common_unit_ms(lang)),
            field_switch(tr_media_gif_loop_continuously(lang), loop_anim, true),
        ],
        &[tr_media_action_cancel(lang), tr_media_action_save_as(lang)],
        642,
        464,
    )
}

fn make_gif(prefs: &Value) -> Res<()> {
    let lang = ui_lang();
    let mut images = pick_many(&image_filter(lang))?;
    if images.len() < 2 {
        return Err(tr_media_error_select_at_least_two_images(lang).into());
    }
    let mut selected: usize = 0;
    let mut delay = String::from("250");
    let mut loop_anim = true;
    let mut error = String::new();

    let ms: u32 = loop {
        let initial = make_gif_model(lang, &images, selected, &delay, loop_anim, &error);
        let (code, reply) = live(initial, None, |code, val| {
            let vals = reply_values(&val);
            if let Some(v) = vals.first() {
                if let Ok(idx) = v.parse::<usize>() {
                    if idx < images.len() {
                        selected = idx;
                    }
                }
            }
            if let Some(v) = vals.get(2) {
                delay = v.clone();
            }
            if let Some(v) = vals.get(3) {
                loop_anim = v == "true";
            }
            if code == 100 && selected > 0 {
                images.swap(selected, selected - 1);
                selected -= 1;
            } else if code == 101 && selected + 1 < images.len() {
                images.swap(selected, selected + 1);
                selected += 1;
            }
            Ok(Some((
                make_gif_model(lang, &images, selected, &delay, loop_anim, &error),
                None,
            )))
        })?;
        if code != 11 {
            return Ok(());
        }
        let vals = reply_values(&reply);
        if let Some(v) = vals.get(2) {
            delay = v.clone();
        }
        if let Some(v) = vals.get(3) {
            loop_anim = v == "true";
        }
        match parse_number(&delay, 20, 600_000) {
            Ok(n) => break n as u32,
            Err(e) => error = e,
        }
    };

    let _ = prefs;
    let path = choose_gif("Animation.gif", &images)?;
    let mut frames = Vec::with_capacity(images.len());
    let mut total: u64 = 0;
    for file in &images {
        let image = load(file)?;
        total = total.saturating_add(u64::from(image.width()) * u64::from(image.height()));
        if total > 128 * 1024 * 1024 {
            return Err(tr_media_error_select_fewer_images(lang).into());
        }
        frames.push(image);
    }
    let refs: Vec<&RgbaImage> = frames.iter().collect();
    let bytes = gif_codec::animation(&refs, ms, loop_anim, None, 0)?;
    atomic_write(&path, &bytes)?;
    let _ = report(tr_media_gif_saved(lang), &path.to_string_lossy());
    Ok(())
}

// ---------------------------------------------------------------------------
// Preferences helpers
// ---------------------------------------------------------------------------

pub(self) fn pref_str(prefs: &Value, key: &str, default: &str) -> String {
    prefs
        .get(key)
        .and_then(Value::as_str)
        .map(str::to_owned)
        .unwrap_or_else(|| default.to_owned())
}

pub(self) fn pref_i32(prefs: &Value, key: &str, default: i32) -> i32 {
    prefs
        .get(key)
        .and_then(|v| {
            v.as_i64()
                .map(|n| n as i32)
                .or_else(|| v.as_str().and_then(|s| s.parse::<i32>().ok()))
        })
        .unwrap_or(default)
}

pub(self) fn pref_bool(prefs: &Value, key: &str, default: bool) -> bool {
    prefs
        .get(key)
        .and_then(|v| {
            v.as_bool()
                .or_else(|| v.as_str().and_then(|s| s.parse::<bool>().ok()))
        })
        .unwrap_or(default)
}

pub(self) fn pref_folder(prefs: &Value) -> PathBuf {
    let raw = pref_str(prefs, "Folder", "");
    if !raw.trim().is_empty() {
        return PathBuf::from(raw);
    }
    if let Some(profile) = std::env::var_os("USERPROFILE") {
        return PathBuf::from(profile).join("Pictures").join("Picarina");
    }
    data_dir()
}

pub(self) fn pref_pattern(prefs: &Value) -> String {
    let p = pref_str(
        prefs,
        "Pattern",
        "Screenshot {yyyy}-{MM}-{dd} {HH}-{mm}-{ss}",
    );
    if p.trim().is_empty() {
        "Screenshot {yyyy}-{MM}-{dd} {HH}-{mm}-{ss}".into()
    } else {
        p
    }
}

pub(self) fn pref_format(prefs: &Value) -> String {
    let f = pref_str(prefs, "Format", "png").to_ascii_lowercase();
    if FORMATS.contains(&f.as_str()) {
        f
    } else {
        "png".into()
    }
}

pub(self) fn pref_quality(prefs: &Value) -> i32 {
    pref_i32(prefs, "Quality", 92).clamp(1, 100)
}

pub(self) fn parse_hex_color(hex: &str) -> u32 {
    let s = hex.trim().trim_start_matches('#');
    match s.len() {
        3 => {
            let r = u32::from_str_radix(&s[0..1], 16).unwrap_or(0) * 17;
            let g = u32::from_str_radix(&s[1..2], 16).unwrap_or(0) * 17;
            let b = u32::from_str_radix(&s[2..3], 16).unwrap_or(0) * 17;
            (r << 16) | (g << 8) | b
        }
        6 => u32::from_str_radix(s, 16).unwrap_or(0),
        8 => u32::from_str_radix(&s[2..8], 16).unwrap_or(0),
        _ => 0,
    }
}

// ---------------------------------------------------------------------------
// Blood UI JSON model builders
// ---------------------------------------------------------------------------

pub(self) fn field_label(text: &str) -> Value {
    json!({
        "kind": "label",
        "label": text,
        "value": "",
        "enabled": true,
        "hide": false,
        "min": 0,
        "max": 100,
        "choices": []
    })
}

fn media_number(label: &str, value: &str, min: i32, max: i32, unit: &str, enabled: bool) -> Value {
    let mut field = number_field(label, value, min..=max, 1, unit);
    field["enabled"] = json!(enabled);
    field
}

fn time_field(label: &str, value: &str) -> Value {
    let mut field = number_field(label, value, 0..=i32::MAX, 1, "");
    field["timecode"] = json!(true);
    field
}

pub(self) fn field_input(label: &str, value: &str, enabled: bool) -> Value {
    json!({
        "kind": "input",
        "label": label,
        "value": value,
        "enabled": enabled,
        "hide": false,
        "min": 0,
        "max": 100,
        "choices": []
    })
}

pub(self) fn field_switch(label: &str, checked: bool, enabled: bool) -> Value {
    json!({
        "kind": "switch",
        "label": label,
        "value": if checked { "true" } else { "false" },
        "enabled": enabled,
        "hide": false,
        "min": 0,
        "max": 100,
        "choices": []
    })
}

pub(self) fn field_choice(label: &str, selected: usize, choices: &[&str], enabled: bool) -> Value {
    json!({
        "kind": "choice",
        "label": label,
        "value": selected.to_string(),
        "enabled": enabled,
        "hide": false,
        "min": 0,
        "max": 100,
        "choices": choices
    })
}

pub(self) fn field_button(label: &str, action_index: usize, enabled: bool) -> Value {
    json!({
        "kind": "button",
        "label": label,
        "value": action_index.to_string(),
        "enabled": enabled,
        "hide": false,
        "min": 0,
        "max": 100,
        "choices": []
    })
}

pub(self) fn field_buttons(base_index: usize, labels: &[&str]) -> Value {
    json!({
        "kind": "buttons",
        "label": "",
        "value": base_index.to_string(),
        "enabled": true,
        "hide": false,
        "min": 0,
        "max": 100,
        "choices": labels
    })
}

pub(self) fn field_image(w: u32, h: u32, height: u32) -> Value {
    json!({
        "kind": "image",
        "label": "",
        "value": height.min(440).to_string(),
        "enabled": true,
        "hide": false,
        "min": w as i32,
        "max": h as i32,
        "choices": []
    })
}

pub(self) fn field_progress(value: i32, max: i32) -> Value {
    json!({
        "kind": "progress",
        "label": "",
        "value": "",
        "enabled": true,
        "hide": false,
        "min": value,
        "max": max.max(1),
        "choices": []
    })
}

pub(self) fn field_range(from: i32, to: i32, pos: i32) -> Value {
    json!({
        "kind": "range",
        "label": "",
        "value": pos.to_string(),
        "enabled": true,
        "hide": false,
        "min": from,
        "max": to,
        "choices": []
    })
}

pub(self) fn dialog_model(
    title: &str,
    body: &str,
    fields: Vec<Value>,
    buttons: &[&str],
    width: u32,
    height: u32,
) -> Value {
    json!({
        "kind": "dialog",
        "owner": 0,
        "title": title,
        "body": body,
        "fields": fields,
        "buttons": buttons,
        "width": width,
        "height": height,
        "pw": 0,
        "ph": 0,
        "interval": 0,
        "done": false,
        "allow_drop": false,
        "paste": false,
        "editor": false,
        "player": false
    })
}

pub(self) fn reply_values(val: &Value) -> Vec<String> {
    match val {
        Value::Array(items) => items
            .iter()
            .map(|v| {
                v.as_str()
                    .map(str::to_owned)
                    .unwrap_or_else(|| v.to_string())
            })
            .collect(),
        _ => Vec::new(),
    }
}

pub(self) fn show_message(title: &str, message: &str) {
    let height = if message.len() > 220 { 360 } else { 250 };
    let model = dialog_model(
        title,
        message,
        Vec::new(),
        &[tr_media_action_ok(ui_lang())],
        520,
        height,
    );
    let _ = dialog(model, None);
}

// ---------------------------------------------------------------------------
// Parsing, filesystem, naming, and raster helpers
// ---------------------------------------------------------------------------

pub(self) fn parse_number_lang(text: &str, min: i32, max: i32, lang: UiLang) -> Res<i32> {
    match text.trim().parse::<i32>() {
        Ok(n) if n >= min && n <= max => Ok(n),
        _ => Err(tr_media_error_enter_number_range(
            lang,
            &max.to_string(),
            &min.to_string(),
        )),
    }
}

pub(self) fn parse_number(text: &str, min: i32, max: i32) -> Res<i32> {
    parse_number_lang(text, min, max, ui_lang())
}

pub(self) fn validate_image_size(w: u32, h: u32) -> Res<usize> {
    if w == 0 || h == 0 || w > MAX_SIDE || h > MAX_SIDE || u64::from(w) * u64::from(h) > MAX_PIXELS
    {
        return Err(tr_media_error_image_size_limit(ui_lang()).into());
    }
    Ok((u64::from(w) * u64::from(h) * 4) as usize)
}

pub(self) fn fit_image(img: &RgbaImage, max_edge: u32) -> RgbaImage {
    let (w, h) = img.dimensions();
    let max_dim = w.max(h);
    if max_dim <= max_edge || max_edge == 0 {
        return img.clone();
    }
    let factor = f64::from(max_edge) / f64::from(max_dim);
    let nw = ((f64::from(w) * factor).round() as u32).max(1);
    let nh = ((f64::from(h) * factor).round() as u32).max(1);
    crate::raster::scale(img.as_raw(), w, h, nw, nh)
        .and_then(|buf| RgbaImage::from_raw(nw, nh, buf))
        .unwrap_or_else(|| img.clone())
}

pub(self) fn unique_token() -> String {
    use std::sync::atomic::{AtomicU64, Ordering};
    use std::time::{SystemTime, UNIX_EPOCH};
    static COUNTER: AtomicU64 = AtomicU64::new(1);
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    let seq = COUNTER.fetch_add(1, Ordering::Relaxed);
    let pid = std::process::id();
    format!("{pid:08x}{:016x}{seq:08x}", nanos as u64)
}

pub(self) fn atomic_write(path: &Path, data: &[u8]) -> Res<()> {
    let abs = if path.is_absolute() {
        path.to_path_buf()
    } else {
        std::env::current_dir()
            .map_err(|e| e.to_string())?
            .join(path)
    };
    let dir = abs
        .parent()
        .ok_or_else(|| tr_media_error_invalid_destination_path(ui_lang()).to_string())?;
    fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    let temp = dir.join(format!(".picarina-{}.tmp", unique_token()));
    let write_res = (|| -> std::io::Result<()> {
        let mut f = OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(&temp)?;
        f.write_all(data)?;
        f.sync_all()?;
        drop(f);
        replace_file(&temp, &abs)
    })();
    if write_res.is_err() {
        let _ = fs::remove_file(&temp);
    }
    write_res.map_err(|e| e.to_string())
}

pub(self) fn replace_file(src: &Path, dst: &Path) -> std::io::Result<()> {
    #[cfg(windows)]
    {
        use std::os::windows::ffi::OsStrExt;
        const MOVEFILE_REPLACE_EXISTING: u32 = 0x1;
        const MOVEFILE_WRITE_THROUGH: u32 = 0x8;
        extern "system" {
            fn MoveFileExW(src: *const u16, dst: *const u16, flags: u32) -> i32;
        }
        let s: Vec<u16> = src.as_os_str().encode_wide().chain([0]).collect();
        let d: Vec<u16> = dst.as_os_str().encode_wide().chain([0]).collect();
        if unsafe {
            MoveFileExW(
                s.as_ptr(),
                d.as_ptr(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH,
            )
        } != 0
        {
            return Ok(());
        }
        Err(std::io::Error::last_os_error())
    }
    #[cfg(not(windows))]
    {
        fs::rename(src, dst)
    }
}

pub(self) fn next_unique_path(dir: &Path, stem: &str, ext: &str) -> Res<PathBuf> {
    let lang = ui_lang();
    if dir.as_os_str().is_empty() {
        return Err(tr_media_error_choose_destination_folder(lang).into());
    }
    fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    for i in 1..=10_000 {
        let name = if i == 1 {
            format!("{stem}{ext}")
        } else {
            format!("{stem} ({i}){ext}")
        };
        let path = dir.join(name);
        if !path.exists() {
            return Ok(path);
        }
    }
    Err(tr_media_error_choose_different_name_or_folder(lang).into())
}

pub(self) fn move_new(src: &Path, dir: &Path, stem: &str, ext: &str) -> Res<PathBuf> {
    fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    for i in 1..=10_000 {
        let name = if i == 1 {
            format!("{stem}{ext}")
        } else {
            format!("{stem} ({i}){ext}")
        };
        let dest = dir.join(name);
        if dest.exists() {
            continue;
        }
        // Reserve destination atomically first on Windows? MoveFileExW without
        // MOVEFILE_REPLACE_EXISTING fails with ERROR_ALREADY_EXISTS if dest exists.
        #[cfg(windows)]
        {
            use std::os::windows::ffi::OsStrExt;
            extern "system" {
                fn MoveFileExW(src: *const u16, dst: *const u16, flags: u32) -> i32;
            }
            let s: Vec<u16> = src.as_os_str().encode_wide().chain([0]).collect();
            let d: Vec<u16> = dest.as_os_str().encode_wide().chain([0]).collect();
            // "Ask every time" stages in TEMP, possibly on another drive.
            const MOVEFILE_COPY_ALLOWED: u32 = 2;
            if unsafe { MoveFileExW(s.as_ptr(), d.as_ptr(), MOVEFILE_COPY_ALLOWED) } != 0 {
                return Ok(dest);
            }
            let err = std::io::Error::last_os_error();
            if err.kind() == std::io::ErrorKind::AlreadyExists || dest.exists() {
                continue;
            }
            return Err(err.to_string());
        }
        #[cfg(not(windows))]
        {
            match fs::rename(src, &dest) {
                Ok(()) => return Ok(dest),
                Err(_) if dest.exists() => continue,
                Err(e) => return Err(e.to_string()),
            }
        }
    }
    Err(tr_media_error_choose_other_recording_name(ui_lang()).into())
}

pub(self) fn paths_equal(a: &Path, b: &Path) -> bool {
    let norm = |p: &Path| {
        fs::canonicalize(p)
            .unwrap_or_else(|_| {
                if p.is_absolute() {
                    p.to_path_buf()
                } else {
                    std::env::current_dir()
                        .map(|c| c.join(p))
                        .unwrap_or_else(|_| p.to_path_buf())
                }
            })
            .to_string_lossy()
            .to_lowercase()
    };
    norm(a) == norm(b)
}

pub(self) fn reveal_in_explorer(path: &Path) {
    #[cfg(windows)]
    {
        let explorer = std::env::var_os("WINDIR")
            .map(|w| PathBuf::from(w).join("explorer.exe"))
            .unwrap_or_else(|| PathBuf::from("explorer.exe"));
        let _ = Command::new(explorer)
            .arg(format!("/select,{}", path.display()))
            .spawn();
    }
    #[cfg(not(windows))]
    {
        let _ = path;
    }
}

#[derive(Clone, Copy)]
pub(self) struct LocalTime {
    pub year: u16,
    pub month: u16,
    pub day: u16,
    pub hour: u16,
    pub minute: u16,
    pub second: u16,
    pub millis: u16,
}

pub(self) fn local_time() -> LocalTime {
    #[cfg(windows)]
    {
        #[repr(C)]
        struct SystemTimeWin {
            year: u16,
            month: u16,
            day_of_week: u16,
            day: u16,
            hour: u16,
            minute: u16,
            second: u16,
            millis: u16,
        }
        extern "system" {
            fn GetLocalTime(st: *mut SystemTimeWin);
        }
        let mut st = SystemTimeWin {
            year: 2000,
            month: 1,
            day_of_week: 0,
            day: 1,
            hour: 0,
            minute: 0,
            second: 0,
            millis: 0,
        };
        unsafe { GetLocalTime(&mut st) };
        LocalTime {
            year: st.year,
            month: st.month,
            day: st.day,
            hour: st.hour,
            minute: st.minute,
            second: st.second,
            millis: st.millis,
        }
    }
    #[cfg(not(windows))]
    {
        LocalTime {
            year: 2026,
            month: 1,
            day: 1,
            hour: 0,
            minute: 0,
            second: 0,
            millis: 0,
        }
    }
}

pub(self) fn format_name(pattern: &str, w: u32, h: u32, index: u32) -> String {
    format_name_at(pattern, w, h, index, local_time())
}

pub(self) fn format_name_at(pattern: &str, w: u32, h: u32, index: u32, dt: LocalTime) -> String {
    let mut out = String::with_capacity(pattern.len() + 32);
    let bytes = pattern.as_bytes();
    let mut i = 0;
    while i < bytes.len() {
        if bytes[i] == b'{' {
            if let Some(close) = pattern[i + 1..].find('}') {
                let token = &pattern[i + 1..i + 1 + close];
                let repl: Option<String> = match token {
                    "yyyy" => Some(format!("{:04}", dt.year)),
                    "yy" => Some(format!("{:02}", dt.year % 100)),
                    "MM" => Some(format!("{:02}", dt.month)),
                    "dd" => Some(format!("{:02}", dt.day)),
                    "HH" => Some(format!("{:02}", dt.hour)),
                    "mm" => Some(format!("{:02}", dt.minute)),
                    "ss" => Some(format!("{:02}", dt.second)),
                    "fff" => Some(format!("{:03}", dt.millis)),
                    "width" => Some(w.to_string()),
                    "height" => Some(h.to_string()),
                    "n" => Some(format!("{index:03}")),
                    "date" => Some(format!("{:04}-{:02}-{:02}", dt.year, dt.month, dt.day)),
                    "time" => Some(format!("{:02}-{:02}-{:02}", dt.hour, dt.minute, dt.second)),
                    _ => None,
                };
                if let Some(r) = repl {
                    out.push_str(&r);
                    i += close + 2;
                    continue;
                }
            }
        }
        let ch = pattern[i..].chars().next().unwrap();
        out.push(ch);
        i += ch.len_utf8();
    }

    let cleaned: String = out
        .chars()
        .map(|c| {
            if matches!(c, '<' | '>' | ':' | '"' | '/' | '\\' | '|' | '?' | '*') || (c as u32) < 32
            {
                '_'
            } else {
                c
            }
        })
        .take(140)
        .collect();
    let mut name = cleaned.trim().trim_end_matches('.').to_owned();
    if name.is_empty() {
        name = "Screenshot".into();
    }
    if is_reserved_windows_name(&name) {
        name.insert(0, '_');
    }
    name
}

fn is_reserved_windows_name(name: &str) -> bool {
    let base = name.split('.').next().unwrap_or(name).to_ascii_lowercase();
    matches!(
        base.as_str(),
        "con"
            | "prn"
            | "aux"
            | "nul"
            | "com0"
            | "com1"
            | "com2"
            | "com3"
            | "com4"
            | "com5"
            | "com6"
            | "com7"
            | "com8"
            | "com9"
            | "lpt0"
            | "lpt1"
            | "lpt2"
            | "lpt3"
            | "lpt4"
            | "lpt5"
            | "lpt6"
            | "lpt7"
            | "lpt8"
            | "lpt9"
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use image::Rgba;

    #[test]
    fn filename_formatting_and_sanitization() {
        let dt = LocalTime {
            year: 2026,
            month: 12,
            day: 5,
            hour: 9,
            minute: 4,
            second: 7,
            millis: 42,
        };
        assert_eq!(
            format_name_at(
                "Clip {yyyy}-{MM}-{dd} {HH}:{mm}:{ss}.{fff} {width}x{height} #{n}",
                1920,
                1080,
                3,
                dt
            ),
            "Clip 2026-12-05 09_04_07.042 1920x1080 #003"
        );
        assert_eq!(
            format_name_at("{date}_{time}", 1, 1, 1, dt),
            "2026-12-05_09-04-07"
        );
        assert_eq!(format_name_at("CON", 1, 1, 1, dt), "_CON");
        assert_eq!(format_name_at("nul.txt", 1, 1, 1, dt), "_nul.txt");
        assert_eq!(format_name_at("   ...   ", 1, 1, 1, dt), "Screenshot");
    }

    #[test]
    fn color_and_time_parsing() {
        assert_eq!(parse_hex_color("#FFCA55"), 0xFFCA55);
        assert_eq!(parse_hex_color("#abc"), 0xAABBCC);
        assert_eq!(parse_hex_color("#80123456"), 0x123456);

        assert_eq!(ffmpeg::timestamp(0.0), "00:00:00.000");
        assert_eq!(ffmpeg::timestamp(3661.25), "01:01:01.250");
        assert_eq!(ffmpeg::read_time("0"), Some(0.0));
        assert_eq!(ffmpeg::read_time("12.5"), Some(12.5));
        assert_eq!(ffmpeg::read_time("12,5"), Some(12.5));
        assert_eq!(ffmpeg::read_time("01:02.500"), Some(62.5));
        assert_eq!(ffmpeg::read_time("01:02:03.250"), Some(3723.25));
        assert_eq!(ffmpeg::read_time("-1"), None);
        assert_eq!(ffmpeg::read_time("01:60"), None);
        assert_eq!(ffmpeg::read_time("1:2:3:4"), None);
    }

    #[test]
    fn duration_parsing() {
        let info = "  Duration: 00:01:23.45, start: 0.000000, bitrate: 1500 kb/s";
        let dur = ffmpeg::parse_duration(info).unwrap();
        assert!((dur - 83.45).abs() < 1e-6);
    }

    #[test]
    fn gif_output_keeps_source_files_and_checks_extension() {
        let source = std::env::temp_dir().join(format!("picarina-{}.gif", unique_token()));
        fs::write(&source, b"original").unwrap();
        let inputs = std::slice::from_ref(&source);
        assert!(validate_gif_output(&source, inputs).is_err());
        assert!(validate_gif_output(&source.with_extension("png"), inputs).is_err());
        assert!(validate_gif_output(&source.with_extension("output.GIF"), inputs).is_ok());
        fs::remove_file(&source).unwrap();
    }

    #[test]
    fn ffmpeg_argument_builders() {
        let prefs = json!({
            "Fps": 60,
            "GifFps": 15,
            "CaptureMouse": true,
            "Audio": "Mic (1)",
            "FFmpegPreset": "faster"
        });
        let cap_gif =
            ffmpeg::capture_arguments(10, 20, 640, 480, &prefs, "part0000.mkv").unwrap();
        assert!(cap_gif.contains(&"-an".to_string()));
        assert!(cap_gif.contains(&"15".to_string()));
        assert!(cap_gif.contains(&"12".to_string()));

        let merge_gif = ffmpeg::merge_arguments("parts.ffconcat", "out.gif", 12).unwrap();
        assert!(merge_gif
            .iter()
            .any(|a| a.contains("palettegen=stats_mode=diff")));

        // Verify all 16 encoders produce valid arguments
        for enc in ffmpeg::ENCODERS {
            let args = ffmpeg::convert_args(
                "in.mp4",
                &format!("out.{}", enc.ext),
                enc.ext,
                1.5,
                4.0,
                640,
                12,
                20,
                Some(enc.codec),
                0,
                false,
            )
            .unwrap();
            assert!(args.contains(&"-protocol_whitelist".to_string()));
            assert!(args.last().unwrap().ends_with(enc.ext));
        }
        assert!(ffmpeg::convert_args(
            "in.mp4",
            "out.mp4",
            "mp4",
            -1.0,
            0.0,
            0,
            12,
            20,
            Some("libx264"),
            0,
            false
        )
        .is_err());

        let trim_copy = ffmpeg::trim_arguments("in.mp4", "out.mp4", 1.0, 5.0, true).unwrap();
        assert!(trim_copy.contains(&"copy".to_string()));
        let trim_re = ffmpeg::trim_arguments("in.mp4", "out.mp4", 1.0, 5.0, false).unwrap();
        assert!(trim_re.contains(&"libx264".to_string()));
        assert!(ffmpeg::trim_arguments("in.mp4", "out.mp4", 5.0, 5.0, true).is_err());
    }

    #[test]
    fn gif_codec_round_trip_trim_and_reencode() {
        let red = RgbaImage::from_pixel(8, 6, Rgba([220, 30, 30, 255]));
        let green = RgbaImage::from_pixel(8, 6, Rgba([30, 220, 30, 255]));
        let blue = RgbaImage::from_pixel(8, 6, Rgba([30, 30, 220, 255]));
        let encoded =
            gif_codec::animation(&[&red, &green, &blue], 120, true, Some(&[100, 150, 200]), 0)
                .unwrap();

        let mut seq = gif_codec::GifSequence::new(encoded).unwrap();
        assert_eq!((seq.width(), seq.height()), (8, 6));
        assert_eq!(seq.frames().len(), 3);
        assert_eq!(seq.frames()[0].delay, 100);
        assert_eq!(seq.frames()[1].delay, 150);
        assert_eq!(seq.frames()[2].delay, 200);
        assert!(seq.independent(0));
        assert!(seq.independent(1));

        let f0 = seq.at(0).unwrap();
        assert!(f0.get_pixel(4, 3)[0] > 200 && f0.get_pixel(4, 3)[1] < 60);
        let f2 = seq.at(2).unwrap();
        assert!(f2.get_pixel(4, 3)[2] > 200 && f2.get_pixel(4, 3)[0] < 60);
        // Seeking backwards resets compositor cleanly
        let f1 = seq.at(1).unwrap();
        assert!(f1.get_pixel(4, 3)[1] > 200 && f1.get_pixel(4, 3)[2] < 60);

        // Lossless trim frames 1..=2
        let trimmed = seq.trim(1, 2).unwrap();
        let seq2 = gif_codec::GifSequence::new(trimmed).unwrap();
        assert_eq!(seq2.frames().len(), 2);
        assert_eq!(seq2.frames()[0].delay, 150);
        assert_eq!(seq2.frames()[1].delay, 200);

        // Re-encode single frame and range
        let single = seq.reencode(1, 1).unwrap();
        let single = gif_codec::GifSequence::new(single).unwrap();
        assert_eq!(single.frames().len(), 1);
        assert_eq!(single.frames()[0].delay, 150);
        let range = seq.reencode(0, 1).unwrap();
        assert_eq!(
            gif_codec::GifSequence::new(range).unwrap().frames().len(),
            2
        );

        // Nearest boundary
        let times = [0i64, 100, 250, 450];
        assert_eq!(gif_trim::nearest_boundary(&times, 0.0), 0);
        assert_eq!(gif_trim::nearest_boundary(&times, 0.09), 1);
        assert_eq!(gif_trim::nearest_boundary(&times, 0.24), 2);
        assert_eq!(gif_trim::nearest_boundary(&times, 1.0), 3);
    }

    #[test]
    fn contact_sheet_and_trim_preview_rendering() {
        let frames = vec![
            RgbaImage::from_pixel(64, 48, Rgba([200, 60, 40, 255])),
            RgbaImage::from_pixel(64, 48, Rgba([40, 200, 60, 255])),
            RgbaImage::from_pixel(64, 48, Rgba([40, 60, 200, 255])),
            RgbaImage::from_pixel(64, 48, Rgba([200, 200, 40, 255])),
        ];
        let labels = vec![
            "00:00:00.000".to_string(),
            "00:00:01.000".to_string(),
            "00:00:02.000".to_string(),
            "00:00:03.000".to_string(),
        ];
        let sheet = sheet::render_sheet(
            &frames,
            Some(&labels),
            2,
            120,
            90,
            12,
            true,
            16,
            Some("clip.mp4     1.25 MB     4 frames"),
            true,
            true,
        )
        .unwrap();
        // width = 2*120 + 12 + 32 = 284
        // label_h = (120/10).clamp(24, 50) = 24
        // height = 2*(90+24) + 12 + 32 + 42 = 314
        assert_eq!(sheet.dimensions(), (284, 314));
        // Background corner is dark #0E1016
        assert_eq!(*sheet.get_pixel(0, 0), Rgba([0x0E, 0x10, 0x16, 255]));
        // Center of tile 0 is reddish
        let p0 = sheet.get_pixel(16 + 60, 16 + 42 + 45);
        assert!(p0[0] > 180 && p0[1] < 80);

        // Trim preview composite
        let cells: [Option<RgbaImage>; 12] =
            std::array::from_fn(|i| if i < 4 { Some(frames[i].clone()) } else { None });
        let comp = video_trim::compose_trim_preview(Some(&frames[0]), &cells);
        assert_eq!(comp.dimensions(), (768, 316));
    }

    #[test]
    fn player_step_position_math() {
        assert!((player::step_position(0.0, 30.0, 1, 10.0) - 1.0 / 30.0).abs() < 1e-6);
        assert_eq!(player::step_position(0.0, 30.0, -1, 10.0), 0.0);
        let near_end = player::step_position(10.0, 30.0, 1, 10.0);
        assert!((near_end - (10.0 - 1.0 / 30.0)).abs() < 1e-6);
    }

    #[test]
    fn ffmpeg_and_media_foundation_end_to_end() {
        let Ok(exe) = ffmpeg::encoder(&json!({})) else {
            return; // Skip if ffmpeg is not installed on test host
        };
        let dir = std::env::temp_dir().join(format!("picarina-media-test-{}", unique_token()));
        fs::create_dir_all(&dir).unwrap();
        let mp4 = dir.join("sample.mp4");
        let mp4_str = mp4.to_string_lossy().into_owned();

        // Synthesize a 2-second 320x240 25fps H.264/AAC MP4 headlessly
        let gen_args: Vec<String> = [
            "-f",
            "lavfi",
            "-i",
            "testsrc2=size=320x240:rate=25:duration=2",
            "-f",
            "lavfi",
            "-i",
            "anullsrc=channel_layout=stereo:sample_rate=44100:d=2",
            "-c:v",
            "libx264",
            "-pix_fmt",
            "yuv420p",
            "-preset",
            "ultrafast",
            "-c:a",
            "aac",
            "-shortest",
            &mp4_str,
        ]
        .into_iter()
        .map(String::from)
        .collect();
        ffmpeg::run_ffmpeg(&exe, &gen_args, &|| false).unwrap();

        // 1. Probe duration
        let len = ffmpeg::probe_length(&exe, &mp4).unwrap();
        assert!((1.8..=2.2).contains(&len), "unexpected duration: {len}");

        // 2. Extract frame at 0.5s
        let frame = ffmpeg::frame_at(&exe, &mp4, 0.5, 160, 0).unwrap().unwrap();
        assert_eq!(frame.dimensions(), (160, 120));

        // 3. Samples + contact sheet
        let mut progress_hits = 0usize;
        let (frames, labels) = sheet::samples(
            &exe,
            &mp4,
            0.0,
            0.0,
            160,
            4,
            &|| false,
            |_| progress_hits += 1,
            1,
            None::<fn(&RgbaImage, usize) -> Res<()>>,
            true,
        )
        .unwrap();
        assert_eq!(frames.len(), 4);
        assert_eq!(labels.len(), 4);
        assert_eq!(progress_hits, 4);

        // 4. Convert MP4 -> GIF via export_video
        let gif_out = dir.join("converted.gif");
        ffmpeg::export_video(
            &exe,
            &mp4,
            &gif_out,
            "gif",
            |temp| {
                ffmpeg::convert_args(
                    &mp4_str,
                    temp,
                    "gif",
                    0.0,
                    1.0,
                    160,
                    10,
                    20,
                    Some("gif"),
                    0,
                    false,
                )
            },
            &|| false,
        )
        .unwrap();
        let gif_bytes = fs::read(&gif_out).unwrap();
        let gif_seq = gif_codec::GifSequence::new(gif_bytes).unwrap();
        assert_eq!(gif_seq.width(), 160);
        assert!(gif_seq.frames().len() >= 5);

        // A failed or cancelled export must leave the destination untouched,
        // even if FFmpeg writes a valid container header with no video frames.
        let existing = dir.join("existing.mp4");
        fs::write(&existing, b"previous output").unwrap();
        let convert_past_end = |temp: &str| {
            ffmpeg::convert_args(
                &mp4_str,
                temp,
                "mp4",
                90.0,
                1.0,
                0,
                12,
                20,
                Some("libx264"),
                0,
                true,
            )
        };
        let result = ffmpeg::export_video(&exe, &mp4, &existing, "mp4", convert_past_end, &|| false);
        assert!(result.is_err());
        assert_eq!(fs::read(&existing).unwrap(), b"previous output");
        ffmpeg::export_video(
            &exe,
            &mp4,
            &existing,
            "mp4",
            |_| panic!("cancelled export ran"),
            &|| true,
        )
        .unwrap();
        assert_eq!(fs::read(&existing).unwrap(), b"previous output");

        // 5. Trim MP4 (lossless + re-encode)
        let trim_out = dir.join("trimmed.mp4");
        ffmpeg::export_video(
            &exe,
            &mp4,
            &trim_out,
            "mp4",
            |temp| ffmpeg::trim_arguments(&mp4_str, temp, 0.2, 1.2, false),
            &|| false,
        )
        .unwrap();
        let trimmed_len = ffmpeg::probe_length(&exe, &trim_out).unwrap();
        assert!(
            (0.8..=1.2).contains(&trimmed_len),
            "unexpected trimmed len: {trimmed_len}"
        );

        // 6. Native Windows Media Foundation decode + seek + pump
        #[cfg(windows)]
        {
            let _session = player::mf::MfSession::init();
            let (mut mf, first) = player::mf::MfBackend::open(&mp4).unwrap();
            assert_eq!((mf.nat_w, mf.nat_h), (320, 240));
            assert!((mf.fps - 25.0).abs() < 0.5, "unexpected mf fps: {}", mf.fps);
            assert!(
                (1.8..=2.2).contains(&mf.total),
                "unexpected mf total: {}",
                mf.total
            );
            assert_eq!(first.dimensions(), (320, 240));

            let (seek_img, seek_pos) = mf.seek(1.0).unwrap();
            assert_eq!(seek_img.dimensions(), (320, 240));
            assert!(
                (0.8..=1.3).contains(&seek_pos),
                "unexpected seek pos: {seek_pos}"
            );
        }

        // 7. Blood UI JSON protocol schema check
        let sample_form = dialog_model(
            "Test",
            "",
            vec![
                field_label("lbl"),
                field_input("in", "v", true),
                field_switch("sw", true, true),
                field_choice("ch", 0, &["a", "b"], true),
                field_button("btn", 0, true),
                field_buttons(1, &["x", "y"]),
                field_image(100, 80, 200),
                field_progress(5, 10),
                field_range(100, 900, 500),
            ],
            &["Cancel", "OK"],
            600,
            400,
        );
        assert_eq!(sample_form["kind"], "dialog");
        assert!(sample_form["title"].is_string());
        assert!(sample_form["body"].is_string());
        assert!(sample_form["buttons"].is_array());
        assert!(sample_form["width"].is_u64());
        assert!(sample_form["height"].is_u64());
        for f in sample_form["fields"].as_array().unwrap() {
            assert!(f["kind"].is_string());
            assert!(f["label"].is_string());
            assert!(f["value"].is_string());
            assert!(f["enabled"].is_boolean());
            assert!(f["hide"].is_boolean());
            assert!(f["min"].is_i64());
            assert!(f["max"].is_i64());
            assert!(f["choices"].is_array());
        }

        let _ = fs::remove_dir_all(&dir);
    }
}
