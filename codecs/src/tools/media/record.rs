//! Screen video and GIF recording with SessionBar (`panel = 2`),
//! named Win32 stop events, and optional PointerHighlight (`panel = 4`).

#[path = "clot.rs"]
pub(super) mod clot;

use super::ffmpeg::{
    capture_arguments, check_exit, encoder, format_hms, merge_arguments, run_ffmpeg, start_ffmpeg,
    Stopwatch,
};
use super::*;
use std::fs;
use std::io::{Read, Write};
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

// ---------------------------------------------------------------------------
// Win32 Named EventWaitHandle (AutoReset)
// ---------------------------------------------------------------------------

#[cfg(windows)]
struct NamedEvent {
    handle: isize,
    existing: bool,
}

#[cfg(windows)]
unsafe impl Send for NamedEvent {}
#[cfg(windows)]
unsafe impl Sync for NamedEvent {}

#[cfg(windows)]
impl NamedEvent {
    fn open_or_create(name: &str) -> Self {
        use std::os::windows::ffi::OsStrExt;
        const ERROR_ALREADY_EXISTS: u32 = 183;
        extern "system" {
            fn CreateEventW(
                attrs: *const std::ffi::c_void,
                manual_reset: i32,
                initial_state: i32,
                name: *const u16,
            ) -> isize;
            fn GetLastError() -> u32;
        }
        let wide: Vec<u16> = std::ffi::OsStr::new(name)
            .encode_wide()
            .chain([0])
            .collect();
        let handle = unsafe { CreateEventW(std::ptr::null(), 0, 0, wide.as_ptr()) };
        let existing = handle != 0 && unsafe { GetLastError() } == ERROR_ALREADY_EXISTS;
        Self { handle, existing }
    }

    fn signal(&self) {
        extern "system" {
            fn SetEvent(h: isize) -> i32;
        }
        if self.handle != 0 {
            unsafe { SetEvent(self.handle) };
        }
    }

    fn try_wait(&self) -> bool {
        extern "system" {
            fn WaitForSingleObject(h: isize, ms: u32) -> u32;
        }
        if self.handle == 0 {
            return false;
        }
        unsafe { WaitForSingleObject(self.handle, 0) == 0 }
    }
}

#[cfg(windows)]
impl Drop for NamedEvent {
    fn drop(&mut self) {
        extern "system" {
            fn CloseHandle(h: isize) -> i32;
        }
        if self.handle != 0 {
            unsafe { CloseHandle(self.handle) };
            self.handle = 0;
        }
    }
}

#[cfg(not(windows))]
struct NamedEvent {
    existing: bool,
}

#[cfg(not(windows))]
impl NamedEvent {
    fn open_or_create(_name: &str) -> Self {
        Self { existing: false }
    }
    fn signal(&self) {}
    fn try_wait(&self) -> bool {
        false
    }
}

// ---------------------------------------------------------------------------
// PointerHighlight (`panel = 4`)
// ---------------------------------------------------------------------------

struct PointerGuard {
    stopped: Arc<AtomicBool>,
    handle: Option<thread::JoinHandle<()>>,
}

impl Drop for PointerGuard {
    fn drop(&mut self) {
        self.stopped.store(true, Ordering::SeqCst);
        if let Some(h) = self.handle.take() {
            let _ = h.join();
        }
    }
}

