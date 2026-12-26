//! User-supplied FFmpeg discovery, argument builders, process management,
//! duration probing, frame extraction, and progress-monitored video export.

use super::*;
use image::codecs::png::PngDecoder;
use image::DynamicImage;
use std::collections::HashSet;
use std::io::{Cursor, Read, Write};
#[cfg(windows)]
use std::os::windows::process::CommandExt;
use std::process::{Child, Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

pub(super) const GIF_FILTER: &str =
    "split[gif_a][gif_b];[gif_a]palettegen=stats_mode=diff[pal];[gif_b][pal]paletteuse=dither=sierra2_4a";

pub(super) const PRESETS: &[&str] = &[
    "ultrafast",
    "superfast",
    "veryfast",
    "faster",
    "fast",
    "medium",
    "slow",
];

#[derive(Clone, Copy)]
pub(super) struct EncoderChoice {
    pub name: &'static str,
    pub codec: &'static str,
    pub ext: &'static str,
}

pub(super) const ENCODERS: &[EncoderChoice] = &[
    EncoderChoice {
        name: "H.264  \u{00B7}  MP4",
        codec: "libx264",
        ext: "mp4",
    },
    EncoderChoice {
        name: "H.265 / HEVC  \u{00B7}  MP4",
        codec: "libx265",
        ext: "mp4",
    },
    EncoderChoice {
        name: "VP9  \u{00B7}  WebM",
        codec: "libvpx-vp9",
        ext: "webm",
    },
    EncoderChoice {
        name: "VP8  \u{00B7}  WebM",
        codec: "libvpx",
        ext: "webm",
    },
    EncoderChoice {
        name: "AV1  \u{00B7}  MKV",
        codec: "libaom-av1",
        ext: "mkv",
    },
    EncoderChoice {
        name: "H.264  \u{00B7}  MKV",
        codec: "libx264",
        ext: "mkv",
    },
    EncoderChoice {
        name: "MPEG-4 / Xvid  \u{00B7}  AVI",
        codec: "libxvid",
        ext: "avi",
    },
    EncoderChoice {
        name: "Animated GIF",
        codec: "gif",
        ext: "gif",
    },
    EncoderChoice {
        name: "Animated WebP",
        codec: "libwebp_anim",
        ext: "webp",
    },
    EncoderChoice {
        name: "Animated PNG",
        codec: "apng",
        ext: "apng",
    },
    EncoderChoice {
        name: "NVIDIA NVENC  \u{00B7}  H.264",
        codec: "h264_nvenc",
        ext: "mp4",
    },
    EncoderChoice {
        name: "NVIDIA NVENC  \u{00B7}  HEVC",
        codec: "hevc_nvenc",
        ext: "mp4",
    },
    EncoderChoice {
        name: "Intel Quick Sync  \u{00B7}  H.264",
        codec: "h264_qsv",
        ext: "mp4",
    },
    EncoderChoice {
        name: "Intel Quick Sync  \u{00B7}  HEVC",
        codec: "hevc_qsv",
        ext: "mp4",
    },
    EncoderChoice {
        name: "AMD AMF  \u{00B7}  H.264",
        codec: "h264_amf",
        ext: "mp4",
    },
    EncoderChoice {
        name: "AMD AMF  \u{00B7}  HEVC",
        codec: "hevc_amf",
        ext: "mp4",
    },
];

pub(super) fn encoder(prefs: &Value) -> Res<PathBuf> {
    let configured = pref_str(prefs, "FFmpeg", "");
    if !configured.trim().is_empty() {
        let p = PathBuf::from(&configured);
        let is_ffmpeg = p
            .file_name()
            .and_then(|n| n.to_str())
            .is_some_and(|n| n.eq_ignore_ascii_case("ffmpeg.exe"));
        if p.is_absolute() && p.is_file() && is_ffmpeg {
            return Ok(p);
        }
    } else {
        let mut dirs: Vec<PathBuf> = Vec::new();
        if let Ok(exe) = std::env::current_exe() {
            if let Some(parent) = exe.parent() {
                dirs.push(parent.to_path_buf());
            }
        }
        if let Ok(path_var) = std::env::var("PATH") {
            for raw in path_var.split(';') {
                let trimmed = raw.trim().trim_matches('"');
                if trimmed.is_empty() {
                    continue;
                }
                let dir = PathBuf::from(trimmed);
                if dir.is_absolute() {
                    dirs.push(dir);
                }
            }
        }
        for dir in dirs {
            let file = dir.join("ffmpeg.exe");
            if file.is_file() {
                return Ok(file);
            }
        }
    }
    Err("FFmpeg is required for recording and video tools. Select ffmpeg.exe in Capture settings under Recording.".into())
}

pub(super) fn validate_arg(s: &str) -> Res<&str> {
    if s.contains(['"', '\n', '\r', '\0']) {
        return Err("Invalid media path or device name.".into());
    }
    Ok(s)
}

pub(super) fn audio_names(log: &str) -> Vec<String> {
    // FFmpeg writes device discovery to stderr and returns a non-zero
    // status because -list_devices intentionally opens no input.
    let mut names = Vec::new();
    let mut seen = HashSet::new();
    let mut audio = false;
    for raw in log.split('\n') {
        let line = raw.trim();
        if line.contains("DirectShow audio devices") {
            audio = true;
            continue;
        }
        if line.contains("DirectShow video devices") {
            audio = false;
            continue;
        }
        if line.contains("Alternative name")
            || line
                .get(line.len().saturating_sub(7)..)
                .is_some_and(|s| s.eq_ignore_ascii_case("(video)"))
        {
            continue;
        }
        let ends_audio = line
            .get(line.len().saturating_sub(7)..)
            .is_some_and(|s| s.eq_ignore_ascii_case("(audio)"));
        if !audio && !ends_audio {
            continue;
        }
        if let (Some(start), Some(end)) = (line.find('"'), line.rfind('"')) {
            if end > start + 1 {
                let name = line[start + 1..end].to_owned();
                if seen.insert(name.clone()) {
                    names.push(name);
                }
            }
        }
    }
    names
}

pub(super) fn audio_inputs(prefs: &Value) -> Res<Vec<String>> {
    let exe = encoder(prefs)?;
    let mut cmd = Command::new(&exe);
    cmd.args([
        "-hide_banner",
        "-nostdin",
        "-list_devices",
        "true",
        "-f",
        "dshow",
        "-i",
        "dummy",
    ])
    .stdin(Stdio::null())
    .stdout(Stdio::null())
    .stderr(Stdio::piped());
    if let Some(dir) = exe.parent() {
        cmd.current_dir(dir);
    }
    #[cfg(windows)]
    cmd.creation_flags(CREATE_NO_WINDOW);
    let out = cmd.output().map_err(|e| e.to_string())?;
    let log = String::from_utf8_lossy(&out.stderr);
    Ok(audio_names(&log))
}

pub(super) fn start_ffmpeg(exe: &Path, args: &[String]) -> Res<Child> {
    let mut cmd = Command::new(exe);
    cmd.args(["-hide_banner", "-loglevel", "error", "-nostats", "-y"])
        .args(args)
        .stdin(Stdio::piped())
        .stdout(Stdio::null())
        .stderr(Stdio::piped());
    if let Some(dir) = exe.parent() {
        cmd.current_dir(dir);
    }
    #[cfg(windows)]
    cmd.creation_flags(CREATE_NO_WINDOW);
    cmd.spawn().map_err(|e| e.to_string())
}

pub(super) fn check_exit(status: std::process::ExitStatus, errors: &str) -> Res<()> {
    if status.success() {
        return Ok(());
    }
    let trimmed = errors.trim();
    let detail = if trimmed.is_empty() {
        "Check the selected device, codec and file permissions.".to_owned()
    } else {
        trimmed.chars().take(900).collect()
    };
    Err(format!("FFmpeg could not finish.\n{detail}"))
}

pub(super) fn run_ffmpeg(exe: &Path, args: &[String], stop: &dyn Fn() -> bool) -> Res<()> {
    let mut child = start_ffmpeg(exe, args)?;
    let stderr = child.stderr.take();
    let err_thread = thread::spawn(move || {
        let mut s = String::new();
        if let Some(mut r) = stderr {
            let _ = r.read_to_string(&mut s);
        }
        s
    });
    let mut closing = false;
    loop {
        match child.try_wait().map_err(|e| e.to_string())? {
            Some(status) => {
                let errors = err_thread.join().unwrap_or_default();
                return check_exit(status, &errors);
            }
            None => {
                if !closing && stop() {
                    closing = true;
                    if let Some(mut stdin) = child.stdin.take() {
                        let _ = stdin.write_all(b"q\n");
                        let _ = stdin.flush();
                    }
                }
                thread::sleep(Duration::from_millis(65));
            }
        }
    }
}

pub(super) fn preset_name(prefs: &Value) -> String {
    let raw = pref_str(prefs, "FFmpegPreset", "veryfast");
    if PRESETS.contains(&raw.as_str()) {
        raw
    } else {
        "veryfast".into()
    }
}

pub(super) fn capture_arguments(
    x: i32,
    y: i32,
    w: u32,
    h: u32,
    prefs: &Value,
    gif: bool,
    target: &str,
) -> Res<Vec<String>> {
    validate_arg(target)?;
    let fps = pref_i32(
        prefs,
        if gif { "GifFps" } else { "Fps" },
        if gif { 12 } else { 30 },
    )
    .clamp(1, 60);
    let capture_mouse = pref_bool(prefs, "CaptureMouse", true);
    let audio_dev = pref_str(prefs, "Audio", "");
    let sound = !gif && !audio_dev.trim().is_empty();

    let mut args = vec![
        "-thread_queue_size".into(),
        "32".into(),
        "-f".into(),
        "gdigrab".into(),
        "-framerate".into(),
        fps.to_string(),
        "-draw_mouse".into(),
        if capture_mouse { "1" } else { "0" }.into(),
        "-offset_x".into(),
        x.to_string(),
        "-offset_y".into(),
        y.to_string(),
        "-video_size".into(),
        format!("{w}x{h}"),
        "-i".into(),
        "desktop".into(),
    ];
    if sound {
        validate_arg(&audio_dev)?;
        args.extend([
            "-thread_queue_size".into(),
            "512".into(),
            "-f".into(),
            "dshow".into(),
            "-i".into(),
            format!("audio={audio_dev}"),
            "-c:a".into(),
            "aac".into(),
            "-b:a".into(),
            "160k".into(),
        ]);
    } else {
        args.push("-an".into());
    }
    args.extend([
        "-vf".into(),
        "pad=ceil(iw/2)*2:ceil(ih/2)*2".into(),
        "-c:v".into(),
        "libx264".into(),
        "-pix_fmt".into(),
        "yuv420p".into(),
        "-preset".into(),
        preset_name(prefs),
        "-crf".into(),
        if gif { "12" } else { "18" }.into(),
        target.into(),
    ]);
    Ok(args)
}

pub(super) fn merge_arguments(list: &str, dest: &str, gif: bool, fps: i32) -> Res<Vec<String>> {
    validate_arg(list)?;
    validate_arg(dest)?;
    let mut args = vec![
        "-f".into(),
        "concat".into(),
        "-safe".into(),
        "1".into(),
        "-i".into(),
        list.into(),
    ];
    if gif {
        let clamped = fps.clamp(1, 30);
        args.extend([
            "-an".into(),
            "-filter_complex".into(),
            format!("fps={clamped},{GIF_FILTER}"),
            "-loop".into(),
            "0".into(),
        ]);
    } else {
        args.extend([
            "-c".into(),
            "copy".into(),
            "-movflags".into(),
            "+faststart".into(),
        ]);
    }
    args.push(dest.into());
    Ok(args)
}

pub(super) fn format_num(n: f64) -> String {
    let s = format!("{n:.3}");
    let s = s.trim_end_matches('0').trim_end_matches('.');
    if s.is_empty() || s == "-0" {
        "0".into()
    } else {
        s.into()
    }
}

pub(super) fn convert_args(
    source: &str,
    output: &str,
    format: &str,
    start: f64,
    duration: f64,
    width: i32,
    fps: i32,
    quality: i32,
    codec: Option<&str>,
    bitrate: i32,
    mute: bool,
) -> Res<Vec<String>> {
    validate_arg(source)?;
    validate_arg(output)?;
    if start < 0.0
        || duration < 0.0
        || !start.is_finite()
        || !duration.is_finite()
        || !(0..=8192).contains(&width)
        || !(1..=120).contains(&fps)
        || !(0..=51).contains(&quality)
        || !(0..=1_000_000).contains(&bitrate)
    {
        return Err("Invalid video settings.".into());
    }
    let mut args: Vec<String> = Vec::new();
    if start > 0.0 {
        args.extend(["-ss".into(), format_num(start)]);
    }
    args.extend([
        "-protocol_whitelist".into(),
        "file,pipe".into(),
        "-i".into(),
        source.into(),
    ]);
    if duration > 0.0 {
        args.extend(["-t".into(), format_num(duration)]);
    }
    let scale = if width > 0 {
        format!("scale={width}:-2,")
    } else {
        String::new()
    };
    let filter = format!("{scale}pad=ceil(iw/2)*2:ceil(ih/2)*2");

    if format == "png" {
        let tw = width.max(80);
        args.extend([
            "-vf".into(),
            format!("thumbnail=24,scale={tw}:-1,tile=4x3:padding=5:margin=5"),
            "-frames:v".into(),
            "1".into(),
            output.into(),
        ]);
        return Ok(args);
    }

    let chosen_codec = match codec {
        Some(c) => c,
        None => {
            if format == "mkv" {
                "libx264"
            } else {
                ENCODERS
                    .iter()
                    .find(|e| e.ext == format)
                    .map(|e| e.codec)
                    .ok_or_else(|| "Select an encoder for this container.".to_string())?
            }
        }
    };
    if !ENCODERS
        .iter()
        .any(|e| e.ext == format && e.codec == chosen_codec)
    {
        return Err("Select an encoder for this container.".into());
    }

    match format {
        "gif" => {
            args.extend([
                "-an".into(),
                "-filter_complex".into(),
                format!("fps={fps},{scale}{GIF_FILTER}"),
                "-loop".into(),
                "0".into(),
            ]);
        }
        "webp" => {
            args.extend([
                "-an".into(),
                "-vf".into(),
                format!("fps={fps},{filter}"),
                "-c:v".into(),
                "libwebp_anim".into(),
                "-loop".into(),
                "0".into(),
            ]);
        }
        "apng" => {
            args.extend([
                "-an".into(),
                "-vf".into(),
                format!("fps={fps},{scale}format=rgba"),
                "-c:v".into(),
                "apng".into(),
                "-plays".into(),
                "0".into(),
                "-f".into(),
                "apng".into(),
            ]);
        }
        _ => {
            let pixel = if chosen_codec.ends_with("_qsv") {
                "nv12"
            } else {
                "yuv420p"
            };
            args.extend([
                "-vf".into(),
                filter,
                "-c:v".into(),
                chosen_codec.into(),
                "-pix_fmt".into(),
                pixel.into(),
            ]);
            if bitrate > 0 {
                args.extend(["-b:v".into(), format!("{bitrate}k")]);
            } else {
                match chosen_codec {
                    "libx264" | "libx265" => args.extend(["-crf".into(), quality.to_string()]),
                    "libaom-av1" | "libvpx-vp9" => args.extend([
                        "-crf".into(),
                        quality.to_string(),
                        "-b:v".into(),
                        "0".into(),
                    ]),
                    "libvpx" => args.extend([
                        "-crf".into(),
                        quality.max(4).to_string(),
                        "-b:v".into(),
                        "4M".into(),
                    ]),
                    "libxvid" => {
                        args.extend(["-q:v".into(), (quality / 2).clamp(1, 31).to_string()])
                    }
                    "h264_nvenc" | "hevc_nvenc" => args.extend([
                        "-rc".into(),
                        "vbr".into(),
                        "-cq".into(),
                        quality.max(1).to_string(),
                        "-b:v".into(),
                        "0".into(),
                    ]),
                    "h264_qsv" | "hevc_qsv" => {
                        args.extend(["-global_quality".into(), quality.max(1).to_string()])
                    }
                    "h264_amf" | "hevc_amf" => args.extend([
                        "-rc".into(),
                        "cqp".into(),
                        "-qp_i".into(),
                        quality.to_string(),
                        "-qp_p".into(),
                        quality.to_string(),
                    ]),
                    _ => return Err("Unsupported video encoder.".into()),
                }
            }
            match chosen_codec {
                "libaom-av1" => args.extend([
                    "-cpu-used".into(),
                    "6".into(),
                    "-row-mt".into(),
                    "1".into(),
                    "-threads".into(),
                    "4".into(),
                ]),
                "libx265" => args.extend(["-x265-params".into(), "pools=4:log-level=error".into()]),
                _ => {}
            }
            if mute {
                args.push("-an".into());
            } else {
                let acodec = match format {
                    "webm" => "libopus",
                    "avi" => "libmp3lame",
                    _ => "aac",
                };
                args.extend(["-c:a".into(), acodec.into()]);
            }
        }
    }

    args.push(output.into());
    Ok(args)
}

pub(super) fn trim_arguments(
    source: &str,
    output: &str,
    start: f64,
    end: f64,
    copy: bool,
) -> Res<Vec<String>> {
    validate_arg(source)?;
    validate_arg(output)?;
    if !(start >= 0.0 && end - start >= 0.001) || !end.is_finite() {
        return Err("Set the end after the start.".into());
    }
    let seek = format!("{start:.3}");
    let duration = format!("{:.3}", end - start);
    let mut args = vec![
        "-ss".into(),
        seek,
        "-protocol_whitelist".into(),
        "file,pipe".into(),
        "-i".into(),
        source.into(),
        "-t".into(),
        duration,
        "-map".into(),
        "0:V:0".into(),
        "-map_chapters".into(),
        "-1".into(),
    ];
    if copy {
        args.extend([
            "-map".into(),
            "0:a?".into(),
            "-map".into(),
            "0:s?".into(),
            "-c".into(),
            "copy".into(),
            "-avoid_negative_ts".into(),
            "make_zero".into(),
        ]);
    } else {
        args.extend([
            "-map".into(),
            "0:a:0?".into(),
            "-vf".into(),
            "pad=ceil(iw/2)*2:ceil(ih/2)*2".into(),
            "-c:v".into(),
            "libx264".into(),
            "-crf".into(),
            "18".into(),
            "-pix_fmt".into(),
            "yuv420p".into(),
            "-c:a".into(),
            "aac".into(),
            "-movflags".into(),
            "+faststart".into(),
        ]);
    }
    args.push(output.into());
    Ok(args)
}

pub(super) fn timestamp(seconds: f64) -> String {
    let total_ms = (seconds.max(0.0) * 1000.0).round() as u64;
    let ms = total_ms % 1000;
    let total_s = total_ms / 1000;
    let s = total_s % 60;
    let total_m = total_s / 60;
    let m = total_m % 60;
    let h = total_m / 60;
    format!("{h:02}:{m:02}:{s:02}.{ms:03}")
}

pub(super) fn read_time(text: &str) -> Option<f64> {
    let normalized = text.trim().replace(',', ".");
    if normalized.is_empty() {
        return None;
    }
    let parts: Vec<&str> = normalized.split(':').collect();
    if parts.len() > 3 {
        return None;
    }
    let mut seconds = 0.0f64;
    for (i, part) in parts.iter().enumerate() {
        if part.is_empty() {
            return None;
        }
        let is_last = i + 1 == parts.len();
        if !is_last && !part.bytes().all(|b| b.is_ascii_digit()) {
            return None;
        }
        if is_last {
            let mut dots = 0;
            if !part.bytes().all(|b| {
                if b == b'.' {
                    dots += 1;
                    dots <= 1
                } else {
                    b.is_ascii_digit()
                }
            }) {
                return None;
            }
        }
        let n: f64 = part.parse().ok()?;
        if !n.is_finite() || n < 0.0 || (i > 0 && n >= 60.0) {
            return None;
        }
        seconds = seconds * 60.0 + n;
    }
    // Match .NET TimeSpan.MaxValue.TotalSeconds - 1 (~922337203685.0)
    if seconds <= 922_337_203_684.0 {
        Some(seconds)
    } else {
        None
    }
}

pub(super) fn probe_length(exe: &Path, path: &Path) -> Res<f64> {
    let path_str = path.to_string_lossy();
    validate_arg(&path_str)?;
    let mut cmd = Command::new(exe);
    cmd.args([
        "-hide_banner",
        "-loglevel",
        "info",
        "-nostats",
        "-protocol_whitelist",
        "file,pipe",
        "-i",
        path_str.as_ref(),
    ])
    .stdin(Stdio::null())
    .stdout(Stdio::null())
    .stderr(Stdio::piped());
    if let Some(dir) = exe.parent() {
        cmd.current_dir(dir);
    }
    #[cfg(windows)]
    cmd.creation_flags(CREATE_NO_WINDOW);
    let out = cmd.output().map_err(|e| e.to_string())?;
    let report = String::from_utf8_lossy(&out.stderr);
    parse_duration(&report)
        .ok_or_else(|| "Unable to determine the video length. Enter a clip length.".into())
}

pub(super) fn parse_duration(report: &str) -> Option<f64> {
    let idx = report.find("Duration:")?;
    let rest = report[idx + "Duration:".len()..].trim_start();
    let end = rest
        .find(|c: char| !(c.is_ascii_digit() || c == ':' || c == '.'))
        .unwrap_or(rest.len());
    let token = &rest[..end];
    let mut parts = token.split(':');
    let h: f64 = parts.next()?.parse().ok()?;
    let m: f64 = parts.next()?.parse().ok()?;
    let s: f64 = parts.next()?.parse().ok()?;
    if parts.next().is_some() || !h.is_finite() || !m.is_finite() || !s.is_finite() {
        return None;
    }
    Some(h * 3600.0 + m * 60.0 + s)
}

pub(super) fn frame_at(
    exe: &Path,
    path: &Path,
    seconds: f64,
    width: i32,
    max_height: i32,
) -> Res<Option<RgbaImage>> {
    let path_str = path.to_string_lossy();
    validate_arg(&path_str)?;
    let scale = if width == 0 {
        "null".to_owned()
    } else if max_height > 0 {
        format!("scale={width}:{max_height}:force_original_aspect_ratio=decrease")
    } else {
        format!("scale={width}:-2")
    };
    let mut cmd = Command::new(exe);
    cmd.args([
        "-v",
        "error",
        "-nostdin",
        "-protocol_whitelist",
        "file,pipe",
        "-ss",
        &format!("{:.3}", seconds.max(0.0)),
        "-i",
        path_str.as_ref(),
        "-frames:v",
        "1",
        "-vf",
        &scale,
        "-an",
        "-f",
        "image2pipe",
        "-vcodec",
        "png",
        "pipe:1",
    ])
    .stdin(Stdio::null())
    .stdout(Stdio::piped())
    .stderr(Stdio::piped());
    if let Some(dir) = exe.parent() {
        cmd.current_dir(dir);
    }
    #[cfg(windows)]
    cmd.creation_flags(CREATE_NO_WINDOW);
    let out = cmd.output().map_err(|e| e.to_string())?;
    let errors = String::from_utf8_lossy(&out.stderr);
    check_exit(out.status, &errors)?;
    if out.stdout.is_empty() {
        return Ok(None);
    }
    let decoder = PngDecoder::new(Cursor::new(&out.stdout))
        .map_err(|_| "The image codec could not process this frame.".to_string())?;
    let img = DynamicImage::from_decoder(decoder)
        .map_err(|_| "The image codec could not process this frame.".to_string())?
        .into_rgba8();
    validate_image_size(img.width(), img.height())?;
    Ok(Some(img))
}

/// An interrupted encode must leave both input and any existing destination intact.
pub(super) fn export_video<F>(
    exe: &Path,
    source: &Path,
    output: &Path,
    ext: &str,
    make_args: F,
    cancelled: &dyn Fn() -> bool,
) -> Res<()>
where
    F: FnOnce(&str) -> Res<Vec<String>>,
{
    if paths_equal(output, source) {
        return Err("Choose a new file for the result.".into());
    }
    let ext_matches = output
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| e.eq_ignore_ascii_case(ext));
    if !ext_matches {
        return Err(format!("Save this output with a .{ext} extension."));
    }
    let dir = output
        .parent()
        .ok_or_else(|| "Invalid output folder.".to_string())?;
    std::fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    let temp = dir.join(format!(".{}.{ext}", unique_token()));
    let temp_str = temp.to_string_lossy().into_owned();

    let result = (|| -> Res<()> {
        if cancelled() {
            return Ok(());
        }
        let args = make_args(&temp_str)?;
        run_ffmpeg(exe, &args, cancelled)?;
        if cancelled() {
            return Ok(());
        }
        let meta = std::fs::metadata(&temp)
            .map_err(|_| "No frames found in the selected range.".to_string())?;
        if meta.len() == 0 {
            return Err("No frames found in the selected range.".into());
        }
        replace_file(&temp, output).map_err(|e| e.to_string())?;
        Ok(())
    })();

    let _ = std::fs::remove_file(&temp);
    result
}

