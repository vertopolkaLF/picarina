//! OCR, QR decoding, live OCR review dialog, and pinned image overlays.
use super::*;
use std::{
    fs,
    sync::{
        atomic::{AtomicU64, Ordering},
        Arc, Condvar, Mutex, OnceLock,
    },
    time::SystemTime,
};
use windows::{Media::Ocr::OcrEngine, Win32::System::Com::CoIncrementMTAUsage};

const IMAGE_FILTER: &str =
    "Images|*.png;*.jpg;*.jpeg;*.webp;*.bmp;*.gif;*.tif;*.tiff;*.svg;*.avif;*.jxl;*.ico;*.heic;*.heif|All files|*.*";
const PAGE_LINES: usize = 64;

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

fn available_languages() -> Vec<String> {
    let mut result = vec![loc::tr_ocr_auto(crate::ui_lang()).to_string()];
    if ensure_mta().is_err() {
        return result;
    }
    let mut tags = Vec::new();
    if let Ok(available) = OcrEngine::AvailableRecognizerLanguages() {
        for lang in available {
            if let Ok(tag) = lang.LanguageTag() {
                tags.push(tag.to_string());
            }
        }
    }
    tags.sort_by(|a, b| {
        a.to_ascii_lowercase()
            .cmp(&b.to_ascii_lowercase())
            .then_with(|| a.cmp(b))
    });
    result.extend(tags);
    result
}

