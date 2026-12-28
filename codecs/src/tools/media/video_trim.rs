//! Interactive video trimmer with background probing, debounced frame seek,
//! 12-frame overview filmstrip, RangeTrack, and lossless / re-encode export.

use super::ffmpeg::{
    export_with_progress, frame_at, probe_length, read_time, timestamp, trim_arguments,
};
use super::*;
use image::imageops::FilterType;
use image::Rgba;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

const COPY_EXTS: &[&str] = &[
    "mp4", "mkv", "mov", "m4v", "avi", "wmv", "webm", "mpg", "mpeg",
];

const PREVIEW_W: u32 = 768;
const MAIN_H: u32 = 256;
const STRIP_GAP: u32 = 8;
const STRIP_H: u32 = 52;
const COMPOSITE_H: u32 = MAIN_H + STRIP_GAP + STRIP_H;

struct TrimShared {
    total: f64,
    probed: bool,
    loading: bool,
    reading: bool,
    main_frame: Option<RgbaImage>,
    cells: [Option<RgbaImage>; 12],
    preview_status: String,
    pending_seek: Option<(f64, Instant)>,
    dirty: bool,
}

impl TrimShared {
    fn new() -> Self {
        Self {
            total: 0.0,
            probed: false,
            loading: true,
            reading: false,
            main_frame: None,
            cells: std::array::from_fn(|_| None),
            preview_status: String::new(),
            pending_seek: None,
            dirty: true,
        }
    }
}

fn blit_scaled(
    dst: &mut RgbaImage,
    src: &RgbaImage,
    dx: u32,
    dy: u32,
    dw: u32,
    dh: u32,
    fit: bool,
) {
    if dw == 0 || dh == 0 || src.width() == 0 || src.height() == 0 {
        return;
    }
    let (tw, th, ox, oy) = if fit {
        let factor =
            (f64::from(dw) / f64::from(src.width())).min(f64::from(dh) / f64::from(src.height()));
        let tw = ((f64::from(src.width()) * factor).round() as u32)
            .max(1)
            .min(dw);
        let th = ((f64::from(src.height()) * factor).round() as u32)
            .max(1)
            .min(dh);
        (tw, th, dx + (dw - tw) / 2, dy + (dh - th) / 2)
    } else {
        (dw, dh, dx, dy)
    };
    let resized = if src.width() == tw && src.height() == th {
        src.clone()
    } else {
        image::imageops::resize(src, tw, th, FilterType::Triangle)
    };
    let dst_w = dst.width();
    let dst_h = dst.height();
    for y in 0..th {
        let py = oy + y;
        if py >= dst_h {
            break;
        }
        for x in 0..tw {
            let px = ox + x;
            if px >= dst_w {
                break;
            }
            let p = *resized.get_pixel(x, y);
            dst.put_pixel(px, py, Rgba([p[0], p[1], p[2], 255]));
        }
    }
}

pub(super) fn compose_trim_preview(
    main_frame: Option<&RgbaImage>,
    cells: &[Option<RgbaImage>; 12],
) -> RgbaImage {
    let mut canvas = RgbaImage::from_pixel(PREVIEW_W, COMPOSITE_H, Rgba([0x0E, 0x10, 0x16, 255]));
    // Subtle dark frame behind main viewport
    for y in 0..MAIN_H {
        for x in 0..PREVIEW_W {
            canvas.put_pixel(x, y, Rgba([0x12, 0x15, 0x1E, 255]));
        }
    }
    if let Some(frame) = main_frame {
        blit_scaled(&mut canvas, frame, 0, 0, PREVIEW_W, MAIN_H, true);
    }
    // 12-tile filmstrip overview directly beneath main preview (each cell 63x52 with 1px spacing)
    let strip_y = MAIN_H + STRIP_GAP;
    for y in strip_y..COMPOSITE_H {
        for x in 0..PREVIEW_W {
            canvas.put_pixel(x, y, Rgba([0x15, 0x18, 0x1F, 255]));
        }
    }
    for (i, cell) in cells.iter().enumerate() {
        let cx = (i as u32) * 64;
        if let Some(thumb) = cell {
            blit_scaled(&mut canvas, thumb, cx, strip_y, 63, STRIP_H, false);
        }
    }
    canvas
}