pub(in crate::tools) fn toggle_pointer(prefs: &Value) -> Res<()> {
    let lang = ui_lang();
    let quit = NamedEvent::open_or_create(r"Local\Picarina.PointerHighlight");
    if quit.existing {
        quit.signal();
        return Ok(());
    }
    let mut guard =
        show_pointer(prefs, quit).ok_or_else(|| tr_media_record_error_pointer_start(lang))?;
    if let Some(h) = guard.handle.take() {
        h.join()
            .map_err(|_| tr_media_record_error_pointer_failed(lang))?
    }
    Ok(())
}
fn begin_pointer_highlight(prefs: &Value) -> Option<PointerGuard> {
    let quit = NamedEvent::open_or_create(r"Local\Picarina.PointerHighlight");
    if quit.existing {
        return None;
    }
    show_pointer(prefs, quit)
}
fn show_pointer(prefs: &Value, quit: NamedEvent) -> Option<PointerGuard> {
    let ptr = prefs.get("Pointer").unwrap_or(&Value::Null);
    let radius = pref_i32(ptr, "Radius", 24).clamp(8, 72) as u32;
    let duration = pref_i32(ptr, "Duration", 460).clamp(100, 5000) as u32;
    let opacity = pref_i32(ptr, "Opacity", 42).clamp(5, 100) as u32;
    let halo = pref_bool(ptr, "Halo", true);
    let ripple = pref_bool(ptr, "Ripple", true);
    let crosshair = pref_bool(ptr, "Crosshair", false);
    let buttons = (if pref_bool(ptr, "Left", true) {
        1u32
    } else {
        0
    }) | (if pref_bool(ptr, "Right", true) { 2 } else { 0 })
        | (if pref_bool(ptr, "Middle", true) { 4 } else { 0 });
    let normal = parse_hex_color(&pref_str(ptr, "Normal", "#FFCA55"));
    let primary = parse_hex_color(&pref_str(ptr, "Primary", "#FF7158"));
    let secondary = parse_hex_color(&pref_str(ptr, "Secondary", "#82ACFF"));
    let auxiliary = parse_hex_color(&pref_str(ptr, "Auxiliary", "#4EE6BD"));

    let overlay = json!({
        "radius": radius,
        "duration": duration,
        "opacity": opacity,
        "halo": halo,
        "ripple": ripple,
        "crosshair": crosshair,
        "buttons": buttons,
        "normal": normal,
        "primary": primary,
        "secondary": secondary,
        "auxiliary": auxiliary
    });

    let stopped = Arc::new(AtomicBool::new(false));
    let bg_stopped = Arc::clone(&stopped);
    let pointer_title = tr_media_record_pointer_title(ui_lang());
    let handle = thread::spawn(move || {
        let _quit = quit;
        let make = |done: bool| {
            json!({
                "kind": "dialog",
                "owner": 0,
                "title": pointer_title,
                "body": "",
                "fields": [],
                "buttons": [],
                "width": 480,
                "height": 280,
                "panel": 4,
                "interval": 100,
                "done": done,
                "px": 0,
                "py": 0,
                "rw": 0,
                "rh": 0,
                "pw": 0,
                "ph": 0,
                "overlay": overlay
            })
        };
        let _ = live(make(false), None, |_code, _val| {
            if !bg_stopped.load(Ordering::SeqCst) && _quit.try_wait() {
                bg_stopped.store(true, Ordering::SeqCst);
            }
            if bg_stopped.load(Ordering::SeqCst) {
                return Ok(None);
            }
            Ok(Some((make(false), None)))
        });
    });

    Some(PointerGuard {
        stopped,
        handle: Some(handle),
    })
}

// ---------------------------------------------------------------------------
// SessionBar (`panel = 2`)
// ---------------------------------------------------------------------------

pub(in crate::tools) struct SessionState {
    label: Mutex<String>,
    lang: UiLang,
    audio: AtomicU32,
    failed: AtomicU32,
    started: AtomicBool,
    awaiting_start: AtomicBool,
    countdown: AtomicBool,
    separate: bool,
    has_audio: bool,
    stopped: AtomicBool,
    paused: AtomicBool,
    cancelled: AtomicBool,
}

impl SessionState {
    fn new() -> Self {
        Self::new_with_lang(ui_lang())
    }

    pub(super) fn new_with_lang(lang: UiLang) -> Self {
        Self {
            label: Mutex::new(tr_media_record_status_preparing(lang).into()),
            lang,
            audio: AtomicU32::new(0),
            failed: AtomicU32::new(0),
            started: AtomicBool::new(false),
            awaiting_start: AtomicBool::new(false),
            countdown: AtomicBool::new(false),
            separate: false,
            has_audio: false,
            stopped: AtomicBool::new(false),
            paused: AtomicBool::new(false),
            cancelled: AtomicBool::new(false),
        }
    }

    #[cfg(test)]
    pub(super) fn label_text(&self) -> String {
        self.label.lock().unwrap().clone()
    }

    pub(in crate::tools) fn say(&self, text: impl Into<String>) {
        if !self.stopped.load(Ordering::SeqCst) {
            *self.label.lock().unwrap() = text.into();
        }
    }

    fn set_countdown(&self, active: bool) {
        self.countdown.store(active, Ordering::SeqCst);
    }

    fn is_countdown(&self) -> bool {
        self.countdown.load(Ordering::SeqCst)
    }

    fn toggle_audio(&self, code: u32) -> Option<u32> {
        if !self.has_audio || self.is_stopped() {
            return None;
        }
        let bit = match code {
            25 => 2, // microphone
            26 => 1, // system
            _ => return None,
        };
        if !self.separate {
            self.failed.fetch_and(!bit, Ordering::SeqCst);
        }
        Some(self.audio.fetch_xor(bit, Ordering::SeqCst) ^ bit)
    }

    // Keep the worker unstarted until confirmation. A distinct button code
    // makes a queued second Start harmless once the countdown has begun.
    fn panel_action(&self, code: u32, shortcut: bool) -> Option<u32> {
        if matches!(code, 23 | 24) {
            self.cancelled.store(true, Ordering::SeqCst);
            self.finish();
            return None;
        }
        let choice = self.toggle_audio(code);
        if self.awaiting_start.load(Ordering::SeqCst) {
            if code == 27 || shortcut {
                self.awaiting_start.store(false, Ordering::SeqCst);
            }
        } else if code == 22 || shortcut {
            self.finish();
        } else if code == 21 && !self.is_stopped() {
            self.paused.fetch_xor(true, Ordering::SeqCst);
        }
        choice
    }

