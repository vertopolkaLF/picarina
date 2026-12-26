//! Synchronous recording on the SessionBar worker. ABI mirrors vendor/clot/clot.h.
use super::*;
use std::{ffi::c_void, os::windows::ffi::OsStrExt};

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
}

extern "C" {
    fn clot_record(options: *const Options, result: *mut Progress) -> i32;
}

struct Control<'a> {
    state: &'a SessionState,
    fps: u32,
    label: Option<(bool, u32)>,
}

unsafe extern "C" fn control(ctx: *mut c_void, _: u32, progress: *const Progress) -> i32 {
    let c = &mut *ctx.cast::<Control>();
    if c.state.is_stopped() {
        return 2;
    }
    let paused = c.state.is_paused();
    let seconds = (*progress).ticks / c.fps;
    if c.label != Some((paused, seconds)) {
        let status = if paused { "Paused" } else { "Recording" };
        let elapsed = format_hms(Duration::from_secs(seconds.into()));
        c.state.say(format!("{status}   {elapsed}"));
        c.label = Some((paused, seconds));
    }
    i32::from(paused)
}

fn modes(prefs: &Value) -> Res<(u32, u32)> {
    let audio = match prefs["AudioMode"].as_str() {
        Some("system") => 1,
        Some("mic") => 2,
        Some("both") => 3,
        Some("none") | None => 0,
        _ => return Err("Unknown recording audio mode.".into()),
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

pub(super) fn record(
    prefs: &Value,
    output: &Path,
    target: capture::Rect,
    state: &SessionState,
) -> Res<()> {
    let (audio, mut flags) = modes(prefs)?;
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
        flags,
        control,
        context: (&mut ctx as *mut Control).cast(),
    };
    let mut progress = Progress::default();
    // Clot borrows strings and context only for this synchronous call.
    let hr = unsafe { clot_record(&options, &mut progress) };
    if hr == 0 || state.is_cancelled() || (hr == 1 && state.is_stopped()) {
        return Ok(());
    }
    let mut message = format!("MP4 recording failed (0x{hr:08X}).");
    if audio & 2 != 0 {
        message.push_str(" Check microphone access and the selected input.");
    }
    if flags & 32 != 0 {
        message.push_str(" HEVC needs a compatible encoder. Try H.264.");
    }
    if target.window != 0 {
        message.push_str(" The selected window must support Windows Graphics Capture.");
    }
    Err(message)
}

#[test]
fn recording_modes() {
    assert_eq!(modes(&json!({})).unwrap(), (0, 128));
    assert_eq!(
        modes(&json!({"Audio":"USB","AudioMode":"none","Resolution":"1080p"})).unwrap(),
        (0, 0)
    );
    assert_eq!(
        modes(
            &json!({"AudioMode":"both","Resolution":"4k","CaptureMouse":false,
        "ZoomOnClick":true,"HighlightWhileRecording":true,"VideoCodec":"hevc"})
        )
        .unwrap(),
        (3, 115)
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
        flags: 128,
        control,
        context: (&mut ctx as *mut Control).cast(),
    };
    assert_eq!(unsafe { clot_record(&options, &mut progress) }, 0);
    assert_eq!(
        (progress.width, progress.height, progress.ticks),
        (1920, 1080, 6)
    );
    assert!(progress.frames > 0);
    let data = fs::read(&output).unwrap();
    fs::remove_file(output).unwrap();
    assert_eq!(&data[4..8], b"ftyp");
}
