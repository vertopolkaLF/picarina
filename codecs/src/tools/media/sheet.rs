//! Video contact sheet & frame extraction (`video-thumbs`), plus anti-aliased
//! contact-sheet renderer using resvg + tiny_skia.

use super::ffmpeg::{encoder, frame_at, probe_length, read_time, run_with_progress, timestamp};
use super::*;
use image::imageops::FilterType;
use resvg::{tiny_skia, usvg};
use std::sync::atomic::Ordering;
use std::sync::{Arc, Mutex, OnceLock};
use std::time::{SystemTime, UNIX_EPOCH};

struct XorShift64(u64);
impl XorShift64 {
    fn from_time() -> Self {
        let seed = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map(|d| d.as_nanos() as u64)
            .unwrap_or(0x9E37_79B9_7F4A_7C15);
        Self(if seed == 0 {
            0xCAFE_BABE_DEAD_BEEF
        } else {
            seed
        })
    }
    fn next_f64(&mut self) -> f64 {
        let mut x = self.0;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        self.0 = x;
        ((x >> 11) as f64) / ((1u64 << 53) as f64)
    }
}

pub(super) fn samples<F, S>(
    exe: &Path,
    file: &Path,
    start: f64,
    mut duration: f64,
    width: i32,
    count: usize,
    cancel: &dyn Fn() -> bool,
    mut progress: F,
    distribution: usize,
    mut save: Option<S>,
    collect: bool,
) -> Res<(Vec<RgbaImage>, Vec<String>)>
where
    F: FnMut(usize),
    S: FnMut(&RgbaImage, usize) -> Res<()>,
{
    let lang = ui_lang();
    if duration <= 0.0 {
        duration = probe_length(exe, file)? - start;
    }
    if duration <= 0.0 {
        return Err(tr_media_sheet_error_start_outside(lang).into());
    }
    let mut frames = Vec::new();
    let mut labels = Vec::new();
    let mut pixels: u64 = 0;
    let mut rng = XorShift64::from_time();

    for i in 0..count {
        if cancel() {
            return Ok((frames, labels));
        }
        let fraction = match distribution {
            1 => (i + 1) as f64 / (count + 1) as f64,
            2 => (i as f64 + rng.next_f64()) / count as f64,
            _ => i as f64 / count as f64,
        };
        let seconds = start + duration * fraction;
        progress(i + 1);
        let Some(frame) = frame_at(exe, file, seconds, width, 0)? else {
            break;
        };
        if cancel() {
            return Ok((frames, labels));
        }
        if let Some(ref mut cb) = save {
            cb(&frame, i + 1)?;
        }
        if collect {
            pixels = pixels.saturating_add(u64::from(frame.width()) * u64::from(frame.height()));
            if pixels > MAX_PIXELS {
                return Err(tr_media_sheet_error_smaller_grid(lang).into());
            }
            frames.push(frame);
        }
        labels.push(timestamp(seconds));
    }
    if labels.is_empty() {
        return Err(tr_media_sheet_error_no_frames(lang).into());
    }
    Ok((frames, labels))
}

fn xml_escape(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    for c in s.chars() {
        match c {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"),
            '\'' => out.push_str("&apos;"),
            _ => out.push(c),
        }
    }
    out
}

fn font_db() -> Arc<usvg::fontdb::Database> {
    static FONTS: OnceLock<Arc<usvg::fontdb::Database>> = OnceLock::new();
    FONTS
        .get_or_init(|| {
            let mut db = usvg::fontdb::Database::new();
            db.load_system_fonts();
            db.set_sans_serif_family("Segoe UI");
            Arc::new(db)
        })
        .clone()
}