    fn sources(&self) -> u32 {
        if self.separate {
            3 & !self.failed.load(Ordering::SeqCst)
        } else {
            self.audio.load(Ordering::SeqCst)
        }
    }

    fn finish(&self) {
        self.awaiting_start.store(false, Ordering::SeqCst);
        self.countdown.store(false, Ordering::SeqCst);
        self.stopped.store(true, Ordering::SeqCst);
        self.paused.store(false, Ordering::SeqCst);
        *self.label.lock().unwrap() = tr_media_record_status_finishing(self.lang).into();
    }

    pub(in crate::tools) fn is_stopped(&self) -> bool {
        self.stopped.load(Ordering::SeqCst)
    }

    fn is_paused(&self) -> bool {
        self.paused.load(Ordering::SeqCst)
    }

    fn is_cancelled(&self) -> bool {
        self.cancelled.load(Ordering::SeqCst)
    }

    pub(in crate::tools) fn wait_ms(&self, ms: u64) {
        let target = Duration::from_millis(ms);
        let mut elapsed = Duration::ZERO;
        let mut last = Instant::now();
        while !self.is_stopped() && elapsed < target {
            if self.is_paused() {
                while self.is_paused() && !self.is_stopped() {
                    thread::sleep(Duration::from_millis(80));
                }
                last = Instant::now();
                continue;
            }
            elapsed += last.elapsed();
            last = Instant::now();
            if elapsed >= target {
                break;
            }
            let remaining = target - elapsed;
            thread::sleep(remaining.min(Duration::from_millis(100)));
        }
    }
}

pub(super) fn session_bar_model(
    state: &SessionState,
    target: capture::Rect,
    recording: bool,
    finished: bool,
) -> Value {
    let awaiting = state.awaiting_start.load(Ordering::SeqCst);
    let label = if awaiting {
        tr_record_panel_ready(state.lang).to_owned()
    } else {
        state.label.lock().unwrap().clone()
    };
    json!({
        "kind": "dialog",
        "owner": 0,
        "title": if awaiting { tr_record_panel_ready(state.lang) } else { tr_media_record_session_title(state.lang) },
        "body": "",
        "fields": [],
        "buttons": [],
        "width": 480,
        "height": 280,
        "panel": 2,
        "interval": 100,
        "done": finished,
        "px": target.x,
        "py": target.y,
        "rw": target.w,
        "rh": target.h,
        "pw": 0,
        "ph": 0,
        "overlay": {
            "label": label,
            "awaiting_start": awaiting,
            "can_pause": !awaiting,
            "recording": recording,
            "has_audio": state.has_audio,
            "audio": state.audio.load(Ordering::SeqCst),
            "audio_failed": state.failed.load(Ordering::SeqCst),
            "separate": state.separate,
            "countdown": state.is_countdown(),
            "started": state.started.load(Ordering::SeqCst) && !state.is_stopped() && !finished,
            "target_window": target.window as usize,
            "paused": state.is_paused(),
            "stopped": state.is_stopped()
        }
    })
}

pub(in crate::tools) struct SessionBar {
    stop_event: NamedEvent,
    state: Arc<SessionState>,
}

impl SessionBar {
    pub(in crate::tools) fn new(command: &str) -> Self {
        let stop_event = NamedEvent::open_or_create(&format!(r"Local\Picarina.Stop.{command}"));
        if stop_event.existing {
            stop_event.signal();
        }
        Self {
            stop_event,
            state: Arc::new(SessionState::new()),
        }
    }

    pub(in crate::tools) fn existing(&self) -> bool {
        self.stop_event.existing
    }

