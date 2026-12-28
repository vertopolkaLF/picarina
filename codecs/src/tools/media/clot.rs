//! Synchronous recording on the SessionBar worker. ABI mirrors vendor/clot/clot.h.
use super::*;
use std::ffi::c_void;
use std::os::windows::{ffi::OsStrExt, fs::OpenOptionsExt, io::AsRawHandle};

const LIVE_AUDIO: u32 = 256;
const SYSTEM: u32 = 1;
const MIC: u32 = 2;

#[repr(C)]
#[derive(Default)]
struct Progress {
    width: u32,
    height: u32,
    frames: u32,
    ticks: u32,
}

#[repr(C)]
struct Options {
    path: *const u16,
    microphone: *const u16,
    window: isize,
    x: i32,
    y: i32,
    width: i32,
    height: i32,
    source: u32,
    duration_ms: u32,
    fps: u32,
    audio: u32,
    flags: u32,
    control: unsafe extern "C" fn(*mut c_void, u32, *const Progress) -> i32,
    context: *mut c_void,
    tracks: *mut c_void,
}

extern "C" {
    fn clot_mix(video: *const u16, tracks: *mut c_void, output: *const u16, sources: u32) -> i32;
    fn clot_record(options: *const Options, result: *mut Progress) -> i32;
}

struct Control<'a> {
    state: &'a SessionState,
    fps: u32,
    label: Option<u32>,
}

unsafe extern "C" fn control(ctx: *mut c_void, event: u32, progress: *const Progress) -> i32 {
    let c = &mut *ctx.cast::<Control>();
    if c.state.is_stopped() {
        return 2;
    }
    let failed = (event >> 8) & 3;
    if failed != 0 {
        c.state.failed.fetch_or(failed, Ordering::SeqCst);
        if !c.state.separate {
            c.state.audio.fetch_and(!failed, Ordering::SeqCst);
        }
    }
    if (*progress).frames > 0 && !c.state.started.load(Ordering::Relaxed) {
        c.state.started.store(true, Ordering::SeqCst);
    }
    let paused = c.state.is_paused();
    let seconds = (*progress).ticks / c.fps;
    if c.label != Some(seconds) {
        let elapsed = format_hms(Duration::from_secs(seconds.into()));
        c.state.say(elapsed);
        c.label = Some(seconds);
    }
    i32::from(paused) | ((c.state.sources() as i32) << 2)
}

pub(super) fn modes(prefs: &Value, lang: UiLang) -> Res<(u32, u32)> {
    let audio = match prefs["AudioMode"].as_str() {
        Some("system") => 1,
        Some("mic") => 2,
        Some("both") => 3,
        Some("none") | None => 0,
        _ => return Err(tr_media_record_error_unknown_audio_mode(lang).into()),
    };
    let mut flags = match prefs["Resolution"].as_str() {
        Some("1080p") => 0,
        Some("4k") => 16,
        _ => 128,
    };
    if !pref_bool(prefs, "CaptureMouse", true) {
        flags |= 1;
    }
    if pref_bool(prefs, "ZoomOnClick", false) {
        flags |= 2;
    }
    if prefs["VideoCodec"] == "hevc" {
        flags |= 32;
    }
    if pref_bool(prefs, "HighlightWhileRecording", false) {
        flags |= 64;
    }
    Ok((audio, flags))
}

pub(in crate::tools::media) fn format_failure(
    lang: UiLang,
    hr: i32,
    audio: u32,
    flags: u32,
    is_window: bool,
) -> String {
    let code = format!("{hr:08X}");
    let mut message = tr_media_record_error_mp4_failed(lang, &code);
    if audio & 2 != 0 {
        message.push(' ');
        message.push_str(tr_media_record_error_check_microphone(lang));
    }
    if flags & 32 != 0 {
        message.push(' ');
        message.push_str(tr_media_record_error_hevc_encoder(lang));
    }
    if is_window {
        message.push(' ');
        message.push_str(tr_media_record_error_window_capture(lang));
    }
    message
}

