use super::*;
use image::imageops;
fn write(img: &RgbaImage, dir: &Path, stem: &str, ext: &str, prefs: &Value) -> Res<PathBuf> {
    let bytes = storage::encode(img, ext, prefs["Quality"].as_i64().unwrap_or(92) as i32)?;
    unique(dir, stem, ext, &bytes)
}
fn select_format(prefs: &Value, lang: UiLang) -> Value {
    choose(
        tr_util_batch_format(lang),
        FORMATS,
        FORMATS
            .iter()
            .position(|s| prefs["Format"] == *s)
            .unwrap_or(0),
    )
}
fn batch(cmd: &str, prefs: &Value) -> Res<()> {
    let lang = ui_lang();
    let files = pick_many(&images_filter(lang))?;
    let mut fields = vec![select_format(prefs, lang)];
    let recipe_names: Vec<&str> = prefs["Recipes"]
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(|r| r["Name"].as_str())
        .collect();
    let recipe_choices: Vec<&str> = std::iter::once(tr_util_batch_single_effect(lang))
        .chain(recipe_names.iter().copied())
        .collect();
    let effect_labels = filter_labels(lang);
    let title = match cmd {
        "batch-effects" => {
            fields.extend([
                choose(tr_util_batch_preset(lang), &recipe_choices, 0),
                choose(tr_util_batch_effect(lang), &effect_labels, 1),
                number_field(tr_util_batch_strength(lang), 20, -100..=100, 1, ""),
            ]);
            tr_util_batch_title_effects(lang)
        }
        "watermark" => {
            fields.extend([
                entry(tr_util_batch_watermark(lang), ""),
                number_field(tr_util_batch_opacity_percent(lang), 80, 0..=100, 1, "%"),
                number_field(
                    tr_util_batch_font_size(lang),
                    22,
                    1..=512,
                    1,
                    loc::tr_settings_common_unit_px(lang),
                ),
            ]);
            tr_util_batch_title_watermark(lang)
        }
        "icon" => {
            fields.clear();
            tr_util_batch_title_icons(lang)
        }
        "remove-meta" => {
            fields.push(f_label(tr_util_batch_copy_notice(lang)));
            tr_util_batch_title_remove_meta(lang)
        }
        "thumbnails" => {
            fields.push(number_field(
                tr_util_batch_longest_side(lang),
                320,
                1..=16384,
                1,
                loc::tr_settings_common_unit_px(lang),
            ));
            tr_util_batch_title_thumbnails(lang)
        }
        _ => {
            fields.extend([
                number_field(tr_util_batch_max_width(lang), 1920, 1..=65535, 1, loc::tr_settings_common_unit_px(lang)),
                number_field(tr_util_batch_max_height(lang), 1080, 1..=65535, 1, loc::tr_settings_common_unit_px(lang)),
                json!({"kind":"switch","label":tr_util_batch_keep_aspect_ratio(lang),"value":"true"}),
            ]);
            tr_util_batch_title_resize(lang)
        }
    };
    let v = if fields.is_empty() {
        Value::Null
    } else {
        ask(title, fields, tr_util_action_choose_destination(lang))?
    };
    let ext = if cmd == "icon" {
        "ico"
    } else {
        item(&v[0], FORMATS)?
    };
    let dir = pick_folder()?;
    let mut errors = vec![];
    let mut saved: u32 = 0;
    for path in files {
        let process = || -> Res<()> {
            let mut img = load(&path)?;
            match cmd {
                "batch" => {
                    let (w, h) = (
                        number(&v[1], 1, 65535)? as u32,
                        number(&v[2], 1, 65535)? as u32,
                    );
                    let (w, h) = if v[3] == "true" {
                        let scale = (w as f64 / img.width() as f64)
                            .min(h as f64 / img.height() as f64)
                            .min(1.);
                        (
                            (img.width() as f64 * scale).round().max(1.) as u32,
                            (img.height() as f64 * scale).round().max(1.) as u32,
                        )
                    } else {
                        (w, h)
                    };
                    let raw = crate::raster::scale(&img, img.width(), img.height(), w, h)
                        .ok_or_else(|| tr_util_batch_error_invalid_target_size(lang).to_string())?;
                    img = RgbaImage::from_raw(w, h, raw).unwrap()
                }
                "thumbnails" => img = appearance::fit_image(&img, number(&v[1], 1, 16384)? as u32)?,
                "watermark" => appearance::apply_watermark(
                    &mut img,
                    v[1].as_str().unwrap_or(""),
                    number(&v[2], 0, 100)? as f64 / 100.,
                    number(&v[3], 1, 512)? as i32,
                )?,
                "batch-effects" => {
                    let i = number(&v[1], 0, recipe_choices.len() - 1)?;
                    if i == 0 {
                        filter(
                            &mut img,
                            item(&v[2], FILTER_NAMES)?,
                            v[3].as_str()
                                .unwrap_or("")
                                .parse()
                                .map_err(|_| tr_util_batch_error_invalid_strength(lang))?,
                        )?
                    } else {
                        appearance::prepare(
                            &mut img,
                            &json!({"Recipe": recipe_names[i - 1]}),
                            prefs,
                        )?
                    }
                }
                _ => (),
            }
            let stem = path.file_stem().unwrap_or_default().to_string_lossy();
            write(&img, &dir, &stem, ext, prefs)?;
            Ok(())
        };
        match process() {
            Ok(()) => saved = saved.saturating_add(1),
            Err(e) => errors.push(format!("{}   {e}", path.display())),
        }
    }
    output(
        title,
        &format!(
            "{}\n{}",
            tr_util_batch_saved_files(lang, saved, &dir.display().to_string()),
            errors.join("\n")
        ),
    )
}
fn join(paths: &[PathBuf], sheet: bool) -> Res<RgbaImage> {
    let lang = ui_lang();
    if paths.is_empty() || paths.len() > 4096 {
        return Err(tr_util_combine_error_max_images(lang).into());
    }
    let (cols, gap, edge, vertical, labels) = if sheet {
        let v = ask(
            tr_util_sheet_title(lang),
            vec![
                number_field(tr_util_sheet_columns(lang), 4, 1..=60, 1, ""),
                number_field(
                    tr_util_sheet_tile_size(lang),
                    280,
                    32..=2048,
                    1,
                    loc::tr_settings_common_unit_px(lang),
                ),
                number_field(
                    tr_util_combine_gap(lang),
                    12,
                    0..=512,
                    1,
                    loc::tr_settings_common_unit_px(lang),
                ),
                json!({"kind":"switch","label":tr_util_sheet_file_names(lang),"value":"true"}),
            ],
            tr_util_action_create(lang),
        )?;
        (
            number(&v[0], 1, 60)?,
            number(&v[2], 0, 512)?,
            number(&v[1], 32, 2048)?,
            false,
            v[3] == "true",
        )
    } else {
        let v = ask(
            tr_util_combine_title(lang),
            vec![
                choose(
                    tr_util_combine_direction(lang),
                    &[
                        tr_util_combine_direction_vertical(lang),
                        tr_util_combine_direction_horizontal(lang),
                    ],
                    0,
                ),
                number_field(
                    tr_util_combine_gap(lang),
                    0,
                    0..=1024,
                    1,
                    loc::tr_settings_common_unit_px(lang),
                ),
            ],
            tr_util_action_combine(lang),
        )?;
        (
            1,
            number(&v[1], 0, 1024)?,
            0,
            number(&v[0], 0, 1)? == 0,
            false,
        )
    };
    let mut rects = vec![];
    let (mut w, mut h) = (0usize, 0usize);
    if sheet {
        w = cols * (edge + gap) + gap;
        h = paths.len().div_ceil(cols) * (edge + gap + if labels { 32 } else { 0 }) + gap;
    } else {
        for path in paths {
            let (a, b) = load(path)?.dimensions();
            rects.push((w, h));
            if vertical {
                h += b as usize + gap;
                w = w.max(a as usize)
            } else {
                w += a as usize + gap;
                h = h.max(b as usize)
            }
        }
        if vertical {
            h -= gap
        } else {
            w -= gap
        }
    }
    if w > 65535 || h > 65535 || w * h > 64 * 1024 * 1024 {
        return Err(tr_util_combine_error_fewer_or_smaller(lang).into());
    }
    let mut out = RgbaImage::from_pixel(
        w as u32,
        h as u32,
        image::Rgba(if sheet { [24, 27, 34, 255] } else { [0; 4] }),
    );
    for (i, path) in paths.iter().enumerate() {
        let img = load(path)?;
        if sheet {
            let tile = appearance::fit_image(&img, edge as u32)?;
            let x = gap + (i % cols) * (edge + gap);
            let y = gap + (i / cols) * (edge + gap + if labels { 32 } else { 0 });
            imageops::overlay(
                &mut out,
                &tile,
                (x + (edge - tile.width() as usize) / 2) as i64,
                (y + (edge - tile.height() as usize) / 2) as i64,
            );
            if labels {
                let mut label = RgbaImage::new(edge as u32, 32);
                appearance::apply_watermark(
                    &mut label,
                    &path.file_name().unwrap_or_default().to_string_lossy(),
                    1.,
                    13,
                )?;
                imageops::overlay(&mut out, &label, x as i64, (y + edge) as i64);
            }
        } else {
            let (x, y) = rects[i];
            imageops::overlay(
                &mut out,
                &img,
                if vertical { 0 } else { x as i64 },
                if vertical { y as i64 } else { 0 },
            );
        }
    }
    Ok(out)
}
fn split(prefs: &Value) -> Res<()> {
    let lang = ui_lang();
    let path = pick(&images_filter(lang))?;
    let img = load(&path)?;
    let v = ask(
        tr_util_split_title(lang),
        vec![
            number_field(
                tr_util_sheet_columns(lang),
                2,
                1..=img.width().min(100) as i32,
                1,
                "",
            ),
            number_field(
                tr_util_split_rows(lang),
                2,
                1..=img.height().min(100) as i32,
                1,
                "",
            ),
            select_format(prefs, lang),
        ],
        tr_util_action_choose_destination(lang),
    )?;
    let cols = number(&v[0], 1, 100.min(img.width() as usize))? as u32;
    let rows = number(&v[1], 1, 100.min(img.height() as usize))? as u32;
    let folder = pick_folder()?;
    let stem = path.file_stem().unwrap_or_default().to_string_lossy();
    for row in 0..rows {
        for col in 0..cols {
            let x = img.width() * col / cols;
            let y = img.height() * row / rows;
            let tile = imageops::crop_imm(
                &img,
                x,
                y,
                img.width() * (col + 1) / cols - x,
                img.height() * (row + 1) / rows - y,
            )
            .to_image();
            write(
                &tile,
                &folder,
                &format!("{stem}-{}-{}", row + 1, col + 1),
                item(&v[2], FORMATS)?,
                prefs,
            )?;
        }
    }
    report(
        tr_util_split_title(lang),
        &tr_util_split_saved_tiles(lang, rows * cols, &folder.display().to_string()),
    )
}
fn compare(prefs: &Value) -> Res<()> {
    let lang = ui_lang();
    let filter_str = images_filter(lang);
    let a = load(&pick(&filter_str)?)?;
    let b = load(&pick(&filter_str)?)?;
    if a.dimensions() != b.dimensions() {
        return Err(tr_util_compare_error_same_dimensions(lang).into());
    }
    let mut changes: u32 = 0;
    let diff = RgbaImage::from_fn(a.width(), a.height(), |x, y| {
        let (p, q) = (a[(x, y)], b[(x, y)]);
        if p != q {
            changes = changes.saturating_add(1);
        }
        let d = p[3].abs_diff(q[3]);
        image::Rgba([
            p[0].abs_diff(q[0]).max(d),
            p[1].abs_diff(q[1]).max(d),
            p[2].abs_diff(q[2]).max(d),
            255,
        ])
    });
    show_image_result(
        tr_util_compare_title(lang),
        &tr_util_compare_pixels_differ(lang, changes),
        &diff,
        prefs,
    )
}
pub(super) fn run(cmd: &str, prefs: &Value) -> Res<()> {
    let lang = ui_lang();
    match cmd {
        "analyze" => appearance::analyze(&load(&pick(&images_filter(lang))?)?),
        "combine" | "contact-sheet" => {
            let files = pick_many(&images_filter(lang))?;
            let img = join(&files, cmd == "contact-sheet")?;
            show_image_result(
                tr_util_combine_combined_title(lang),
                &tr_util_combine_dimensions_px(
                    lang,
                    &img.height().to_string(),
                    &img.width().to_string(),
                ),
                &img,
                prefs,
            )
        }
        "compare" => compare(prefs),
        "split" => split(prefs),
        _ => batch(cmd, prefs),
    }
}