    pub(in crate::tools) fn run<W>(
        &self,
        target: capture::Rect,
        recording: bool,
        work: W,
    ) -> Res<bool>
    where
        W: FnOnce(Arc<SessionState>) -> Res<()> + Send + 'static,
    {
        if self.existing() {
            return Ok(false);
        }

        let mut work_opt = Some(work);
        let mut handle = None;
        let mut bar_err: Option<String> = None;

        let lang = self.state.lang;
        // A repeat while choosing the capture area must not authorize recording.
        if self.state.awaiting_start.load(Ordering::SeqCst) {
            self.stop_event.try_wait();
        }
        let initial = session_bar_model(&self.state, target, recording, false);
        let panel = live(initial, None, |code, _val| {
            let audio_choice = self.state.panel_action(code, self.stop_event.try_wait());
            if code == 24 {
                bar_err = Some(tr_media_record_error_no_room_for_controls(lang).into());
            }
            if let Some(work) =
                work_opt.take_if(|_| !self.state.awaiting_start.load(Ordering::SeqCst))
            {
                if self.state.is_stopped() {
                    return Ok(None);
                }
                let state = Arc::clone(&self.state);
                handle = Some(thread::spawn(move || work(state)));
            }
            if handle.as_ref().is_some_and(thread::JoinHandle::is_finished) {
                return Ok(None);
            }
            let mut model = session_bar_model(&self.state, target, recording, false);
            if let Some(mask) = audio_choice {
                // Only a deliberate click changes defaults. A disconnected
                // endpoint also changes the live mask, but isn't a preference.
                model["overlay"]["audio_choice"] = json!(mask);
            }
            Ok(Some((model, None)))
        });

        if let Some(h) = handle {
            if !h.is_finished() {
                self.state.cancelled.store(true, Ordering::SeqCst);
                self.state.finish();
            }
            h.join().map_err(|_| tr_media_error_worker(lang))??;
        } else {
            self.state.cancelled.store(true, Ordering::SeqCst);
        }

        panel?;
        if let Some(err) = bar_err {
            return Err(err);
        }
        Ok(!self.state.is_cancelled())
    }
}

// ---------------------------------------------------------------------------
// Recording implementation (`record` and `gif`)
// ---------------------------------------------------------------------------

fn record_segment(
    exe: &Path,
    args: &[String],
    state: &SessionState,
    duration: &mut Stopwatch,
) -> Res<()> {
    let mut child = start_ffmpeg(exe, args)?;
    let stderr = child.stderr.take();
    let err_thread = thread::spawn(move || {
        let mut s = String::new();
        if let Some(mut r) = stderr {
            let _ = r.read_to_string(&mut s);
        }
        s
    });
    duration.start();
    let status = loop {
        match child.try_wait().map_err(|e| e.to_string())? {
            Some(st) => break st,
            None => {
                if state.is_stopped() || state.is_paused() {
                    duration.stop();
                    if let Some(mut stdin) = child.stdin.take() {
                        let _ = stdin.write_all(b"q\n");
                        let _ = stdin.flush();
                    }
                    break child.wait().map_err(|e| e.to_string())?;
                }
                state.say(format_hms(duration.elapsed()));
                thread::sleep(Duration::from_millis(100));
            }
        }
    };
    duration.stop();
    let log = err_thread.join().unwrap_or_default();
    if !state.is_cancelled() {
        check_exit(status, &log)?;
    }
    Ok(())
}

fn check_recording_output(saved: bool, output: &Path, lang: UiLang) -> Res<bool> {
    if saved && !fs::metadata(output).is_ok_and(|m| m.is_file() && m.len() > 0) {
        return Err(tr_media_record_error_no_output(lang).into());
    }
    Ok(saved)
}

#[test]
fn recording_requires_nonempty_output_unless_cancelled() {
    let path = std::env::temp_dir().join(format!("picarina-{}.mp4", unique_token()));
    assert_eq!(check_recording_output(false, &path, UiLang::En), Ok(false));
    assert!(check_recording_output(true, &path, UiLang::En).is_err());
    fs::write(&path, b"").unwrap();
    assert!(check_recording_output(true, &path, UiLang::Ru).is_err());
    fs::write(&path, b"video").unwrap();
    assert_eq!(check_recording_output(true, &path, UiLang::Ru), Ok(true));
    fs::remove_file(path).unwrap();
}