pub(super) fn record(
    prefs: &Value,
    output: &Path,
    target: capture::Rect,
    state: &SessionState,
    tracks: Option<&fs::File>,
) -> Res<()> {
    let lang = state.lang;
    let (_, mut flags) = modes(prefs, lang)?;
    let audio = state.sources();
    // A manually enabled desktop overlay is already visible to GDI, but not WGC.
    if target.window == 0
        && flags & 64 != 0
        && NamedEvent::open_or_create(r"Local\Picarina.PointerHighlight").existing
    {
        flags &= !64;
    }
    let path: Vec<_> = output.as_os_str().encode_wide().chain([0]).collect();
    let mic: Vec<_> = pref_str(prefs, "Audio", "")
        .encode_utf16()
        .chain([0])
        .collect();
    let fps = pref_i32(prefs, "Fps", 30).clamp(1, 60) as u32;
    let mut ctx = Control {
        state,
        fps,
        label: None,
    };
    let options = Options {
        path: path.as_ptr(),
        microphone: mic.as_ptr(),
        window: target.window,
        x: target.x,
        y: target.y,
        width: target.w as i32,
        height: target.h as i32,
        source: u32::from(target.window != 0),
        duration_ms: 0,
        fps,
        audio,
        flags: flags | LIVE_AUDIO,
        tracks: tracks.map_or(std::ptr::null_mut(), |file| file.as_raw_handle()),
        control,
        context: (&mut ctx as *mut Control).cast(),
    };
    let mut progress = Progress::default();
    // Clot borrows strings and context only for this synchronous call.
    let hr = unsafe { clot_record(&options, &mut progress) };
    if hr == 0 || state.is_cancelled() || (hr == 1 && state.is_stopped()) {
        return Ok(());
    }
    Err(format_failure(lang, hr, audio, flags, target.window != 0))
}

#[cfg(test)]
pub(super) fn temporary_tracks(folder: &Path) -> Res<fs::File> {
    temporary_tracks_lang(folder, ui_lang())
}

pub(super) fn temporary_tracks_lang(folder: &Path, lang: UiLang) -> Res<fs::File> {
    // No share access. Windows removes the scratch audio on last close, even
    // if the worker crashes while the review dialog is open.
    fs::OpenOptions::new()
        .create_new(true)
        .read(true)
        .write(true)
        .share_mode(0)
        .custom_flags(0x0400_0000) // FILE_FLAG_DELETE_ON_CLOSE
        .open(folder.join("sources.pcm"))
        .map_err(|e| tr_record_audio_error_temp_tracks(lang, &e.to_string()))
}

pub(super) fn format_export_failure(lang: UiLang, hr: i32) -> String {
    tr_record_audio_error_export_failed(lang, &format!("{hr:08X}"))
}

fn write_mix(video: &Path, file: &fs::File, output: &Path, selected: u32, lang: UiLang) -> Res<()> {
    let src: Vec<_> = video.as_os_str().encode_wide().chain([0]).collect();
    let dst: Vec<_> = output.as_os_str().encode_wide().chain([0]).collect();
    let hr = unsafe { clot_mix(src.as_ptr(), file.as_raw_handle(), dst.as_ptr(), selected) };
    if hr < 0 {
        // Clot removes its own partial export. The destination may already
        // have existed before this attempt and must be left untouched.
        return Err(format_export_failure(lang, hr));
    }
    Ok(())
}

pub(super) fn mix_dialog_body(lang: UiLang, failed: u32) -> &'static str {
    match failed {
        MIC => tr_record_audio_mix_body_mic_unavailable(lang),
        SYSTEM => tr_record_audio_mix_body_system_unavailable(lang),
        3 => tr_record_audio_mix_body_both_unavailable(lang),
        _ => tr_record_audio_mix_body_choose(lang),
    }
}

