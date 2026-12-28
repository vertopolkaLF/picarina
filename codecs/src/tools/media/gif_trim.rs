//! Interactive animated GIF trimmer (`gif-trim` and `trim` on `.gif`).

use super::ffmpeg::{read_time, timestamp};
use super::gif_codec::GifSequence;
use super::*;
use std::time::Instant;

pub(super) fn nearest_boundary(times: &[i64], seconds: f64) -> usize {
    if times.is_empty() {
        return 0;
    }
    let last = *times.last().unwrap() as f64;
    let ms = (seconds * 1000.0).clamp(0.0, last).round() as i64;
    match times.binary_search(&ms) {
        Ok(hit) => hit,
        Err(i) => {
            if i == 0 {
                0
            } else if i >= times.len() {
                times.len() - 1
            } else if times[i] - ms < ms - times[i - 1] {
                i
            } else {
                i - 1
            }
        }
    }
}

pub(super) fn open(_prefs: &Value, path: Option<PathBuf>) -> Res<()> {
    let lang = ui_lang();
    let path = match path {
        Some(p) => p,
        None => pick(&format!("{}|*.gif", tr_media_encoder_animated_gif(lang)))?,
    };
    let meta = std::fs::metadata(&path).map_err(|e| e.to_string())?;
    if meta.len() > 256 * 1024 * 1024 {
        return Err(tr_media_gif_trim_error_size_limit(lang).into());
    }
    let bytes = std::fs::read(&path).map_err(|e| e.to_string())?;
    let mut gif = GifSequence::new(bytes)?;
    let count = gif.frames().len();

    let mut times = vec![0i64; count + 1];
    for i in 0..count {
        times[i + 1] = times[i] + i64::from(gif.frames()[i].delay);
    }
    let total_ms = (times[count].max(1)) as f64;

    let mut index: usize = 0;
    let mut first_text = String::from("1");
    let mut last_text = count.to_string();
    let mut start_time_text = timestamp(0.0);
    let mut end_time_text = timestamp(times[count] as f64 / 1000.0);
    let mut mode_idx: usize = 0; // 0 = Lossless, 1 = Re-encode
    let mut playing = false;
    let mut last_tick = Instant::now();

    let parse_start = |first_text: &str| -> usize {
        first_text
            .trim()
            .parse::<isize>()
            .ok()
            .map(|n| (n - 1).clamp(0, count as isize - 1) as usize)
            .unwrap_or(0)
    };
    let parse_end = |last_text: &str, start: usize| -> usize {
        last_text
            .trim()
            .parse::<isize>()
            .ok()
            .map(|n| (n - 1).clamp(start as isize, count as isize - 1) as usize)
            .unwrap_or(count - 1)
    };

    // Re-requesting the same decoded frame would rewind the compositor to
    // frame zero on every timer tick or settings change.
    let mut cached_preview: Option<(usize, RgbaImage)> = None;
    let mut build_state = |gif: &mut GifSequence,
                           index: usize,
                           first_text: &str,
                           last_text: &str,
                           start_time_text: &mut String,
                           end_time_text: &mut String,
                           mode_idx: &mut usize,
                           playing: bool|
     -> Res<(Value, RgbaImage)> {
        let s = parse_start(first_text);
        let e = parse_end(last_text, s);
        *start_time_text = timestamp(times[s] as f64 / 1000.0);
        *end_time_text = timestamp(times[e + 1] as f64 / 1000.0);
        let indep = gif.independent(s);
        if !indep {
            *mode_idx = 1;
        }

        let preview = match &cached_preview {
            Some((cached_index, preview)) if *cached_index == index => preview.clone(),
            _ => {
                let preview = fit_image(&gif.at(index)?, 960);
                cached_preview = Some((index, preview.clone()));
                preview
            }
        };
        let (pw, ph) = preview.dimensions();

        let pos_10k = ((times[index] as f64 / total_ms).clamp(0.0, 1.0) * 10000.0).round() as i32;
        let from_10k = ((times[s] as f64 / total_ms).clamp(0.0, 1.0) * 10000.0).round() as i32;
        let to_10k = ((times[e + 1] as f64 / total_ms).clamp(0.0, 1.0) * 10000.0).round() as i32;

        let position = tr_media_gif_trim_frame_position(
            lang,
            &(index + 1).to_string(),
            &format!("{:.2}", times[index] as f64 / 1000.0),
            &count.to_string(),
        );
        let sel_secs = format!("{:.2}", (times[e + 1] - times[s]) as f64 / 1000.0);
        let hint = if indep {
            tr_media_gif_trim_selection_lossless(lang, &sel_secs)
        } else {
            tr_media_gif_trim_selection_reencode(lang, &sel_secs)
        };

        let mut model = dialog_model(
            tr_media_gif_trim_title(lang),
            "",
            vec![
                field_image(pw, ph, 265),
                field_label(&position),
                field_range(from_10k, to_10k, pos_10k),
                field_buttons(
                    0,
                    &[
                        tr_media_player_previous(lang),
                        tr_media_player_play(lang),
                        tr_media_player_pause(lang),
                        tr_media_player_next(lang),
                    ],
                ),
                field_buttons(
                    4,
                    &[
                        tr_media_action_set_start(lang),
                        tr_media_action_set_end(lang),
                        tr_media_action_save_gif(lang),
                    ],
                ),
                number_field(
                    tr_media_gif_trim_first_frame(lang),
                    first_text,
                    1..=count as i32,
                    1,
                    "",
                ),
                number_field(
                    tr_media_gif_trim_last_frame(lang),
                    last_text,
                    1..=count as i32,
                    1,
                    "",
                ),
                time_field(tr_media_field_start_time(lang), start_time_text),
                time_field(tr_media_field_end_time(lang), end_time_text),
                field_choice(
                    tr_media_gif_trim_encoding(lang),
                    *mode_idx,
                    &[
                        tr_media_gif_trim_mode_lossless(lang),
                        tr_media_gif_trim_mode_reencode(lang),
                    ],
                    indep,
                ),
                field_label(&hint),
            ],
            &[tr_media_action_close(lang)],
            866,
            760,
        );
        model["pw"] = json!(pw);
        model["ph"] = json!(ph);
        model["interval"] = json!(if playing { 35 } else { 0 });
        Ok((model, preview))
    };

    let (initial_model, initial_preview) = build_state(
        &mut gif,
        index,
        &first_text,
        &last_text,
        &mut start_time_text,
        &mut end_time_text,
        &mut mode_idx,
        playing,
    )?;

    let stem = path
        .file_stem()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_else(|| "animation".into());

    let _ = live(initial_model, Some(&initial_preview), |code, val| {
        if (100_000..=130_002).contains(&code) {
            playing = false;
            let part = (code - 100_000) / 10_001;
            let ratio = ((code - 100_000) % 10_001) as f64 / 10_000.0;
            let target = nearest_boundary(&times, ratio * total_ms / 1000.0);
            let s = parse_start(&first_text);
            let e = parse_end(&last_text, s);
            if part == 1 {
                let ns = target.min(e);
                first_text = (ns + 1).to_string();
                index = parse_start(&first_text);
            } else if part == 2 {
                let nl = (s + 1).max(target).min(count);
                last_text = nl.to_string();
                index = parse_end(&last_text, parse_start(&first_text));
            } else {
                index = target.min(count - 1);
            }
        } else {
            let vals = reply_values(&val);
            if vals.len() >= 10 {
                let new_first = &vals[5];
                let new_last = &vals[6];
                let new_st = &vals[7];
                let new_et = &vals[8];
                let new_mode = &vals[9];

                if *new_first != first_text {
                    first_text = new_first.clone();
                } else if *new_st != start_time_text {
                    if let Some(secs) = read_time(new_st) {
                        let s = parse_start(&first_text);
                        let e = parse_end(&last_text, s);
                        let target = nearest_boundary(&times, secs);
                        first_text = (target.min(e) + 1).to_string();
                        index = parse_start(&first_text);
                    }
                }

                if *new_last != last_text {
                    last_text = new_last.clone();
                } else if *new_et != end_time_text {
                    if let Some(secs) = read_time(new_et) {
                        let s = parse_start(&first_text);
                        let target = nearest_boundary(&times, secs);
                        last_text = (s + 1).max(target).min(count).to_string();
                        index = parse_end(&last_text, s);
                    }
                }

                if let Ok(m) = new_mode.parse::<usize>() {
                    if m < 2 {
                        mode_idx = m;
                    }
                }
            }

            match code {
                20 => {
                    if playing {
                        let delay = u128::from(gif.frames()[index].delay);
                        if last_tick.elapsed().as_millis() >= delay {
                            let s = parse_start(&first_text);
                            let e = parse_end(&last_text, s);
                            index = if index >= e { s } else { index + 1 };
                            last_tick = Instant::now();
                        }
                    }
                }
                100 => {
                    // Previous
                    playing = false;
                    index = index.saturating_sub(1);
                }
                101 => {
                    // Play
                    let s = parse_start(&first_text);
                    let e = parse_end(&last_text, s);
                    if index < s || index >= e {
                        index = s;
                    }
                    playing = true;
                    last_tick = Instant::now();
                }
                102 => {
                    // Pause
                    playing = false;
                }
                103 => {
                    // Next
                    playing = false;
                    if index + 1 < count {
                        index += 1;
                    }
                }
                104 => {
                    // Set start
                    first_text = (index + 1).to_string();
                }
                105 => {
                    // Set end
                    last_text = (index + 1).to_string();
                }
                106 => {
                    // Save GIF
                    playing = false;
                    let res = (|| -> Res<bool> {
                        let a = parse_number(&first_text, 1, count as i32)? as usize - 1;
                        let b =
                            parse_number(&last_text, (a + 1) as i32, count as i32)? as usize - 1;
                        let output = match choose_gif(
                            &format!("{stem}-trimmed.gif"),
                            std::slice::from_ref(&path),
                        ) {
                            Ok(p) => p,
                            Err(e) if e.is_empty() => return Ok(false),
                            Err(e) => return Err(e),
                        };
                        let out_bytes = if mode_idx == 0 && gif.independent(a) {
                            gif.trim(a, b)?
                        } else {
                            gif.reencode(a, b)?
                        };
                        atomic_write(&output, &out_bytes)?;
                        Ok(true)
                    })();
                    match res {
                        Ok(true) => return Ok(None),
                        Ok(false) => {}
                        Err(e) => show_message("Picarina", &e),
                    }
                }
                _ => {}
            }
        }

        let (next_model, next_preview) = build_state(
            &mut gif,
            index,
            &first_text,
            &last_text,
            &mut start_time_text,
            &mut end_time_text,
            &mut mode_idx,
            playing,
        )?;
        Ok(Some((next_model, Some(next_preview))))
    })?;

    Ok(())
}