pub(super) fn record(prefs: &Value, gif: bool) -> Res<()> {
    let lang = ui_lang();
    let mut bar = SessionBar::new(if gif { "gif" } else { "record" });
    if bar.existing() {
        return Ok(());
    }
    let exe = if gif { Some(encoder(prefs)?) } else { None };
    if !gif
        && !matches!(
            prefs["RecordingSource"].as_str(),
            None | Some("area" | "window")
        )
    {
        return Err(tr_media_record_error_unknown_mp4_source(lang).into());
    }
    let target = if !gif && prefs["RecordingSource"] == "window" {
        capture::recording_window()?
    } else {
        let frame = grab(if gif { 4 } else { 3 })?;
        if frame.action != 0 {
            return Ok(());
        }
        let (w, h) = frame.img.dimensions();
        capture::Rect {
            x: frame.x,
            y: frame.y,
            w,
            h,
            window: 0,
        }
    };
    let (rx, ry, rw, rh) = (target.x, target.y, target.w, target.h);
    if rw < 8 || rh < 8 {
        return Err(tr_media_record_error_area_too_small(lang).into());
    }

    let separate = !gif && pref_bool(prefs, "SeparateAudio", false);
    bar.state.awaiting_start.store(
        pref_bool(prefs, "ConfirmRecording", false),
        Ordering::SeqCst,
    );
    if !gif {
        let state = Arc::get_mut(&mut bar.state).unwrap();
        state.has_audio = true;
        state.separate = separate;
        state
            .audio
            .store(clot::modes(prefs, lang)?.0, Ordering::SeqCst);
    }
    let mode = prefs["RecordingOutput"].as_str().unwrap_or("both");
    let cache = std::env::temp_dir().join("Picarina").join("recordings");
    let staging = if matches!(mode, "copy" | "ask") {
        cache.clone()
    } else {
        pref_folder(prefs)
    };
    let folder = staging.join(format!(".picarina-recording-{}", unique_token()));
    fs::create_dir_all(&folder).map_err(|e| e.to_string())?;
    let ext = if gif { ".gif" } else { ".mp4" };
    let output = folder.join(format!("result{ext}"));

    let tracks = if separate {
        Some(Arc::new(clot::temporary_tracks_lang(&folder, lang).inspect_err(|_| {
            let _ = fs::remove_dir(&folder);
        })?))
    } else {
        None
    };
    let worker_tracks = tracks.clone();
    let pre_roll = pref_i32(prefs, "PreRoll", 3).max(0);
    let gif_fps = pref_i32(prefs, "GifFps", 12);
    let highlight = pref_bool(prefs, "HighlightWhileRecording", false);
    let prefs_owned = prefs.clone();
    let folder_worker = folder.clone();
    let output_worker = output.clone();

    let run_result = bar.run(target, true, move |state| {
        if pre_roll > 0 {
            state.set_countdown(true);
        }
        for i in (1..=pre_roll).rev() {
            if state.is_stopped() {
                break;
            }
            state.say(tr_record_audio_countdown(state.lang, &i.to_string()));
            state.wait_ms(1000);
        }
        state.set_countdown(false);
        if state.is_stopped() {
            state.cancelled.store(true, Ordering::SeqCst);
            return Ok(());
        }
        let Some(exe_worker) = exe else {
            return clot::record(
                &prefs_owned,
                &output_worker,
                target,
                &state,
                worker_tracks.as_deref(),
            );
        };
        let mut entries: Vec<String> = Vec::new();
        let mut elapsed = Stopwatch::new();
        while !state.is_stopped() {
            if state.is_paused() {
                state.say(format_hms(elapsed.elapsed()));
                thread::sleep(Duration::from_millis(100));
                continue;
            }
            let name = format!("part{:04}.mkv", entries.len());
            let part = folder_worker.join(&name);
            let part_str = part.to_string_lossy().into_owned();
            let args = capture_arguments(rx, ry, rw, rh, &prefs_owned, &part_str)?;
            let _hl = if highlight {
                begin_pointer_highlight(&prefs_owned)
            } else {
                None
            };
            record_segment(&exe_worker, &args, &state, &mut elapsed)?;
            drop(_hl);

            if fs::metadata(&part).is_ok_and(|m| m.len() > 0) {
                entries.push(format!("file {name}"));
            }
            if !state.is_stopped() && !state.is_paused() {
                return Err(tr_media_record_error_exited_unexpectedly(state.lang).into());
            }
        }
        if state.is_cancelled() || entries.is_empty() {
            return Ok(());
        }
        let list = folder_worker.join("parts.ffconcat");
        let list_content = entries.join("\n") + "\n";
        fs::write(&list, list_content.as_bytes()).map_err(|e| e.to_string())?;
        let merge_args = merge_arguments(
            &list.to_string_lossy(),
            &output_worker.to_string_lossy(),
            gif_fps,
        )?;
        run_ffmpeg(&exe_worker, &merge_args, &|| false)
    });

    // Free the stop event before the card waits for a reply.
    let selected = bar.state.audio.load(Ordering::SeqCst);
    let failed = bar.state.failed.load(Ordering::SeqCst);
    drop(bar);
    let mut output = output;
    let run_result = run_result.and_then(|saved| check_recording_output(saved, &output, lang));
    let run_result = match (run_result, tracks) {
        (Ok(true), Some(file)) => {
            let mixed = folder.join("mixed.mp4");
            match clot::choose_mix(&output, &file, &mixed, selected, failed) {
                Ok(Some(path)) => {
                    output = path;
                    Ok(true)
                }
                Ok(None) => Ok(false),
                Err(e) => return Err(tr_media_record_error_preserved_at(lang, &e, &output.display().to_string())),
            }
        }
        (result, _) => result,
    };
    let cleanup = |folder: &Path| {
        if let Ok(rd) = fs::read_dir(folder) {
            for entry in rd.flatten() {
                let p = entry.path();
                let name = entry.file_name();
                let s = name.to_string_lossy();
                if s.starts_with("part") && s.ends_with(".mkv") {
                    let _ = fs::remove_file(&p);
                }
            }
        }
        let _ = fs::remove_file(folder.join("parts.ffconcat"));
        let _ = fs::remove_file(folder.join("mixed.mp4"));
        let _ = fs::remove_file(folder.join("result.mp4"));
        let _ = fs::remove_file(folder.join("result.gif"));
        if fs::read_dir(folder)
            .ok()
            .is_some_and(|mut d| d.next().is_none())
        {
            let _ = fs::remove_dir(folder);
        }
    };

    match run_result {
        Ok(false) => {
            cleanup(&folder);
            Ok(())
        }
        Ok(true) => {
            let action = recording_action(mode, || {
                dialog(recording_question(lang), None).map_or(5, |(code, _)| code)
            });
            let dest_dir = if action == RecordingAction::Copy {
                cache.join(format!("clip-{}", unique_token()))
            } else {
                pref_folder(prefs)
            };
            let stem = format_name(&pref_pattern(prefs), rw, rh, 1);
            match move_new(&output, &dest_dir, &stem, ext) {
                Ok(dest) => {
                    cleanup(&folder);
                    deliver_recording(
                        &dest,
                        gif,
                        action,
                        pref_bool(prefs, "RecordingNotify", true),
                        lang,
                        || {
                            check_recording_output(true, &dest, lang)?;
                            copy_files(std::slice::from_ref(&dest))?;
                            prune_recording_cache(&cache, &dest);
                            Ok(())
                        },
                        |model| dialog(model, None).map(|(code, _)| code),
                    )
                }
                Err(e) => {
                    if !gif {
                        Err(tr_media_record_error_preserved_at(
                            lang,
                            &e,
                            &output.display().to_string(),
                        ))
                    } else if has_recorded_segments(&folder) {
                        Err(tr_media_record_error_segments_remain(
                            lang,
                            &e,
                            &folder.display().to_string(),
                        ))
                    } else {
                        cleanup(&folder);
                        Err(e)
                    }
                }
            }
        }
        Err(e) => {
            if has_recorded_segments(&folder) {
                Err(tr_media_record_error_segments_remain(
                    lang,
                    &e,
                    &folder.display().to_string(),
                ))
            } else {
                cleanup(&folder);
                Err(e)
            }
        }
    }
}