pub(super) fn trim_video(exe: &Path, source: &Path) -> Res<()> {
    let lang = ui_lang();
    let ext = source
        .extension()
        .and_then(|e| e.to_str())
        .unwrap_or("")
        .to_ascii_lowercase();
    let supports_copy = COPY_EXTS.contains(&ext.as_str());
    let mode_labels: Vec<String> = if supports_copy {
        vec![
            tr_media_video_trim_mode_lossless(lang, &ext),
            tr_media_video_trim_mode_reencode(lang).into(),
        ]
    } else {
        vec![tr_media_video_trim_mode_reencode(lang).into()]
    };
    let mode_refs: Vec<&str> = mode_labels.iter().map(String::as_str).collect();
    let fname = source
        .file_name()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_default();

    let shared = Arc::new(Mutex::new(TrimShared::new()));
    let closed = Arc::new(AtomicBool::new(false));

    // Background loader: probe duration, first accurate frame, 12 overview tiles, and debounced seeks.
    let bg_shared = Arc::clone(&shared);
    let bg_closed = Arc::clone(&closed);
    let bg_exe = exe.to_path_buf();
    let bg_src = source.to_path_buf();
    let worker = thread::spawn(move || -> Res<()> {
        match probe_length(&bg_exe, &bg_src) {
            Ok(length) if length > 0.0 => {
                {
                    let mut st = bg_shared.lock().unwrap();
                    st.total = length;
                    st.probed = true;
                    st.reading = true;
                    st.dirty = true;
                }
                if !bg_closed.load(Ordering::SeqCst) {
                    let first = frame_at(&bg_exe, &bg_src, 0.0, 768, 480)?
                        .ok_or_else(|| tr_media_ffmpeg_no_frames_in_range(lang).to_owned())?;
                    let mut st = bg_shared.lock().unwrap();
                    st.main_frame = Some(first);
                    st.dirty = true;
                }
                {
                    let mut st = bg_shared.lock().unwrap();
                    st.reading = false;
                }
                for i in 0..12 {
                    if bg_closed.load(Ordering::SeqCst) {
                        break;
                    }
                    {
                        let mut st = bg_shared.lock().unwrap();
                        st.preview_status =
                            tr_media_video_trim_overview_progress(lang, &(i + 1).to_string());
                    }
                    let at = length * (i as f64) / 12.0;
                    if let Ok(Some(thumb)) = frame_at(&bg_exe, &bg_src, at, 144, 120) {
                        if bg_closed.load(Ordering::SeqCst) {
                            break;
                        }
                        let mut st = bg_shared.lock().unwrap();
                        st.cells[i] = Some(thumb);
                        st.dirty = true;
                    }
                }
                if !bg_closed.load(Ordering::SeqCst) {
                    let mut st = bg_shared.lock().unwrap();
                    st.preview_status.clear();
                    st.loading = false;
                }
            }
            Ok(_) => return Err(tr_media_video_trim_no_duration(lang).into()),
            Err(e) => return Err(e),
        }

        // Service debounced accurate-preview seeks until closed.
        while !bg_closed.load(Ordering::SeqCst) {
            let job = {
                let mut st = bg_shared.lock().unwrap();
                if let Some((at, when)) = st.pending_seek {
                    if Instant::now() >= when {
                        st.pending_seek = None;
                        st.reading = true;
                        Some((at, st.total))
                    } else {
                        None
                    }
                } else {
                    None
                }
            };
            if let Some((at, total)) = job {
                let clamped = at.min((total - 0.04).max(0.0));
                match frame_at(&bg_exe, &bg_src, clamped, 768, 480) {
                    Ok(frame) => {
                        let mut st = bg_shared.lock().unwrap();
                        if st.pending_seek.is_none() {
                            if let Some(img) = frame {
                                st.main_frame = Some(img);
                                st.preview_status.clear();
                            } else {
                                st.preview_status =
                                    tr_media_video_trim_nearest_overview_frame(lang).into();
                            }
                            st.dirty = true;
                        }
                        st.reading = false;
                    }
                    Err(e) => {
                        let mut st = bg_shared.lock().unwrap();
                        st.preview_status = e;
                        st.reading = false;
                    }
                }
            } else {
                thread::sleep(Duration::from_millis(40));
            }
        }
        Ok(())
    });

    let mut start_text = String::from("00:00:00.000");
    let mut end_text = String::new();
    let mut end_initialized = false;
    let mut seek_val: f64 = 0.0;
    let mut mode_idx: usize = 0;
    let mut accepted: Option<(f64, f64, bool)> = None;

    let build_state = |shared: &Arc<Mutex<TrimShared>>,
                       start_text: &str,
                       end_text: &mut String,
                       end_initialized: &mut bool,
                       seek_val: f64,
                       mode_idx: usize|
     -> (Value, Option<RgbaImage>) {
        let mut st = shared.lock().unwrap();
        let total = st.total;
        if st.probed && !*end_initialized {
            *end_text = timestamp(total);
            *end_initialized = true;
        }
        let from_opt = read_time(start_text);
        let to_opt = read_time(end_text);
        let (valid, from, to) = match (from_opt, to_opt) {
            (Some(f), Some(t))
                if total > 0.0 && f >= 0.0 && t <= total + 0.0005 && t - f >= 0.001 =>
            {
                (true, f, t)
            }
            _ => (false, 0.0, 0.0),
        };
        let copy = supports_copy && mode_idx == 0;
        let selection = if valid {
            tr_media_video_trim_selected_duration(lang, &timestamp(to - from))
        } else if total > 0.0 {
            tr_media_video_trim_check_times(lang).into()
        } else {
            String::new()
        };
        let hint = if copy {
            tr_media_video_trim_hint_lossless(lang)
        } else {
            tr_media_video_trim_hint_reencode(lang)
        };
        let position = if total > 0.0 {
            format!("{}   /   {}", timestamp(seek_val), timestamp(total))
        } else {
            tr_media_video_trim_reading_clip(lang).into()
        };
        let pos_10k = if total > 0.0 {
            ((seek_val / total).clamp(0.0, 1.0) * 10000.0).round() as i32
        } else {
            0
        };
        let from_10k = if total > 0.0 && valid {
            ((from / total).clamp(0.0, 1.0) * 10000.0).round() as i32
        } else {
            0
        };
        let to_10k = if total > 0.0 && valid {
            ((to / total).clamp(0.0, 1.0) * 10000.0).round() as i32
        } else {
            10000
        };
        let preview_status = st.preview_status.clone();
        let polling = st.loading || st.reading || st.pending_seek.is_some();
        let preview = if st.dirty {
            st.dirty = false;
            Some(compose_trim_preview(st.main_frame.as_ref(), &st.cells))
        } else {
            None
        };
        drop(st);

        let mut model = dialog_model(
            tr_media_video_trim_title(lang),
            "",
            vec![
                field_label(&fname),
                field_image(PREVIEW_W, COMPOSITE_H, COMPOSITE_H),
                field_label(&position),
                field_range(from_10k, to_10k, pos_10k),
                field_label(&preview_status),
                field_buttons(
                    0,
                    &[
                        tr_media_action_set_start(lang),
                        tr_media_action_set_end(lang),
                        tr_media_action_reset(lang),
                    ],
                ),
                time_field(tr_media_field_start_time(lang), start_text),
                time_field(tr_media_field_end_time(lang), end_text),
                field_choice(tr_media_video_trim_mode(lang), mode_idx, &mode_refs, true),
                field_label(hint),
                field_label(&selection),
                field_button(tr_media_action_trim(lang), 3, valid),
            ],
            &[tr_media_action_close(lang)],
            984,
            752,
        );
        model["pw"] = json!(PREVIEW_W);
        model["ph"] = json!(COMPOSITE_H);
        model["interval"] = json!(if polling { 200 } else { 0 });
        (model, preview)
    };

    let (init_model, init_preview) = build_state(
        &shared,
        &start_text,
        &mut end_text,
        &mut end_initialized,
        seek_val,
        mode_idx,
    );
    let init_img = init_preview.unwrap_or_else(|| {
        RgbaImage::from_pixel(PREVIEW_W, COMPOSITE_H, Rgba([0x0E, 0x10, 0x16, 255]))
    });
    let mut last_preview = init_img.clone();

    let dialog_result = live(init_model, Some(&init_img), |code, val| {
        // A failed probe leaves no usable timeline. Close it and report the
        // cause instead of polling or showing permanently disabled controls.
        if worker.is_finished() {
            return Ok(None);
        }
        if (100_000..=130_002).contains(&code) {
            let total = shared.lock().unwrap().total;
            if total > 0.0 {
                let part = (code - 100_000) / 10_001;
                let ratio = ((code - 100_000) % 10_001) as f64 / 10_000.0;
                seek_val = (ratio * total).clamp(0.0, total);
                if part == 1 {
                    start_text = timestamp(seek_val);
                } else if part == 2 {
                    end_text = timestamp(seek_val);
                }
                let mut st = shared.lock().unwrap();
                let cell_idx = ((seek_val * 12.0 / total) as isize).clamp(0, 11) as usize;
                if let Some(cell) = st.cells[cell_idx].clone() {
                    st.main_frame = Some(cell);
                    st.dirty = true;
                }
                st.pending_seek = Some((seek_val, Instant::now() + Duration::from_millis(160)));
            }
        } else {
            let vals = reply_values(&val);
            if vals.len() >= 9 {
                if vals[6] != start_text {
                    start_text = vals[6].clone();
                }
                if vals[7] != end_text {
                    end_text = vals[7].clone();
                }
                if let Ok(m) = vals[8].parse::<usize>() {
                    if m < mode_labels.len() {
                        mode_idx = m;
                    }
                }
            }
            match code {
                100 => {
                    // Set start
                    start_text = timestamp(seek_val);
                }
                101 => {
                    // Set end
                    end_text = timestamp(seek_val);
                }
                102 => {
                    // Reset
                    let total = shared.lock().unwrap().total;
                    start_text = timestamp(0.0);
                    end_text = timestamp(total);
                    seek_val = 0.0;
                    let mut st = shared.lock().unwrap();
                    if let Some(cell) = st.cells[0].clone() {
                        st.main_frame = Some(cell);
                        st.dirty = true;
                    }
                    st.pending_seek = Some((0.0, Instant::now() + Duration::from_millis(160)));
                }
                103 => {
                    // Trim
                    let total = shared.lock().unwrap().total;
                    if let (Some(f), Some(t)) = (read_time(&start_text), read_time(&end_text)) {
                        if total > 0.0 && f >= 0.0 && t <= total + 0.0005 && t - f >= 0.001 {
                            accepted = Some((f, t, supports_copy && mode_idx == 0));
                            return Ok(None);
                        }
                    }
                }
                _ => {}
            }
        }

        let (next_model, maybe_preview) = build_state(
            &shared,
            &start_text,
            &mut end_text,
            &mut end_initialized,
            seek_val,
            mode_idx,
        );
        if let Some(img) = maybe_preview {
            last_preview = img;
        }
        Ok(Some((next_model, Some(last_preview.clone()))))
    });

    closed.store(true, Ordering::SeqCst);
    let result = worker.join().map_err(|_| tr_media_error_worker(lang))?;
    let (code, _) = dialog_result?;
    if code < 20 {
        return Ok(());
    }
    result?;

    let Some((from, to, copy)) = accepted else {
        return Ok(());
    };
    if to <= from {
        return Ok(());
    }
    let out_ext = if copy { ext } else { "mp4".into() };
    let stem = source
        .file_stem()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_else(|| "video".into());
    let filter = format!("{}|*.{}", out_ext.to_ascii_uppercase(), out_ext);
    let output = choose_save(&filter, &format!("{stem}-trimmed.{out_ext}"))?;
    let src_str = source.to_string_lossy().into_owned();
    export_with_progress(
        exe.to_path_buf(),
        source.to_path_buf(),
        output,
        out_ext,
        move |temp| trim_arguments(&src_str, temp, from, to, copy),
        false,
    )
}