pub(super) fn mix_dialog_model(lang: UiLang, body: &str, selected: u32) -> Value {
    dialog_model(
        tr_record_audio_mix_title(lang),
        body,
        vec![
            field_switch(tr_record_audio_mix_microphone(lang), selected & MIC != 0, true),
            field_switch(
                tr_record_audio_mix_system_audio(lang),
                selected & SYSTEM != 0,
                true,
            ),
        ],
        &[
            tr_record_audio_mix_discard(lang),
            tr_record_audio_mix_save_mp4(lang),
        ],
        490,
        320,
    )
}

pub(super) fn choose_mix(
    video: &Path,
    file: &fs::File,
    output: &Path,
    mut selected: u32,
    failed: u32,
) -> Res<Option<PathBuf>> {
    let lang = ui_lang();
    let mut body = mix_dialog_body(lang, failed).to_owned();
    loop {
        let model = mix_dialog_model(lang, &body, selected);
        let (code, reply) = dialog(model, None)?;
        if code != 11 {
            return Ok(None);
        }
        let values = reply_values(&reply);
        if values.len() != 2 {
            return Err(tr_record_audio_error_missing_choices(lang).into());
        }
        selected = u32::from(values[0] == "true") * MIC | u32::from(values[1] == "true") * SYSTEM;
        if selected == 0 {
            return Ok(Some(video.to_owned()));
        }
        // The UI caller may use an STA. Media Foundation runs on a fresh MTA.
        let result = thread::scope(|scope| {
            scope
                .spawn(|| write_mix(video, file, output, selected, lang))
                .join()
        })
        .map_err(|_| tr_record_audio_error_worker(lang))?;
        match result {
            Ok(()) => return Ok(Some(output.to_owned())),
            Err(message) => body = message,
        }
    }
}

#[test]
fn recording_starts_on_first_frame() {
    let state = SessionState::new_with_lang(UiLang::En);
    let mut ctx = Control {
        state: &state,
        fps: 30,
        label: None,
    };
    let ptr = (&mut ctx as *mut Control).cast();
    let mut progress = Progress::default();
    unsafe { control(ptr, 0, &progress) };
    assert!(!state.started.load(Ordering::SeqCst));
    progress.frames = 1;
    unsafe { control(ptr, 0, &progress) };
    assert!(state.started.load(Ordering::SeqCst));
}

#[test]
fn recording_modes() {
    assert_eq!(modes(&json!({}), UiLang::En).unwrap(), (0, 128));
    assert_eq!(
        modes(
            &json!({"Audio":"USB","AudioMode":"none","Resolution":"1080p"}),
            UiLang::En
        )
        .unwrap(),
        (0, 0)
    );
    assert_eq!(
        modes(
            &json!({"AudioMode":"both","Resolution":"4k","CaptureMouse":false,
        "ZoomOnClick":true,"HighlightWhileRecording":true,"VideoCodec":"hevc"}),
            UiLang::Ru
        )
        .unwrap(),
        (3, 115)
    );
    assert_eq!(
        modes(&json!({"AudioMode":"invalid"}), UiLang::En).unwrap_err(),
        "Unknown recording audio mode."
    );
    assert_eq!(
        modes(&json!({"AudioMode":"invalid"}), UiLang::Ru).unwrap_err(),
        "Неизвестный режим записи звука."
    );
}

#[test]
fn synthetic_session_abi() {
    let output = std::env::temp_dir().join(format!("clot-{}.mp4", unique_token()));
    let path: Vec<_> = output.as_os_str().encode_wide().chain([0]).collect();
    let state = SessionState::new();
    let mut ctx = Control {
        state: &state,
        fps: 30,
        label: None,
    };
    let mut progress = Progress::default();
    let options = Options {
        path: path.as_ptr(),
        microphone: std::ptr::null(),
        window: 0,
        x: 0,
        y: 0,
        width: 0,
        height: 0,
        source: 2,
        duration_ms: 200,
        fps: 30,
        audio: 0,
        flags: 128 | LIVE_AUDIO,
        tracks: std::ptr::null_mut(),
        control,
        context: (&mut ctx as *mut Control).cast(),
    };
    assert_eq!(unsafe { clot_record(&options, &mut progress) }, 0);
    assert_eq!(
        (progress.width, progress.height, progress.ticks),
        (1920, 1080, 6)
    );
    assert!(progress.frames > 0);
    assert_eq!(state.label_text(), "00:00:00");
    let data = fs::read(&output).unwrap();
    fs::remove_file(output).unwrap();
    assert_eq!(&data[4..8], b"ftyp");
}