fn has_recorded_segments(folder: &Path) -> bool {
    fs::read_dir(folder).ok().is_some_and(|rd| {
        rd.flatten().any(|entry| {
            let name = entry.file_name();
            let s = name.to_string_lossy();
            s.starts_with("part")
                && s.ends_with(".mkv")
                && entry.metadata().is_ok_and(|m| m.len() > 0)
        })
    })
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum RecordingAction {
    Save,
    Copy,
    Both,
}

fn recording_action(mode: &str, ask: impl FnOnce() -> u32) -> RecordingAction {
    use RecordingAction::*;
    match mode {
        "save" => Save,
        "copy" => Copy,
        "ask" => match ask() {
            11 => Copy,
            12 => Both,
            _ => Save, // Closing the dialog must not discard a finished recording.
        },
        _ => Both,
    }
}

fn recording_question(lang: UiLang) -> Value {
    dialog_model(
        tr_capture_other_after_recording(lang),
        tr_media_record_ask_output(lang),
        vec![],
        &[
            tr_capture_value_save_only(lang),
            tr_capture_value_copy_only(lang),
            tr_capture_value_save_and_copy(lang),
        ],
        590,
        220,
    )
}

fn deliver_recording(
    path: &Path,
    gif: bool,
    action: RecordingAction,
    notify: bool,
    lang: UiLang,
    mut copy: impl FnMut() -> Res<()>,
    card: impl FnOnce(Value) -> Res<u32>,
) -> Res<()> {
    let preserved =
        |e: String| tr_media_record_error_preserved_at(lang, &e, &path.display().to_string());
    let failure = if action == RecordingAction::Save {
        None
    } else {
        copy().err()
    };
    if !notify && failure.is_none() {
        return Ok(());
    }
    let model = recording_card_lang(path, gif, action, failure.is_some(), lang);
    match card(model) {
        Ok(1) => workflow::show_file(path, false),
        Ok(14) => copy().map_err(preserved),
        Ok(15) => workflow::show_file(path, true),
        Err(_) => failure.map_or(Ok(()), |e| Err(preserved(e))),
        _ => Ok(()),
    }
}

// CF_HDROP references a live file even after the worker exits. Only prune
// old clips after a new recording has successfully replaced the clipboard.
fn prune_recording_cache(cache: &Path, current: &Path) {
    use std::os::windows::fs::MetadataExt;
    const REPARSE_POINT: u32 = 0x400;
    let Ok(entries) = fs::read_dir(cache) else {
        return;
    };
    for dir in entries.flatten() {
        let name = dir.file_name();
        let Some(token) = name.to_str().and_then(|n| n.strip_prefix("clip-")) else {
            continue;
        };
        if token.len() != 32
            || !token.bytes().all(|b| b.is_ascii_hexdigit())
            || !dir
                .metadata()
                .is_ok_and(|m| m.is_dir() && m.file_attributes() & REPARSE_POINT == 0)
            || current.parent() == Some(dir.path().as_path())
        {
            continue;
        }
        let Ok(files) = fs::read_dir(dir.path()) else {
            continue;
        };
        for file in files.flatten() {
            let path = file.path();
            let ext = path.extension().and_then(|s| s.to_str());
            if !matches!(ext, Some("mp4" | "gif")) {
                continue;
            }
            let Ok(meta) = file.metadata() else { continue };
            let age = meta.modified().ok().and_then(|t| t.elapsed().ok());
            if meta.is_file() && age.is_some_and(|d| d >= Duration::from_secs(86400)) {
                let _ = fs::remove_file(path);
            }
        }
        let _ = fs::remove_dir(dir.path());
    }
}

pub(super) fn recording_card_lang(
    path: &Path,
    gif: bool,
    action: RecordingAction,
    retry: bool,
    lang: UiLang,
) -> Value {
    let verb = if retry {
        tr_capture_card_could_not_copy(lang)
    } else {
        match action {
            RecordingAction::Save => tr_media_record_card_saved(lang),
            RecordingAction::Copy => tr_capture_card_copied_to_clipboard(lang),
            RecordingAction::Both => tr_media_record_card_both(lang),
        }
    };
    json!({
        "kind": "card", "recording": if gif { "GIF" } else { "MP4" },
        "title": path.file_name().unwrap_or_default().to_string_lossy(),
        "verb": verb, "folder": true, "retry": retry
    })
}

#[test]
fn recording_output_actions_and_manual_copy() {
    use RecordingAction::*;
    let path = Path::new("clip.mp4");
    for (mode, action) in [("save", Save), ("copy", Copy), ("both", Both)] {
        assert_eq!(recording_action(mode, || panic!()), action);
        let mut copies = 0;
        deliver_recording(
            path,
            false,
            action,
            false,
            UiLang::En,
            || {
                copies += 1;
                Ok(())
            },
            |_| panic!(),
        )
        .unwrap();
        assert_eq!(copies, i32::from(action != Save));
    }
    for (code, action) in [(5, Save), (10, Save), (11, Copy), (12, Both)] {
        assert_eq!(recording_action("ask", || code), action);
    }
    assert_eq!(
        recording_question(UiLang::Ru)["buttons"][2],
        "Сохранить и скопировать"
    );
    let mut copies = 0;
    deliver_recording(
        path,
        false,
        Save,
        true,
        UiLang::En,
        || {
            copies += 1;
            Ok(())
        },
        |model| {
            assert_eq!(model["verb"], "Saved");
            Ok(14)
        },
    )
    .unwrap();
    assert_eq!(copies, 1);
    let mut attempts = 0;
    deliver_recording(
        path,
        false,
        Copy,
        false,
        UiLang::Ru,
        || {
            attempts += 1;
            if attempts == 1 {
                Err("busy".into())
            } else {
                Ok(())
            }
        },
        |model| {
            assert_eq!(model["retry"], true);
            Ok(14)
        },
    )
    .unwrap();
    assert_eq!(attempts, 2);
}

#[test]
fn recording_cache_retains_current_and_recent_files() {
    let cache = std::env::temp_dir().join(format!("picarina-clips-{}", unique_token()));
    let clip = |name: &str| {
        let dir = cache.join(format!("clip-{}", unique_token()));
        fs::create_dir_all(&dir).unwrap();
        let path = dir.join(name);
        fs::write(&path, b"clip").unwrap();
        path
    };
    let current = clip("current.mp4");
    let old = clip("old.gif");
    let recent = clip("recent.mp4");
    let unrelated = clip("keep.txt");
    for path in [&old, &current, &unrelated] {
        let file = fs::OpenOptions::new().write(true).open(path).unwrap();
        file.set_modified(std::time::SystemTime::now() - Duration::from_secs(90000))
            .unwrap();
    }
    prune_recording_cache(&cache, &current);
    assert!(!old.exists());
    assert!(current.exists() && recent.exists() && unrelated.exists());
    fs::remove_dir_all(cache).unwrap();
}

#[test]
fn recording_success_uses_result_card_only() {
    for (name, gif) in [("clip.mp4", false), ("clip.gif", true)] {
        let path = Path::new(name);
        let model = recording_card_lang(path, gif, RecordingAction::Both, false, UiLang::En);
        assert_eq!(model["kind"], "card");
        assert_eq!(model["title"], name);
        assert_eq!(model["recording"], if gif { "GIF" } else { "MP4" });
        assert!(model.get("buttons").is_none());
        assert_eq!(model["verb"], "Saved and copied");
        let failed = recording_card_lang(path, gif, RecordingAction::Copy, true, UiLang::En);
        assert_eq!(failed["retry"], true);
        assert_eq!(failed["verb"], "Could not copy");
    }
}

#[test]
fn confirmation_waits_for_start_or_repeat_and_remembers_only_user_toggles() {
    let target = capture::Rect { x: 0, y: 0, w: 640, h: 480, window: 0 };
    for shortcut in [false, true] {
        let mut state = SessionState::new_with_lang(UiLang::En);
        state.has_audio = true;
        state.awaiting_start.store(true, Ordering::SeqCst);
        for code in [20, 21, 22, 20] {
            assert_eq!(state.panel_action(code, false), None);
            let model = session_bar_model(&state, target, true, false);
            assert_eq!(model["overlay"]["awaiting_start"], true);
            assert_eq!(model["overlay"]["can_pause"], false);
            assert_eq!(model["overlay"]["label"], "Ready");
            assert!(!state.is_stopped() && !state.is_countdown() && !state.is_paused());
        }
        assert_eq!(state.panel_action(25, false), Some(2));
        assert_eq!(state.panel_action(26, false), Some(3));
        assert_eq!(state.panel_action(25, false), Some(1));
        assert!(state.awaiting_start.load(Ordering::SeqCst));
        state.panel_action(if shortcut { 20 } else { 27 }, shortcut);
        assert!(!state.awaiting_start.load(Ordering::SeqCst));
        assert_eq!(state.sources(), 1);
        state.panel_action(27, false);
        assert!(!state.is_stopped());
        assert_eq!(state.panel_action(26, false), Some(0));
        state.panel_action(20, true);
        assert!(state.is_stopped() && !state.is_cancelled());
        assert_eq!(state.panel_action(25, false), None);
    }
    for code in [23, 24] {
        let state = SessionState::new();
        state.awaiting_start.store(true, Ordering::SeqCst);
        assert_eq!(state.panel_action(25, false), None); // GIF has no audio.
        state.panel_action(code, true);
        assert!(state.is_stopped() && state.is_cancelled());
    }
}

#[test]
fn session_bar_overlay_contract_and_countdown_en_ru() {
    let target = capture::Rect {
        x: 100,
        y: 200,
        w: 640,
        h: 360,
        window: 42,
    };
    for (lang, expected_title, expected_countdown) in [
        (UiLang::En, "Capture in progress", "Start in 3s"),
        (UiLang::Ru, "Идёт захват", "Старт через 3 с"),
    ] {
        let mut state = SessionState::new_with_lang(lang);
        state.has_audio = true;
        state.separate = true;
        // No pre-roll: opening the bar does not imply a captured frame.
        assert_eq!(
            session_bar_model(&state, target, true, false)["overlay"]["started"],
            false
        );
        state.set_countdown(true);
        state.say(tr_record_audio_countdown(lang, "3"));
        let model = session_bar_model(&state, target, true, false);
        assert_eq!(model["title"], expected_title);
        assert_eq!(model["px"], 100);
        assert_eq!(model["py"], 200);
        assert_eq!(model["rw"], 640);
        assert_eq!(model["rh"], 360);
        assert_eq!(model["overlay"]["label"], expected_countdown);
        assert_eq!(model["overlay"]["countdown"], true);
        assert_eq!(model["overlay"]["recording"], true);
        assert_eq!(model["overlay"]["has_audio"], true);
        assert_eq!(model["overlay"]["separate"], true);
        assert_eq!(model["overlay"]["can_pause"], true);
        assert_eq!(model["overlay"]["target_window"], 42);
        assert_eq!(model["overlay"]["audio"], 0);
        assert_eq!(model["overlay"]["audio_failed"], 0);

        state.set_countdown(false);
        assert_eq!(
            session_bar_model(&state, target, true, false)["overlay"]["started"],
            false
        );
        state.started.store(true, Ordering::SeqCst);
        state.toggle_audio(25);
        state.say("00:00:07");
        let live_model = session_bar_model(&state, target, true, false);
        assert_eq!(live_model["overlay"]["label"], "00:00:07");
        assert_eq!(live_model["overlay"]["countdown"], false);
        assert_eq!(live_model["overlay"]["started"], true);
        state.paused.store(true, Ordering::SeqCst);
        assert_eq!(
            session_bar_model(&state, target, true, false)["overlay"]["paused"],
            true
        );
        assert_eq!(live_model["overlay"]["audio"], 2);

        state.finish();
        let done_model = session_bar_model(&state, target, true, true);
        assert_eq!(done_model["overlay"]["started"], false);
        assert_eq!(done_model["overlay"]["stopped"], true);
        assert_eq!(done_model["overlay"]["countdown"], false);
        assert_eq!(
            done_model["overlay"]["label"],
            tr_media_record_status_finishing(lang)
        );
    }
}