fn render_svg_layer(svg: &str, w: u32, h: u32) -> Res<Vec<u8>> {
    let lang = ui_lang();
    let mut opts = usvg::Options::default();
    opts.image_href_resolver.resolve_string = Box::new(|_, _| None);
    opts.fontdb = font_db();
    let tree = usvg::Tree::from_str(svg, &opts)
        .map_err(|_| tr_media_sheet_error_render_layout(lang).to_string())?;
    let mut pix = tiny_skia::Pixmap::new(w, h)
        .ok_or_else(|| tr_media_sheet_error_too_large(lang).to_string())?;
    resvg::render(&tree, tiny_skia::Transform::identity(), &mut pix.as_mut());
    // Convert premultiplied RGBA from tiny_skia to straight RGBA
    let mut data = pix.take();
    for px in data.chunks_exact_mut(4) {
        let a = u16::from(px[3]);
        if a != 0 && a != 255 {
            for ch in &mut px[..3] {
                *ch = ((u16::from(*ch) * 255 + a / 2) / a).min(255) as u8;
            }
        }
    }
    Ok(data)
}

fn rounded_rect_coverage(px: f32, py: f32, x: f32, y: f32, w: f32, h: f32, r: f32) -> f32 {
    let cx = px + 0.5;
    let cy = py + 0.5;
    if cx < x || cx > x + w || cy < y || cy > y + h {
        return 0.0;
    }
    let rx = (x + r - cx).max(0.0).max(cx - (x + w - r));
    let ry = (y + r - cy).max(0.0).max(cy - (y + h - r));
    if rx == 0.0 || ry == 0.0 {
        return 1.0;
    }
    let dist = (rx * rx + ry * ry).sqrt();
    (r + 0.5 - dist).clamp(0.0, 1.0)
}

fn alpha_over(dst: &mut [u8], src: [u8; 4], mask: f32) {
    let sa = (f32::from(src[3]) / 255.0) * mask;
    if sa <= 0.0 {
        return;
    }
    if sa >= 0.999 {
        dst[0] = src[0];
        dst[1] = src[1];
        dst[2] = src[2];
        dst[3] = 255;
        return;
    }
    let inv = 1.0 - sa;
    dst[0] = (f32::from(src[0]) * sa + f32::from(dst[0]) * inv)
        .round()
        .clamp(0.0, 255.0) as u8;
    dst[1] = (f32::from(src[1]) * sa + f32::from(dst[1]) * inv)
        .round()
        .clamp(0.0, 255.0) as u8;
    dst[2] = (f32::from(src[2]) * sa + f32::from(dst[2]) * inv)
        .round()
        .clamp(0.0, 255.0) as u8;
    dst[3] = 255;
}