#[test]
fn both_audio_modes_and_failures() {
    let mut state = SessionState::new();
    state.has_audio = true;
    assert_eq!(state.sources(), 0);
    state.toggle_audio(25);
    assert_eq!(state.sources(), MIC);
    state.toggle_audio(26);
    assert_eq!(state.sources(), MIC | SYSTEM);
    state.toggle_audio(25);
    assert_eq!(state.sources(), SYSTEM);
    state.separate = true;
    state.toggle_audio(26);
    assert_eq!(state.audio.load(Ordering::SeqCst), 0);
    assert_eq!(state.sources(), MIC | SYSTEM);
    let mut ctx = Control {
        state: &state,
        fps: 30,
        label: None,
    };
    let request = unsafe {
        control(
            (&mut ctx as *mut Control).cast(),
            MIC << 8,
            &Progress::default(),
        )
    };
    assert_eq!(request, (SYSTEM << 2) as i32);
    assert_eq!(state.label_text(), "00:00:00");
    state.finish();
    state.toggle_audio(26);
    assert_eq!(state.audio.load(Ordering::SeqCst), 0);
}

#[test]
fn review_remuxes_compressed_video_and_removes_scratch_audio() {
    use std::io::Write;
    let dir = std::env::temp_dir().join(format!("mix-{}", unique_token()));
    fs::create_dir(&dir).unwrap();
    let video = dir.join("video.mp4");
    let path: Vec<_> = video.as_os_str().encode_wide().chain([0]).collect();
    let mut tracks = temporary_tracks(&dir).unwrap();
    let state = SessionState::new();
    let mut ctx = Control {
        state: &state,
        fps: 30,
        label: None,
    };
    let options = Options {
        path: path.as_ptr(),
        microphone: std::ptr::null(),
        window: 0,
        x: 0,
        y: 0,
        width: 0,
        height: 0,
        source: 2,
        duration_ms: 400,
        fps: 30,
        audio: 0,
        flags: 128 | LIVE_AUDIO,
        control,
        context: (&mut ctx as *mut Control).cast(),
        tracks: tracks.as_raw_handle(),
    };
    let mut progress = Progress::default();
    assert_eq!(unsafe { clot_record(&options, &mut progress) }, 0);
    assert_eq!(tracks.metadata().unwrap().len(), 19200 * 8);
    use std::io::Seek;
    tracks.rewind().unwrap();
    let samples: Vec<u8> = (0..19200)
        .flat_map(|i| {
            let a: i16 = if i % 96 < 48 { 9000 } else { -9000 };
            let b: i16 = if i % 48 < 24 { 6000 } else { -6000 };
            [a, a, b, b].into_iter().flat_map(i16::to_le_bytes)
        })
        .collect();
    tracks.write_all(&samples).unwrap();
    for source in 1..=3 {
        let out = dir.join(format!("selected{source}.mp4"));
        write_mix(&video, &tracks, &out, source, UiLang::Ru).unwrap();
        let data = fs::read(&out).unwrap();
        assert!(write_mix(&video, &tracks, &out, source, UiLang::Ru).is_err());
        assert_eq!(fs::read(&out).unwrap(), data);
        assert!(data.windows(4).any(|w| w == b"soun"));
        assert!(data.windows(4).any(|w| w == b"vide"));
        if let Ok(exe) = encoder(&json!({})) {
            use std::os::windows::process::CommandExt;
            let decode = |path: &Path, args: &[&str]| {
                let cmd = std::process::Command::new(&exe)
                    .creation_flags(0x08000000)
                    .args(["-v", "error", "-i"])
                    .arg(path)
                    .args(args)
                    .arg("-")
                    .output()
                    .unwrap();
                assert!(cmd.status.success(), "{:?}", cmd.stderr);
                cmd.stdout
            };
            let copy = ["-an", "-c:v", "copy", "-f", "h264"];
            assert_eq!(decode(&video, &copy), decode(&out, &copy));
            let pcm = decode(&out, &["-vn", "-ac", "1", "-f", "s16le"]);
            assert!(pcm.len() >= 2 * 18000);
            // The system test signal is 500 Hz and the mic is 1000 Hz.
            // Check magnitude independently of the AAC encoder delay.
            for (bit, hz) in [(SYSTEM, 500.0), (MIC, 1000.0)] {
                let (mut re, mut im) = (0.0, 0.0);
                for (i, sample) in pcm[8000..32000].chunks_exact(2).enumerate() {
                    let phase = std::f64::consts::TAU * hz * i as f64 / 48000.0;
                    let value = i16::from_le_bytes([sample[0], sample[1]]) as f64;
                    re += phase.cos() * value;
                    im += phase.sin() * value;
                }
                let level = re.hypot(im) / 12000.0;
                assert_eq!(
                    level > 500.0,
                    source & bit != 0,
                    "mix {source} at {hz} Hz: {level}"
                );
            }
        }
    }
    drop(tracks);
    assert!(!dir.join("sources.pcm").exists());
    fs::remove_dir_all(dir).unwrap();
}

