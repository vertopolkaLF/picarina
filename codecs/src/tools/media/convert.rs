//! Video conversion (`video`) and trim dispatch (`trim`).

use super::ffmpeg::{
    convert_args, encoder, encoder_label, export_with_progress, read_time, ENCODERS,
};
use super::*;
use super::{gif_trim, video_trim};

#[allow(clippy::too_many_arguments)]
pub(super) fn convert_model(
    lang: UiLang,
    fname: &str,
    enc_idx: usize,
    rate_idx: usize,
    quality: &str,
    kbps: &str,
    fps: &str,
    start: &str,
    duration: &str,
    width: &str,
    mute: bool,
    reveal: bool,
    error: &str,
) -> Value {
    let encoder_names: Vec<&str> = ENCODERS.iter().map(|e| encoder_label(e, lang)).collect();
    let rate_names: &[&str] = &[
        tr_media_convert_rate_constant_quality(lang),
        tr_media_convert_rate_target_bitrate(lang),
    ];
    let ext = ENCODERS[enc_idx].ext;
    let animated = matches!(ext, "apng" | "webp" | "gif");
    let rate_enabled = !animated;
    let kbps_enabled = !animated && rate_idx == 1;
    let quality_enabled = !animated && rate_idx == 0;
    let fps_enabled = animated;
    let help = if animated {
        tr_media_convert_help_animation(lang)
    } else if enc_idx >= 10 {
        tr_media_convert_help_hardware(lang)
    } else {
        tr_media_convert_help_quality(lang)
    };
    dialog_model(
        tr_media_convert_title(lang),
        error,
        vec![
            field_label(fname),
            field_choice(
                tr_media_convert_video_encoder(lang),
                enc_idx,
                &encoder_names,
                true,
            ),
            field_choice(
                tr_media_convert_rate_control(lang),
                rate_idx,
                rate_names,
                rate_enabled,
            ),
            media_number(
                tr_media_convert_quality_range(lang),
                quality,
                0,
                51,
                "",
                quality_enabled,
            ),
            media_number(
                tr_media_convert_bitrate_kbps(lang),
                kbps,
                1,
                1_000_000,
                loc::tr_settings_common_unit_kbps(lang),
                kbps_enabled,
            ),
            media_number(
                tr_media_convert_animation_fps(lang),
                fps,
                1,
                120,
                "",
                fps_enabled,
            ),
            field_label(help),
            time_field(tr_media_field_start(lang), start),
            time_field(tr_media_field_length_all(lang), duration),
            number_field(
                tr_media_field_width_source(lang),
                width,
                0..=8192,
                1,
                loc::tr_settings_common_unit_px(lang),
            ),
            field_switch(tr_media_convert_remove_audio(lang), mute, rate_enabled),
            field_switch(tr_media_convert_show_in_explorer(lang), reveal, true),
        ],
        &[tr_media_action_cancel(lang), tr_media_action_save_as(lang)],
        598,
        630,
    )
}

pub(super) fn trim(prefs: &Value) -> Res<()> {
    let source = pick(&videos_filter(ui_lang()))?;
    if source
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| e.eq_ignore_ascii_case("gif"))
    {
        return gif_trim::open(prefs, Some(source));
    }
    video_trim::trim_video(&encoder(prefs)?, &source)
}