pub(super) fn render_sheet(
    images: &[RgbaImage],
    labels: Option<&[String]>,
    columns: u32,
    thumb_width: u32,
    thumb_height: u32,
    gap: u32,
    dark: bool,
    padding: u32,
    title: Option<&str>,
    outlines: bool,
    shadows: bool,
) -> Res<RgbaImage> {
    let lang = ui_lang();
    if images.is_empty() || columns < 1 {
        return Err(tr_media_sheet_error_at_least_one_image(lang).into());
    }
    let cols = columns.min(images.len() as u32);
    let rows = (images.len() as u32).div_ceil(cols);
    let label_height = if labels.is_some() {
        (thumb_width / 10).clamp(24, 50)
    } else {
        0
    };
    let title_trimmed = title.map(str::trim).filter(|t| !t.is_empty());
    let heading: u32 = if title_trimmed.is_some() { 42 } else { 0 };

    let width = cols
        .checked_mul(thumb_width)
        .and_then(|v| v.checked_add((cols - 1) * gap))
        .and_then(|v| v.checked_add(padding * 2))
        .ok_or_else(|| tr_media_sheet_error_overflow(lang).to_string())?;
    let height = rows
        .checked_mul(thumb_height + label_height)
        .and_then(|v| v.checked_add((rows - 1) * gap))
        .and_then(|v| v.checked_add(padding * 2))
        .and_then(|v| v.checked_add(heading))
        .ok_or_else(|| tr_media_sheet_error_overflow(lang).to_string())?;
    validate_image_size(width, height)?;

    let bg_hex = if dark { "#0E1016" } else { "#FFFFFF" };
    let fg_hex = if dark { "#F4F4F5" } else { "#1A1D25" };
    let tile_hex = if dark { "#1D2431" } else { "#EFF2F7" };
    let rim_hex = if dark { "#383E4B" } else { "#C0C8D3" };
    let shadow_opacity = if dark { "0.122" } else { "0.051" };

    // Base SVG: background, optional title, tile shadows, tile boxes, and labels.
    let mut svg = format!(
        r#"<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}">
<rect width="{width}" height="{height}" fill="{bg_hex}"/>"#
    );
    if let Some(t) = title_trimmed {
        let escaped = xml_escape(t);
        let ty = padding + 22;
        svg.push_str(&format!(
            r#"<text x="{padding}" y="{ty}" fill="{fg_hex}" font-family="Google Sans, Segoe UI, Arial, sans-serif" font-size="18" font-weight="600">{escaped}</text>"#
        ));
    }

    let font_size = (f64::from(label_height) * 0.48).clamp(12.0, 22.0);
    for (i, _) in images.iter().enumerate() {
        let col = (i as u32) % cols;
        let row = (i as u32) / cols;
        let x = padding + col * (thumb_width + gap);
        let y = padding + heading + row * (thumb_height + label_height + gap);
        if shadows {
            for j in 0..5i32 {
                let sx = x as i32 - j;
                let sy = y as i32 + 3 - j;
                let sw = thumb_width as i32 + j * 2;
                let sh = thumb_height as i32 + j * 2;
                let r = 6 + j;
                svg.push_str(&format!(
                    r##"<rect x="{sx}" y="{sy}" width="{sw}" height="{sh}" rx="{r}" ry="{r}" fill="#000000" fill-opacity="{shadow_opacity}"/>"##
                ));
            }
        }
        svg.push_str(&format!(
            r#"<rect x="{x}" y="{y}" width="{thumb_width}" height="{thumb_height}" rx="6" ry="6" fill="{tile_hex}"/>"#
        ));
        if let Some(lbls) = labels {
            if let Some(lbl) = lbls.get(i) {
                let escaped = xml_escape(lbl);
                let cx = f64::from(x) + f64::from(thumb_width) * 0.5;
                let cy =
                    f64::from(y + thumb_height) + f64::from(label_height) * 0.5 + font_size * 0.35;
                svg.push_str(&format!(
                    r#"<text x="{cx:.1}" y="{cy:.1}" fill="{fg_hex}" font-family="Google Sans, Segoe UI, Arial, sans-serif" font-size="{font_size:.1}" font-weight="500" text-anchor="middle">{escaped}</text>"#
                ));
            }
        }
    }
    svg.push_str("</svg>");

    let mut pixels = render_svg_layer(&svg, width, height)?;

    // Composite each scaled thumbnail clipped to its rounded tile rectangle.
    let stride = width as usize * 4;
    for (i, source) in images.iter().enumerate() {
        let col = (i as u32) % cols;
        let row = (i as u32) / cols;
        let tx = padding + col * (thumb_width + gap);
        let ty = padding + heading + row * (thumb_height + label_height + gap);
        let factor = (f64::from(thumb_width) / f64::from(source.width()))
            .min(f64::from(thumb_height) / f64::from(source.height()));
        let sw = ((f64::from(source.width()) * factor).round() as u32)
            .max(1)
            .min(thumb_width);
        let sh = ((f64::from(source.height()) * factor).round() as u32)
            .max(1)
            .min(thumb_height);
        let scaled = if source.width() == sw && source.height() == sh {
            source.clone()
        } else {
            image::imageops::resize(source, sw, sh, FilterType::CatmullRom)
        };
        let ox = tx + (thumb_width - sw) / 2;
        let oy = ty + (thumb_height - sh) / 2;
        let src_raw = scaled.as_raw();
        for sy in 0..sh {
            let dy = oy + sy;
            for sx in 0..sw {
                let dx = ox + sx;
                let cov = rounded_rect_coverage(
                    dx as f32,
                    dy as f32,
                    tx as f32,
                    ty as f32,
                    thumb_width as f32,
                    thumb_height as f32,
                    6.0,
                );
                if cov <= 0.0 {
                    continue;
                }
                let si = ((sy * sw + sx) * 4) as usize;
                let di = dy as usize * stride + dx as usize * 4;
                alpha_over(
                    &mut pixels[di..di + 4],
                    [
                        src_raw[si],
                        src_raw[si + 1],
                        src_raw[si + 2],
                        src_raw[si + 3],
                    ],
                    cov,
                );
            }
        }
    }

    // Optional rounded outlines rendered on top of thumbnails.
    if outlines {
        let mut border_svg = format!(
            r#"<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}">"#
        );
        for i in 0..images.len() {
            let col = (i as u32) % cols;
            let row = (i as u32) / cols;
            let x = f64::from(padding + col * (thumb_width + gap)) + 0.5;
            let y = f64::from(padding + heading + row * (thumb_height + label_height + gap)) + 0.5;
            let bw = f64::from(thumb_width) - 1.0;
            let bh = f64::from(thumb_height) - 1.0;
            border_svg.push_str(&format!(
                r#"<rect x="{x:.1}" y="{y:.1}" width="{bw:.1}" height="{bh:.1}" rx="6" ry="6" fill="none" stroke="{rim_hex}" stroke-width="1"/>"#
            ));
        }
        border_svg.push_str("</svg>");
        let overlay = render_svg_layer(&border_svg, width, height)?;
        for (dst, src) in pixels.chunks_exact_mut(4).zip(overlay.chunks_exact(4)) {
            if src[3] > 0 {
                alpha_over(dst, [src[0], src[1], src[2], src[3]], 1.0);
            }
        }
    }

    RgbaImage::from_raw(width, height, pixels)
        .ok_or_else(|| tr_media_sheet_error_assemble(lang).to_string())
}