/// Run a background operation with a live Blood progress/cancel dialog.
/// Returns `Ok(true)` if completed normally, `Ok(false)` if cancelled by user.
pub(super) fn run_with_progress<W>(
    title: &str,
    initial_label: &str,
    progress_max: Option<i32>,
    work: W,
) -> Res<bool>
where
    W: FnOnce(Arc<AtomicBool>, Arc<Mutex<(String, i32)>>) -> Res<()> + Send + 'static,
{
    let cancel = Arc::new(AtomicBool::new(false));
    let done = Arc::new(AtomicBool::new(false));
    let status = Arc::new(Mutex::new((initial_label.to_owned(), 0i32)));
    let error: Arc<Mutex<Option<String>>> = Arc::new(Mutex::new(None));

    let w_cancel = Arc::clone(&cancel);
    let w_done = Arc::clone(&done);
    let w_status = Arc::clone(&status);
    let w_error = Arc::clone(&error);
    let handle = thread::spawn(move || {
        if let Err(e) = work(w_cancel, w_status) {
            *w_error.lock().unwrap() = Some(e);
        }
        w_done.store(true, Ordering::SeqCst);
    });

    let make_model = |label: &str, value: i32, finished: bool| {
        let mut fields = vec![field_label(label)];
        if let Some(max) = progress_max {
            fields.push(field_progress(value, max));
        }
        let mut m = dialog_model(title, "", fields, &["Cancel"], 494, 248);
        m["interval"] = json!(180);
        m["done"] = json!(finished);
        m
    };

    let init = make_model(initial_label, 0, false);
    let _ = live(init, None, |_code, _val| {
        if done.load(Ordering::SeqCst) {
            return Ok(None);
        }
        let (lbl, val) = status.lock().unwrap().clone();
        Ok(Some((make_model(&lbl, val, false), None)))
    });

    if !done.load(Ordering::SeqCst) {
        cancel.store(true, Ordering::SeqCst);
    }
    let _ = handle.join();

    if cancel.load(Ordering::SeqCst) {
        return Ok(false);
    }
    if let Some(err) = error.lock().unwrap().take() {
        return Err(err);
    }
    Ok(true)
}