fn write_atomic(file: &Path, data: &[u8]) -> Res<()> {
    static SEQ: AtomicU64 = AtomicU64::new(0);
    let parent = file
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or_else(|| Path::new("."));
    fs::create_dir_all(parent).map_err(|e| e.to_string())?;
    let n = SEQ.fetch_add(1, Ordering::Relaxed);
    let tmp = parent.join(format!(".picarina-{}-{n}.tmp", std::process::id()));
    if let Err(e) = fs::write(&tmp, data).and_then(|_| fs::rename(&tmp, file)) {
        let _ = fs::remove_file(&tmp);
        return Err(e.to_string());
    }
    Ok(())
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

struct OcrJob {
    revision: u64,
    gray: Vec<u8>,
    w: u32,
    h: u32,
    join: bool,
    language: String,
    scale: u32,
}

struct OcrShared {
    pending: Option<OcrJob>,
    result: Option<(u64, Res<String>)>,
    closed: bool,
}

struct OcrWorker {
    shared: Arc<(Mutex<OcrShared>, Condvar)>,
}

impl OcrWorker {
    fn new() -> Res<Self> {
        ensure_mta()?;
        let shared = Arc::new((
            Mutex::new(OcrShared {
                pending: None,
                result: None,
                closed: false,
            }),
            Condvar::new(),
        ));
        let bg = Arc::clone(&shared);
        std::thread::spawn(move || {
            let (lock, cvar) = &*bg;
            loop {
                let job = {
                    let mut guard = match lock.lock() {
                        Ok(g) => g,
                        Err(_) => return,
                    };
                    while guard.pending.is_none() && !guard.closed {
                        guard = match cvar.wait(guard) {
                            Ok(g) => g,
                            Err(_) => return,
                        };
                    }
                    if guard.closed {
                        return;
                    }
                    guard.pending.take()
                };
                let Some(job) = job else { continue };
                let res =
                    recognize_text(&job.gray, job.w, job.h, job.join, &job.language, job.scale);
                if let Ok(mut guard) = lock.lock() {
                    if guard.closed {
                        return;
                    }
                    if guard.pending.is_none() {
                        guard.result = Some((job.revision, res));
                    }
                }
            }
        });
        Ok(Self { shared })
    }

    fn submit(&self, job: OcrJob) {
        let (lock, cvar) = &*self.shared;
        if let Ok(mut guard) = lock.lock() {
            guard.pending = Some(job);
            guard.result = None;
            cvar.notify_one();
        }
    }

    fn take_result(&self, expected_revision: u64) -> Option<Res<String>> {
        let (lock, _) = &*self.shared;
        let mut guard = lock.lock().ok()?;
        if guard
            .result
            .as_ref()
            .is_some_and(|(rev, _)| *rev == expected_revision)
        {
            guard.result.take().map(|(_, res)| res)
        } else {
            None
        }
    }
}

impl Drop for OcrWorker {
    fn drop(&mut self) {
        let (lock, cvar) = &*self.shared;
        if let Ok(mut guard) = lock.lock() {
            guard.closed = true;
            guard.pending = None;
            cvar.notify_one();
        }
    }
}

#[derive(Clone, Copy)]
enum ReviewBinding {
    None,
    Language,
    Scale,
    Join,
    AutoCopy,
    Line(usize),
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum ReviewAction {
    SelectRegion,
    SelectImage,
    Clipboard,
    Copy,
    SaveText,
    RecognizeAgain,
    PrevLines,
    NextLines,
    AddLine,
    RemoveLastLine,
}

fn form_field(
    kind: &str,
    label: &str,
    value: &str,
    enabled: bool,
    hide: bool,
    min: i32,
    max: i32,
    choices: &[String],
) -> Value {
    json!({
        "kind": kind,
        "label": label,
        "value": value,
        "enabled": enabled,
        "hide": hide,
        "min": min,
        "max": max,
        "choices": choices,
    })
}

struct ReviewState {
    languages: Vec<String>,
    scales: Vec<String>,
    lang_idx: usize,
    scale_idx: usize,
    join: bool,
    auto_copy: bool,
    picture: RgbaImage,
    preview: RgbaImage,
    source_path: Option<PathBuf>,
    lines: Vec<String>,
    page_offset: usize,
    status: String,
    working: bool,
    revision: u64,
    worker: OcrWorker,
    bindings: Vec<ReviewBinding>,
    actions: Vec<ReviewAction>,
}

impl ReviewState {
    fn new(img: &RgbaImage, prefs: &Value, auto_copy: bool, text: Option<&str>) -> Res<Self> {
        let languages = available_languages();
        let wanted = pref_str(prefs, "OcrLanguage", "");
        let lang_idx = if wanted.is_empty() {
            0
        } else {
            languages
                .iter()
                .position(|tag| tag == wanted)
                .or_else(|| {
                    languages
                        .iter()
                        .position(|tag| tag.eq_ignore_ascii_case(wanted))
                })
                .unwrap_or(0)
        };
        let scale_idx = prefs
            .get("OcrScale")
            .and_then(Value::as_i64)
            .map(|v| v.clamp(0, 4) as usize)
            .unwrap_or(0);
        let join = pref_bool(prefs, "JoinLines", false);
        let preview = fit_image(img, 960)?;
        let worker = OcrWorker::new()?;
        let mut state = Self {
            languages,
            scales: [
                loc::tr_ocr_auto(crate::ui_lang()),
                "100%",
                "200%",
                "300%",
                "400%",
            ]
            .iter()
            .map(|s| (*s).to_string())
            .collect(),
            lang_idx,
            scale_idx,
            join,
            auto_copy,
            picture: img.clone(),
            preview,
            source_path: None,
            lines: vec![String::new()],
            page_offset: 0,
            status: String::new(),
            working: false,
            revision: 0,
            worker,
            bindings: Vec::new(),
            actions: Vec::new(),
        };
        if let Some(text) = text {
            state.set_result(text);
        } else {
            state.start_recognize();
        }
        Ok(state)
    }

    fn set_image(&mut self, img: RgbaImage, path: Option<PathBuf>) {
        if img.width() == 0 || img.height() == 0 {
            self.status = loc::tr_ocr_empty(crate::ui_lang()).into();
            return;
        }
        match fit_image(&img, 960) {
            Ok(preview) => {
                self.picture = img;
                self.preview = preview;
                self.source_path = path;
                self.start_recognize();
            }
            Err(e) => self.status = e,
        }
    }

    fn start_recognize(&mut self) {
        self.revision = self.revision.wrapping_add(1);
        self.lines = vec![String::new()];
        self.page_offset = 0;
        let fitted = match fit_image(&self.picture, 4096) {
            Ok(img) => img,
            Err(e) => {
                self.working = false;
                self.status = e;
                return;
            }
        };
        let (w, h) = fitted.dimensions();
        let gray = to_gray(&fitted);
        let language = if self.lang_idx > 0 {
            self.languages
                .get(self.lang_idx)
                .cloned()
                .unwrap_or_default()
        } else {
            String::new()
        };
        self.working = true;
        self.status = loc::tr_ocr_working(crate::ui_lang()).into();
        self.worker.submit(OcrJob {
            revision: self.revision,
            gray,
            w,
            h,
            join: self.join,
            language,
            scale: self.scale_idx as u32,
        });
    }

    fn set_result(&mut self, text: &str) {
        self.lines = text
            .replace("\r\n", "\n")
            .split('\n')
            .map(str::to_owned)
            .collect();
        if self.lines.is_empty() {
            self.lines.push(String::new());
        }
        self.page_offset = 0;
        self.status = if text.trim().is_empty() {
            loc::tr_ocr_not_found(crate::ui_lang()).into()
        } else if self.auto_copy {
            match copy_text(text) {
                Ok(()) => loc::tr_ocr_review(crate::ui_lang()).into(),
                Err(e) => e,
            }
        } else {
            loc::tr_ocr_editable(crate::ui_lang()).into()
        };
    }

    fn full_text(&self) -> String {
        self.lines.join("\r\n")
    }

    fn result_text(&self) -> Res<String> {
        let text = self.full_text();
        if self.working || text.trim().is_empty() {
            return Err(loc::tr_ocr_nothing(crate::ui_lang()).into());
        }
        Ok(text)
    }

    fn poll_result(&mut self) {
        if !self.working {
            return;
        }
        let Some(res) = self.worker.take_result(self.revision) else {
            return;
        };
        self.working = false;
        match res {
            Ok(text) => self.set_result(&text),
            Err(e) => self.status = e,
        }
    }

    fn apply_values(&mut self, reply: &Value) -> bool {
        let mut needs_recognize = false;
        let Some(arr) = reply.as_array() else {
            return false;
        };
        if arr.len() != self.bindings.len() {
            return false;
        }
        for (binding, val) in self.bindings.iter().zip(arr.iter()) {
            let Some(s) = val.as_str() else { continue };
            match *binding {
                ReviewBinding::None => {}
                ReviewBinding::Language => {
                    if let Ok(idx) = s.parse::<usize>() {
                        if idx < self.languages.len() && idx != self.lang_idx {
                            self.lang_idx = idx;
                            needs_recognize = true;
                        }
                    }
                }
                ReviewBinding::Scale => {
                    if let Ok(idx) = s.parse::<usize>() {
                        if idx < self.scales.len() && idx != self.scale_idx {
                            self.scale_idx = idx;
                            needs_recognize = true;
                        }
                    }
                }
                ReviewBinding::Join => {
                    let next = s == "true";
                    if next != self.join {
                        self.join = next;
                        needs_recognize = true;
                    }
                }
                ReviewBinding::AutoCopy => {
                    self.auto_copy = s == "true";
                }
                ReviewBinding::Line(idx) => {
                    if !self.working && idx < self.lines.len() && self.lines[idx] != s {
                        self.lines[idx] = s.to_string();
                    }
                }
            }
        }
        needs_recognize
    }

    fn invoke_action(&mut self, index: usize) -> bool {
        let Some(&action) = self.actions.get(index) else {
            return false;
        };
        match action {
            ReviewAction::SelectRegion => {
                match grab(6) {
                    Ok(frame) => {
                        self.set_image(frame.img, None);
                        return true;
                    }
                    Err(e) if is_cancel(&e) => {}
                    Err(e) => self.status = e,
                }
                false
            }
            ReviewAction::SelectImage => {
                match pick(IMAGE_FILTER) {
                    Ok(path) => match load(&path) {
                        Ok(img) => {
                            self.set_image(img, Some(path));
                            return true;
                        }
                        Err(e) => self.status = e,
                    },
                    Err(e) if is_cancel(&e) => {}
                    Err(e) => self.status = e,
                }
                false
            }
            ReviewAction::Clipboard => {
                match clipboard_image() {
                    Ok(img) => {
                        self.set_image(img, None);
                        return true;
                    }
                    Err(e) => self.status = e,
                }
                false
            }
            ReviewAction::Copy => {
                match self.result_text().and_then(|text| copy_text(&text)) {
                    Ok(()) => self.status = loc::tr_ocr_copied(crate::ui_lang()).into(),
                    Err(e) => self.status = e,
                }
                false
            }
            ReviewAction::SaveText => {
                let text = match self.result_text() {
                    Ok(t) => t,
                    Err(e) => {
                        self.status = e;
                        return false;
                    }
                };
                let default_name = self
                    .source_path
                    .as_deref()
                    .and_then(|p| p.file_stem())
                    .and_then(|s| s.to_str())
                    .filter(|s| !s.is_empty())
                    .unwrap_or(loc::tr_ocr_title(crate::ui_lang()));
                match choose_save("Text|*.txt", default_name) {
                    Ok(file) => {
                        if !file
                            .extension()
                            .is_some_and(|ext| ext.eq_ignore_ascii_case("txt"))
                        {
                            self.status = loc::tr_ocr_txt(crate::ui_lang()).into();
                        } else {
                            match write_atomic(&file, text.as_bytes()) {
                                Ok(()) => {
                                    self.status =
                                        loc::tr_ocr_saved(crate::ui_lang(), &file.to_string_lossy())
                                }
                                Err(e) => self.status = e,
                            }
                        }
                    }
                    Err(e) if is_cancel(&e) => {}
                    Err(e) => self.status = e,
                }
                false
            }
            ReviewAction::RecognizeAgain => {
                self.start_recognize();
                true
            }
            ReviewAction::PrevLines => {
                self.page_offset = self.page_offset.saturating_sub(PAGE_LINES);
                false
            }
            ReviewAction::NextLines => {
                let max_offset = (self.lines.len().saturating_sub(1) / PAGE_LINES) * PAGE_LINES;
                self.page_offset = (self.page_offset + PAGE_LINES).min(max_offset);
                false
            }
            ReviewAction::AddLine => {
                self.lines.push(String::new());
                self.page_offset = ((self.lines.len() - 1) / PAGE_LINES) * PAGE_LINES;
                false
            }
            ReviewAction::RemoveLastLine => {
                if self.lines.len() > 1 {
                    self.lines.pop();
                }
                let max_offset = (self.lines.len().saturating_sub(1) / PAGE_LINES) * PAGE_LINES;
                self.page_offset = self.page_offset.min(max_offset);
                false
            }
        }
    }

    fn build_model(&mut self) -> Value {
        self.bindings.clear();
        self.actions.clear();
        let mut fields = Vec::new();
        let empty: [String; 0] = [];

        let mut push_button = |label: &str, hide: bool, action: ReviewAction| {
            let idx = self.actions.len();
            self.actions.push(action);
            self.bindings.push(ReviewBinding::None);
            fields.push(form_field(
                "button",
                label,
                &idx.to_string(),
                true,
                hide,
                0,
                0,
                &empty,
            ));
        };

        // Source controls
        push_button(
            loc::tr_ocr_region(crate::ui_lang()),
            true,
            ReviewAction::SelectRegion,
        );
        push_button(
            loc::tr_ocr_image(crate::ui_lang()),
            false,
            ReviewAction::SelectImage,
        );
        push_button(
            loc::tr_ocr_clipboard(crate::ui_lang()),
            false,
            ReviewAction::Clipboard,
        );

        // Preview image
        let (pw, ph) = self.preview.dimensions();
        self.bindings.push(ReviewBinding::None);
        fields.push(form_field(
            "image", "", "154", true, false, pw as i32, ph as i32, &empty,
        ));

        // Recognition options
        self.bindings.push(ReviewBinding::Language);
        fields.push(form_field(
            "choice",
            loc::tr_ocr_language(crate::ui_lang()),
            &self.lang_idx.to_string(),
            true,
            false,
            0,
            0,
            &self.languages,
        ));

        self.bindings.push(ReviewBinding::Scale);
        fields.push(form_field(
            "choice",
            loc::tr_ocr_scale(crate::ui_lang()),
            &self.scale_idx.to_string(),
            true,
            false,
            0,
            0,
            &self.scales,
        ));

        self.bindings.push(ReviewBinding::Join);
        fields.push(form_field(
            "switch",
            loc::tr_ocr_single(crate::ui_lang()),
            if self.join { "true" } else { "false" },
            true,
            false,
            0,
            0,
            &empty,
        ));

        self.bindings.push(ReviewBinding::AutoCopy);
        fields.push(form_field(
            "switch",
            loc::tr_ocr_automatic_copy(crate::ui_lang()),
            if self.auto_copy { "true" } else { "false" },
            true,
            false,
            0,
            0,
            &empty,
        ));

        // Status and footer actions
        self.bindings.push(ReviewBinding::None);
        fields.push(form_field(
            "label",
            &self.status,
            "",
            true,
            false,
            0,
            0,
            &empty,
        ));

        let footer_base = self.actions.len();
        self.actions.push(ReviewAction::Copy);
        self.actions.push(ReviewAction::SaveText);
        self.actions.push(ReviewAction::RecognizeAgain);
        self.bindings.push(ReviewBinding::None);
        fields.push(form_field(
            "buttons",
            "",
            &footer_base.to_string(),
            true,
            false,
            0,
            0,
            &[
                loc::tr_ocr_copy(crate::ui_lang()).to_string(),
                loc::tr_ocr_save(crate::ui_lang()).to_string(),
                loc::tr_ocr_repeat(crate::ui_lang()).to_string(),
            ],
        ));

        // Recognized text output (read-only while working, paginated line inputs when ready)
        if self.working {
            self.bindings.push(ReviewBinding::None);
            fields.push(form_field("label", "", "", true, false, 0, 0, &empty));
        } else {
            if self.lines.is_empty() {
                self.lines.push(String::new());
            }
            let max_offset = ((self.lines.len() - 1) / PAGE_LINES) * PAGE_LINES;
            self.page_offset = (self.page_offset / PAGE_LINES * PAGE_LINES).min(max_offset);
            let end = self.lines.len().min(self.page_offset + PAGE_LINES);
            if self.page_offset > 0 {
                let idx = self.actions.len();
                self.actions.push(ReviewAction::PrevLines);
                self.bindings.push(ReviewBinding::None);
                fields.push(form_field(
                    "button",
                    loc::tr_ocr_prev(crate::ui_lang()),
                    &idx.to_string(),
                    true,
                    false,
                    0,
                    0,
                    &empty,
                ));
            }
            for i in self.page_offset..end {
                let line_label = if self.lines.len() == 1 {
                    String::new()
                } else {
                    loc::tr_ocr_line(crate::ui_lang(), &(i + 1).to_string())
                };
                self.bindings.push(ReviewBinding::Line(i));
                fields.push(form_field(
                    "input",
                    &line_label,
                    &self.lines[i],
                    true,
                    false,
                    0,
                    0,
                    &empty,
                ));
            }
            if end < self.lines.len() {
                let idx = self.actions.len();
                self.actions.push(ReviewAction::NextLines);
                self.bindings.push(ReviewBinding::None);
                fields.push(form_field(
                    "button",
                    loc::tr_ocr_next(crate::ui_lang()),
                    &idx.to_string(),
                    true,
                    false,
                    0,
                    0,
                    &empty,
                ));
            } else {
                let add_idx = self.actions.len();
                self.actions.push(ReviewAction::AddLine);
                self.bindings.push(ReviewBinding::None);
                fields.push(form_field(
                    "button",
                    loc::tr_ocr_add(crate::ui_lang()),
                    &add_idx.to_string(),
                    true,
                    false,
                    0,
                    0,
                    &empty,
                ));
                if self.lines.len() > 1 {
                    let rem_idx = self.actions.len();
                    self.actions.push(ReviewAction::RemoveLastLine);
                    self.bindings.push(ReviewBinding::None);
                    fields.push(form_field(
                        "button",
                        loc::tr_ocr_remove(crate::ui_lang()),
                        &rem_idx.to_string(),
                        true,
                        false,
                        0,
                        0,
                        &empty,
                    ));
                }
            }
        }

        json!({
            "kind": "dialog",
            "title": loc::tr_ocr_title(crate::ui_lang()),
            "body": "",
            "fields": fields,
            "buttons": [loc::tr_ocr_close(crate::ui_lang())],
            "width": 762,
            "height": 710,
            "pw": pw,
            "ph": ph,
            "interval": if self.working { 350 } else { 0 },
            "done": false,
            "allow_drop": true,
            "paste": false,
        })
    }
}

/// Show the live OCR review dialog for `img`.
pub(super) fn review(img: &RgbaImage, prefs: &Value) -> Res<()> {
    review_dialog(img, prefs, pref_bool(prefs, "CopyReviewedText", false), None)
}

/// Inspection must not replace the clipboard output chosen by the workflow.
/// If the workflow also copied OCR text, display the same result without rescanning.
pub(super) fn review_workflow(img: &RgbaImage, prefs: &Value, text: Option<&str>) -> Res<()> {
    review_dialog(img, prefs, false, text)
}

fn review_dialog(img: &RgbaImage, prefs: &Value, auto_copy: bool, text: Option<&str>) -> Res<()> {
    if img.width() == 0 || img.height() == 0 {
        return Err(loc::tr_ocr_empty(crate::ui_lang()).into());
    }
    let mut state = ReviewState::new(img, prefs, auto_copy, text)?;
    let initial = state.build_model();
    let initial_preview = state.preview.clone();
    live(initial, Some(&initial_preview), |code, reply| {
        if code == 30 {
            if let Some(path) = reply.as_str().filter(|s| !s.is_empty()) {
                match load(Path::new(path)) {
                    Ok(new_img) => state.set_image(new_img, Some(PathBuf::from(path))),
                    Err(e) => state.status = e,
                }
            }
        } else {
            let needs_recognize = state.apply_values(&reply);
            let mut restarted = false;
            if code >= 100 {
                restarted = state.invoke_action((code - 100) as usize);
            }
            if needs_recognize && !restarted {
                state.start_recognize();
            }
        }
        state.poll_result();
        let model = state.build_model();
        Ok(Some((model, Some(state.preview.clone()))))
    })?;
    Ok(())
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

unsafe extern "system" fn close_pinned_window(hwnd: isize, lparam: isize) -> i32 {
    let flag = lparam as *const u16;
    if GetPropW(hwnd, flag) == 1 {
        PostMessageW(hwnd, 0x0010, 0, 0);
    }
    1
}

/// Close all pinned image windows owned by Picarina (Blood panels and viewer pins).
pub(super) fn unpin() -> Res<()> {
    let flag: Vec<u16> = "Picarina.PinnedImage.v1\0".encode_utf16().collect();
    unsafe {
        EnumWindows(close_pinned_window, flag.as_ptr() as isize);
    }
    Ok(())
}

#[cfg(test)]
mod localization_tests {
    use super::*;
    #[test]
    fn workflow_review_reuses_text_without_a_second_ocr_pass() {
        let prefs = json!({"CopyReviewedText": true});
        let text = "Receipt\r\nЧек 42";
        let state = ReviewState::new(&RgbaImage::new(12, 12), &prefs, false, Some(text)).unwrap();
        assert!(!state.auto_copy);
        assert!(!state.working);
        assert_eq!(state.revision, 0);
        assert_eq!(state.result_text().unwrap(), text);
    }

    #[test]
    fn cancellation_does_not_match_arbitrary_file_names() {
        assert!(is_cancel(""));
        assert!(!is_cancel("Cannot decode canceled-document.png"));
        assert_eq!(loc::tr_ocr_line(loc::UiLang::Ru, "21"), "Строка 21");
    }
}