pub(super) fn convert_video(prefs: &Value) -> Res<()> {
    let lang = ui_lang();
    let exe = encoder(prefs)?;
    let source = pick(&videos_filter(lang))?;
    let fname = source
        .file_name()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_default();

    let mut enc_idx: usize = 0;
    let mut rate_idx: usize = 0;
    let mut quality = String::from("20");
    let mut kbps = String::from("4000");
    let mut fps = pref_i32(prefs, "GifFps", 12).to_string();
    let mut start = String::from("0");
    let mut duration = String::from("0");
    let mut width = String::from("0");
    let mut mute = false;
    let mut reveal = false;
    let mut error = String::new();

    let build_model = |enc_idx: usize,
                       rate_idx: usize,
                       quality: &str,
                       kbps: &str,
                       fps: &str,
                       start: &str,
                       duration: &str,
                       width: &str,
                       mute: bool,
                       reveal: bool,
                       error: &str| {
        convert_model(
            lang, &fname, enc_idx, rate_idx, quality, kbps, fps, start, duration, width, mute,
            reveal, error,
        )
    };

    let apply_reply = |vals: &[String],
                       enc_idx: &mut usize,
                       rate_idx: &mut usize,
                       quality: &mut String,
                       kbps: &mut String,
                       fps: &mut String,
                       start: &mut String,
                       duration: &mut String,
                       width: &mut String,
                       mute: &mut bool,
                       reveal: &mut bool| {
        if let Some(v) = vals.get(1).and_then(|s| s.parse::<usize>().ok()) {
            if v < ENCODERS.len() {
                *enc_idx = v;
            }
        }
        if let Some(v) = vals.get(2).and_then(|s| s.parse::<usize>().ok()) {
            if v < 2 {
                *rate_idx = v;
            }
        }
        if let Some(v) = vals.get(3) {
            *quality = v.clone();
        }
        if let Some(v) = vals.get(4) {
            *kbps = v.clone();
        }
        if let Some(v) = vals.get(5) {
            *fps = v.clone();
        }
        if let Some(v) = vals.get(7) {
            *start = v.clone();
        }
        if let Some(v) = vals.get(8) {
            *duration = v.clone();
        }
        if let Some(v) = vals.get(9) {
            *width = v.clone();
        }
        if let Some(v) = vals.get(10) {
            *mute = v == "true";
        }
        if let Some(v) = vals.get(11) {
            *reveal = v == "true";
        }
    };

    let (from, length, size, rate, crf, bitrate) = loop {
        let initial = build_model(
            enc_idx, rate_idx, &quality, &kbps, &fps, &start, &duration, &width, mute, reveal,
            &error,
        );
        let (code, reply) = live(initial, None, |_code, val| {
            let vals = reply_values(&val);
            apply_reply(
                &vals,
                &mut enc_idx,
                &mut rate_idx,
                &mut quality,
                &mut kbps,
                &mut fps,
                &mut start,
                &mut duration,
                &mut width,
                &mut mute,
                &mut reveal,
            );
            Ok(Some((
                build_model(
                    enc_idx, rate_idx, &quality, &kbps, &fps, &start, &duration, &width, mute,
                    reveal, &error,
                ),
                None,
            )))
        })?;
        if code != 11 {
            return Ok(());
        }
        let vals = reply_values(&reply);
        apply_reply(
            &vals,
            &mut enc_idx,
            &mut rate_idx,
            &mut quality,
            &mut kbps,
            &mut fps,
            &mut start,
            &mut duration,
            &mut width,
            &mut mute,
            &mut reveal,
        );
        let validated = (|| -> Res<(f64, f64, i32, i32, i32, i32)> {
            let from = read_time(&start)
                .ok_or_else(|| tr_media_error_invalid_time_format(lang).to_string())?;
            let length = read_time(&duration)
                .ok_or_else(|| tr_media_error_invalid_time_format(lang).to_string())?;
            let ext = ENCODERS[enc_idx].ext;
            let animated = matches!(ext, "apng" | "webp" | "gif");
            let size = parse_number(&width, 0, 8192)?;
            let rate = if animated {
                parse_number(&fps, 1, 120)?
            } else {
                12
            };
            let crf = if !animated && rate_idx == 0 {
                parse_number(&quality, 0, 51)?
            } else {
                20
            };
            let bitrate = if !animated && rate_idx == 1 {
                parse_number(&kbps, 1, 1_000_000)?
            } else {
                0
            };
            Ok((from, length, size, rate, crf, bitrate))
        })();
        match validated {
            Ok(v) => break v,
            Err(e) => error = e,
        }
    };

    let choice = ENCODERS[enc_idx];
    let stem = source
        .file_stem()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_else(|| "video".into());
    let filter = format!("{}|*.{}", choice.ext.to_ascii_uppercase(), choice.ext);
    let output = choose_save(&filter, &format!("{stem}-processed.{}", choice.ext))?;

    let src_str = source.to_string_lossy().into_owned();
    let ext = choice.ext.to_owned();
    let codec = choice.codec;
    export_with_progress(
        exe,
        source,
        output,
        ext.clone(),
        move |temp| {
            convert_args(
                &src_str,
                temp,
                &ext,
                from,
                length,
                size,
                rate,
                crf,
                Some(codec),
                bitrate,
                mute,
            )
        },
        reveal,
    )
}