pub(super) fn export_with_progress<F>(
    exe: PathBuf,
    source: PathBuf,
    output: PathBuf,
    ext: String,
    make_args: F,
    reveal: bool,
) -> Res<()>
where
    F: FnOnce(&str) -> Res<Vec<String>> + Send + 'static,
{
    let fname = source
        .file_name()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_default();
    let out_copy = output.clone();
    let completed = run_with_progress(
        "Processing video",
        &format!("Processing {fname}"),
        None,
        move |cancel, _status| {
            export_video(&exe, &source, &out_copy, &ext, make_args, &|| {
                cancel.load(Ordering::SeqCst)
            })
        },
    )?;
    if completed {
        if reveal {
            reveal_in_explorer(&output);
        } else {
            let _ = report("Video saved", &output.to_string_lossy());
        }
    }
    Ok(())
}

/// Format an Instant-based elapsed duration as `HH:MM:SS`.
pub(super) fn format_hms(d: Duration) -> String {
    let total = d.as_secs();
    let h = total / 3600;
    let m = (total % 3600) / 60;
    let s = total % 60;
    format!("{h:02}:{m:02}:{s:02}")
}

/// Simple Stopwatch helper matching System.Diagnostics.Stopwatch.
pub(super) struct Stopwatch {
    accumulated: Duration,
    started: Option<Instant>,
}

impl Stopwatch {
    pub fn new() -> Self {
        Self {
            accumulated: Duration::ZERO,
            started: None,
        }
    }
    pub fn start(&mut self) {
        if self.started.is_none() {
            self.started = Some(Instant::now());
        }
    }
    pub fn stop(&mut self) {
        if let Some(t) = self.started.take() {
            self.accumulated += t.elapsed();
        }
    }
    pub fn elapsed(&self) -> Duration {
        self.accumulated + self.started.map_or(Duration::ZERO, |t| t.elapsed())
    }
}