pub(super) fn video_sheet(prefs: &Value) -> Res<()> {
    let lang = ui_lang();
    let exe = encoder(prefs)?;
    let file = pick(&videos_filter(lang))?;
    let fname = file
        .file_name()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_default();
    let default_folder = file
        .parent()
        .map(|p| p.to_string_lossy().into_owned())
        .unwrap_or_else(|| pref_folder(prefs).to_string_lossy().into_owned());

    let sampling_choices: &[&str] = &[
        tr_media_sheet_sampling_from_start(lang),
        tr_media_sheet_sampling_evenly(lang),
        tr_media_sheet_sampling_random(lang),
    ];
    let dest_choices: &[&str] = &[
        tr_media_sheet_output_sheet(lang),
        tr_media_sheet_output_frames(lang),
        tr_media_sheet_output_both(lang),
    ];
    let pref_fmt = pref_format(prefs);
    let mut format_idx = FORMATS
        .iter()
        .position(|&f| f == pref_fmt.as_str())
        .unwrap_or(0);

    let mut columns = String::from("4");
    let mut rows = String::from("3");
    let mut width = String::from("320");
    let mut start = String::from("0");
    let mut length = String::from("0");
    let mut sampling_idx: usize = 1;
    let mut dest_idx: usize = 0;
    let mut suffix = String::from("-frame");
    let mut folder_text = default_folder;
    let mut reveal = false;
    let mut gap = String::from("14");
    let mut padding = String::from("18");
    let mut show_ts = true;
    let mut metadata = true;
    let mut dark = true;
    let mut border = false;
    let mut shadow = false;
    let mut error = String::new();

    #[allow(clippy::too_many_arguments)]
    let build_model = |columns: &str,
                       rows: &str,
                       width: &str,
                       start: &str,
                       length: &str,
                       sampling_idx: usize,
                       dest_idx: usize,
                       format_idx: usize,
                       suffix: &str,
                       folder_text: &str,
                       reveal: bool,
                       gap: &str,
                       padding: &str,
                       show_ts: bool,
                       metadata: bool,
                       dark: bool,
                       border: bool,
                       shadow: bool,
                       error: &str| {
        let export = dest_idx != 0;
        let grid = dest_idx != 1;
        dialog_model(
            tr_media_sheet_title(lang),
            error,
            vec![
                field_label(&fname),
                number_field(tr_media_sheet_columns(lang), columns, 1..=12, 1, ""),
                number_field(tr_media_sheet_rows(lang), rows, 1..=12, 1, ""),
                number_field(
                    tr_media_field_width_source(lang),
                    width,
                    0..=4096,
                    1,
                    loc::tr_settings_common_unit_px(lang),
                ),
                time_field(tr_media_field_start(lang), start),
                time_field(tr_media_field_length_all(lang), length),
                field_choice(
                    tr_media_sheet_sampling(lang),
                    sampling_idx,
                    sampling_choices,
                    true,
                ),
                field_choice(tr_media_sheet_output(lang), dest_idx, dest_choices, true),
                field_choice(tr_media_sheet_image_format(lang), format_idx, FORMATS, export),
                field_input(tr_media_sheet_name_suffix(lang), suffix, export),
                field_input(tr_media_sheet_output_folder(lang), folder_text, export),
                field_switch(tr_media_sheet_show_first_in_explorer(lang), reveal, export),
                media_number(
                    tr_media_sheet_tile_gap(lang),
                    gap,
                    0,
                    256,
                    loc::tr_settings_common_unit_px(lang),
                    grid,
                ),
                media_number(
                    tr_media_sheet_outer_padding(lang),
                    padding,
                    0,
                    512,
                    loc::tr_settings_common_unit_px(lang),
                    grid,
                ),
                field_switch(tr_media_sheet_show_timestamps(lang), show_ts, grid),
                field_switch(tr_media_sheet_video_details(lang), metadata, grid),
                field_switch(tr_media_sheet_dark_background(lang), dark, grid),
                field_switch(tr_media_sheet_borders(lang), border, grid),
                field_switch(tr_media_sheet_shadows(lang), shadow, grid),
                field_label(tr_media_sheet_help(lang)),
            ],
            &[tr_media_action_cancel(lang), tr_media_action_create(lang)],
            606,
            760,
        )
    };

    #[allow(clippy::too_many_arguments)]
    let apply_reply = |vals: &[String],
                       columns: &mut String,
                       rows: &mut String,
                       width: &mut String,
                       start: &mut String,
                       length: &mut String,
                       sampling_idx: &mut usize,
                       dest_idx: &mut usize,
                       format_idx: &mut usize,
                       suffix: &mut String,
                       folder_text: &mut String,
                       reveal: &mut bool,
                       gap: &mut String,
                       padding: &mut String,
                       show_ts: &mut bool,
                       metadata: &mut bool,
                       dark: &mut bool,
                       border: &mut bool,
                       shadow: &mut bool| {
        if let Some(v) = vals.get(1) {
            *columns = v.clone();
        }
        if let Some(v) = vals.get(2) {
            *rows = v.clone();
        }
        if let Some(v) = vals.get(3) {
            *width = v.clone();
        }
        if let Some(v) = vals.get(4) {
            *start = v.clone();
        }
        if let Some(v) = vals.get(5) {
            *length = v.clone();
        }
        if let Some(v) = vals.get(6).and_then(|s| s.parse::<usize>().ok()) {
            if v < sampling_choices.len() {
                *sampling_idx = v;
            }
        }
        if let Some(v) = vals.get(7).and_then(|s| s.parse::<usize>().ok()) {
            if v < dest_choices.len() {
                *dest_idx = v;
            }
        }
        if let Some(v) = vals.get(8).and_then(|s| s.parse::<usize>().ok()) {
            if v < FORMATS.len() {
                *format_idx = v;
            }
        }
        if let Some(v) = vals.get(9) {
            *suffix = v.clone();
        }
        if let Some(v) = vals.get(10) {
            *folder_text = v.clone();
        }
        if let Some(v) = vals.get(11) {
            *reveal = v == "true";
        }
        if let Some(v) = vals.get(12) {
            *gap = v.clone();
        }
        if let Some(v) = vals.get(13) {
            *padding = v.clone();
        }
        if let Some(v) = vals.get(14) {
            *show_ts = v == "true";
        }
        if let Some(v) = vals.get(15) {
            *metadata = v == "true";
        }
        if let Some(v) = vals.get(16) {
            *dark = v == "true";
        }
        if let Some(v) = vals.get(17) {
            *border = v == "true";
        }
        if let Some(v) = vals.get(18) {
            *shadow = v == "true";
        }
    };

    let (cols, count, tile, space, outer, from, seconds) = loop {
        let initial = build_model(
            &columns,
            &rows,
            &width,
            &start,
            &length,
            sampling_idx,
            dest_idx,
            format_idx,
            &suffix,
            &folder_text,
            reveal,
            &gap,
            &padding,
            show_ts,
            metadata,
            dark,
            border,
            shadow,
            &error,
        );
        let (code, reply) = live(initial, None, |_code, val| {
            let vals = reply_values(&val);
            apply_reply(
                &vals,
                &mut columns,
                &mut rows,
                &mut width,
                &mut start,
                &mut length,
                &mut sampling_idx,
                &mut dest_idx,
                &mut format_idx,
                &mut suffix,
                &mut folder_text,
                &mut reveal,
                &mut gap,
                &mut padding,
                &mut show_ts,
                &mut metadata,
                &mut dark,
                &mut border,
                &mut shadow,
            );
            Ok(Some((
                build_model(
                    &columns,
                    &rows,
                    &width,
                    &start,
                    &length,
                    sampling_idx,
                    dest_idx,
                    format_idx,
                    &suffix,
                    &folder_text,
                    reveal,
                    &gap,
                    &padding,
                    show_ts,
                    metadata,
                    dark,
                    border,
                    shadow,
                    &error,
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
            &mut columns,
            &mut rows,
            &mut width,
            &mut start,
            &mut length,
            &mut sampling_idx,
            &mut dest_idx,
            &mut format_idx,
            &mut suffix,
            &mut folder_text,
            &mut reveal,
            &mut gap,
            &mut padding,
            &mut show_ts,
            &mut metadata,
            &mut dark,
            &mut border,
            &mut shadow,
        );
        let validated = (|| -> Res<(u32, usize, i32, u32, u32, f64, f64)> {
            let cols = parse_number(&columns, 1, 12)? as u32;
            let r = parse_number(&rows, 1, 12)? as u32;
            let count = (cols * r) as usize;
            let tile = parse_number(&width, 0, 4096)?;
            if tile > 0 && tile < 32 {
                return Err(tr_media_sheet_error_min_tile_width(lang).into());
            }
            let space = parse_number(&gap, 0, 256)? as u32;
            let outer = parse_number(&padding, 0, 512)? as u32;
            let from = read_time(&start)
                .ok_or_else(|| tr_media_error_invalid_time_format(lang).to_string())?;
            let seconds = read_time(&length)
                .ok_or_else(|| tr_media_error_invalid_time_format(lang).to_string())?;
            if dest_idx != 0 && !Path::new(&folder_text).is_absolute() {
                return Err(tr_media_sheet_error_full_folder_path(lang).into());
            }
            Ok((cols, count, tile, space, outer, from, seconds))
        })();
        match validated {
            Ok(v) => break v,
            Err(e) => error = e,
        }
    };

    let export_folder = if dest_idx != 0 {
        Some(PathBuf::from(&folder_text))
    } else {
        None
    };
    let ext = format!(".{}", FORMATS[format_idx]);
    let base_stem = file
        .file_stem()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_else(|| "video".into());
    let stem = format_name(&format!("{base_stem}{suffix}"), tile.max(0) as u32, 0, 1);
    let combine = dest_idx != 1;
    let quality = pref_quality(prefs);
    let file_size_mb = std::fs::metadata(&file)
        .map(|m| m.len() as f64 / 1_048_576.0)
        .unwrap_or(0.0);

    let first_saved: Arc<Mutex<Option<PathBuf>>> = Arc::new(Mutex::new(None));
    let sheet_result: Arc<Mutex<Option<RgbaImage>>> = Arc::new(Mutex::new(None));
    let first_slot = Arc::clone(&first_saved);
    let sheet_slot = Arc::clone(&sheet_result);
    let folder_worker = export_folder.clone();
    let file_worker = file.clone();
    let fname_worker = fname.clone();

    let completed = run_with_progress(
        tr_media_sheet_title(lang),
        tr_media_sheet_reading_video(lang),
        Some(count as i32),
        move |cancel, status| {
            let save_cb = folder_worker.as_ref().map(|dir| {
                let dir = dir.clone();
                let stem = stem.clone();
                let ext = ext.clone();
                let first_slot = Arc::clone(&first_slot);
                move |img: &RgbaImage, i: usize| -> Res<()> {
                    let dest = next_unique_path(&dir, &format!("{stem}-{i:03}"), &ext)?;
                    write_image(img, &dest, quality)?;
                    if i == 1 {
                        *first_slot.lock().unwrap() = Some(dest);
                    }
                    Ok(())
                }
            });

            let (frames, labels) = samples(
                &exe,
                &file_worker,
                from,
                seconds,
                tile,
                count,
                &|| cancel.load(Ordering::SeqCst),
                |i| {
                    *status.lock().unwrap() = (
                        tr_media_sheet_reading_frame(lang, &i.to_string(), &count.to_string()),
                        i as i32,
                    );
                },
                sampling_idx,
                save_cb,
                combine,
            )?;

            if combine && !cancel.load(Ordering::SeqCst) {
                let title_str = if metadata {
                    let size_str = format!("{file_size_mb:.2}");
                    Some(tr_media_sheet_metadata(
                        lang,
                        frames.len() as u32,
                        &fname_worker,
                        &size_str,
                    ))
                } else {
                    None
                };
                let tw = frames.iter().map(RgbaImage::width).max().unwrap_or(1);
                let th = frames.iter().map(RgbaImage::height).max().unwrap_or(1);
                let sheet = render_sheet(
                    &frames,
                    if show_ts { Some(&labels) } else { None },
                    cols,
                    tw,
                    th,
                    space,
                    dark,
                    outer,
                    title_str.as_deref(),
                    border,
                    shadow,
                )?;
                *sheet_slot.lock().unwrap() = Some(sheet);
            }
            Ok(())
        },
    )?;

    if !completed {
        return Ok(());
    }

    let first_path = first_saved.lock().unwrap().take();
    if let Some(ref p) = first_path {
        if reveal {
            reveal_in_explorer(p);
        }
    }

    if let Some(sheet) = sheet_result.lock().unwrap().take() {
        let preview = fit_image(&sheet, 960);
        let (pw, ph) = preview.dimensions();
        let mut model = dialog_model(
            tr_media_sheet_title(lang),
            "",
            vec![
                field_label(&tr_media_sheet_dimensions_px(
                    lang,
                    &sheet.height().to_string(),
                    &sheet.width().to_string(),
                )),
                field_image(pw, ph, 440),
            ],
            &[tr_media_action_close(lang), tr_media_action_save_as(lang)],
            920,
            600,
        );
        model["pw"] = json!(pw);
        model["ph"] = json!(ph);
        let (code, _) = dialog(model, Some(&preview))?;
        if code == 11 {
            let _ = save_as(&sheet, prefs)?;
        }
    } else if first_path.is_some() && !reveal {
        if let Some(ref dir) = export_folder {
            let _ = report(tr_media_sheet_frames_saved(lang), &dir.to_string_lossy());
        }
    }

    Ok(())
}