#[test]
fn mix_dialog_and_audio_errors_en_and_ru() {
    let en = mix_dialog_model(UiLang::En, mix_dialog_body(UiLang::En, 0), MIC);
    assert_eq!(en["title"], "Audio for this recording");
    assert_eq!(
        en["body"],
        "Choose audio for the entire video. Turn both off to save without sound."
    );
    assert_eq!(en["fields"][0]["label"], "Microphone");
    assert_eq!(en["fields"][0]["value"], "true");
    assert_eq!(en["fields"][1]["label"], "System audio");
    assert_eq!(en["fields"][1]["value"], "false");
    assert_eq!(en["buttons"], json!(["Discard", "Save MP4"]));

    let ru = mix_dialog_model(UiLang::Ru, mix_dialog_body(UiLang::Ru, MIC), SYSTEM);
    assert_eq!(ru["title"], "Звук для этой записи");
    assert_eq!(
        ru["body"],
        "Микрофон был недоступен во время части или всей записи."
    );
    assert_eq!(ru["fields"][0]["label"], "Микрофон");
    assert_eq!(ru["fields"][0]["value"], "false");
    assert_eq!(ru["fields"][1]["label"], "Системный звук");
    assert_eq!(ru["fields"][1]["value"], "true");
    assert_eq!(ru["buttons"], json!(["Не сохранять", "Сохранить MP4"]));

    assert_eq!(
        mix_dialog_body(UiLang::Ru, SYSTEM),
        "Системный звук был недоступен во время части или всей записи."
    );
    assert_eq!(
        mix_dialog_body(UiLang::Ru, 3),
        "Оба источника звука были недоступны во время части или всей записи."
    );
    assert_eq!(
        format_export_failure(UiLang::En, -2147467259),
        "Audio export failed (0x80004005). Retry or turn both sources off to save video only."
    );
    assert_eq!(
        format_export_failure(UiLang::Ru, -2147467259),
        "Не удалось экспортировать звук (0x80004005). Повторите попытку или отключите оба источника, чтобы сохранить только видео."
    );
    let missing_dir = std::env::temp_dir().join(format!("no-such-dir-{}", unique_token()));
    assert!(temporary_tracks_lang(&missing_dir, UiLang::En)
        .unwrap_err()
        .starts_with("Cannot create the temporary audio tracks: "));
    assert!(temporary_tracks_lang(&missing_dir, UiLang::Ru)
        .unwrap_err()
        .starts_with("Не удалось создать временные аудиодорожки: "));
}
