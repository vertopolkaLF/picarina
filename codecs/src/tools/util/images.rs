use super::*;
use image::imageops;
fn write(img: &RgbaImage, dir: &Path, stem: &str, ext: &str, prefs: &Value) -> Res<PathBuf> {
    let bytes = storage::encode(img, ext, prefs["Quality"].as_i64().unwrap_or(92) as i32)?;
    unique(dir, stem, ext, &bytes)
}
fn select_format(prefs: &Value) -> Value {
    choose(
        "Format",
        FORMATS,
        FORMATS
            .iter()
            .position(|s| prefs["Format"] == *s)
            .unwrap_or(0),
    )
}
fn batch(cmd: &str, prefs: &Value) -> Res<()> {
    let files = pick_many(IMAGES)?;
    let mut fields = vec![select_format(prefs)];
    let recipes: Vec<_> = std::iter::once("Single effect")
        .chain(
            prefs["Recipes"]
                .as_array()
                .into_iter()
                .flatten()
                .filter_map(|r| r["Name"].as_str()),
        )
        .collect();
    let title = match cmd {
        "batch-effects" => {
            fields.extend([
                choose("Preset", &recipes, 0),
                choose("Effect", FILTER_NAMES, 1),
                number_field("Strength", 20, -100..=100, 1, ""),
            ]);
            "Batch effects"
        }
        "watermark" => {
            fields.extend([
                entry("Watermark", ""),
                number_field("Opacity", 80, 0..=100, 1, "%"),
                number_field("Font size", 22, 1..=512, 1, " px"),
            ]);
            "Watermark images"
        }
        "icon" => {
            fields.clear();
            "Create Windows icons"
        }
        "remove-meta" => "Remove metadata",
        "thumbnails" => {
            fields.push(number_field("Longest side", 320, 1..=16384, 1, " px"));
            "Make thumbnails"
        }
        _ => {
            fields.extend([
                number_field("Maximum width", 1920, 1..=65535, 1, " px"),
                number_field("Maximum height", 1080, 1..=65535, 1, " px"),
                json!({"kind":"switch","label":"Keep aspect ratio","value":"true"}),
            ]);
            "Resize and convert"
        }
    };
    let v = if fields.is_empty() {
        Value::Null
    } else {
        ask(title, fields, "Choose destination")?
    };
    let ext = if cmd == "icon" {
        "ico"
    } else {
        item(&v[0], FORMATS)?
    };
    let dir = pick_folder()?;
    let mut errors = vec![];
    let mut saved = 0;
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
                        .ok_or("Invalid target size")?;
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
                    let i = number(&v[1], 0, recipes.len() - 1)?;
                    if i == 0 {
                        filter(
                            &mut img,
                            item(&v[2], FILTER_NAMES)?,
                            v[3].as_str()
                                .unwrap_or("")
                                .parse()
                                .map_err(|_| "Invalid strength")?,
                        )?
                    } else {
                        appearance::prepare(&mut img, &json!({"Recipe":recipes[i]}), prefs)?
                    }
                }
                _ => (),
            }
            let stem = path.file_stem().unwrap_or_default().to_string_lossy();
            write(&img, &dir, &stem, ext, prefs)?;
            Ok(())
        };
        match process() {
            Ok(()) => saved += 1,
            Err(e) => errors.push(format!("{}   {e}", path.display())),
        }
    }
    output(
        title,
        &format!(
            "Saved {saved} files in {}\n{}",
            dir.display(),
            errors.join("\n")
        ),
    )
}
fn join(paths: &[PathBuf], sheet: bool) -> Res<RgbaImage> {
    if paths.is_empty() || paths.len() > 4096 {
        return Err("Choose up to 4096 images.".into());
    }
    let (cols, gap, edge, vertical, labels) = if sheet {
        let v = ask(
            "Contact sheet",
            vec![
                number_field("Columns", 4, 1..=60, 1, ""),
                number_field("Tile size", 280, 32..=2048, 1, " px"),
                number_field("Gap", 12, 0..=512, 1, " px"),
                json!({"kind":"switch","label":"File names","value":"true"}),
            ],
            "Create",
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
            "Combine images",
            vec![
                choose("Direction", &["Vertical", "Horizontal"], 0),
                number_field("Gap", 0, 0..=1024, 1, " px"),
            ],
            "Combine",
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
        return Err("Choose fewer or smaller images.".into());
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
    let path = pick(IMAGES)?;
    let img = load(&path)?;
    let v = ask(
        "Split image",
        vec![
            number_field("Columns", 2, 1..=img.width().min(100) as i32, 1, ""),
            number_field("Rows", 2, 1..=img.height().min(100) as i32, 1, ""),
            select_format(prefs),
        ],
        "Choose destination",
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
        "Split image",
        &format!("Saved {} tiles in {}", rows * cols, folder.display()),
    )
}
fn compare(prefs: &Value) -> Res<()> {
    let a = load(&pick(IMAGES)?)?;
    let b = load(&pick(IMAGES)?)?;
    if a.dimensions() != b.dimensions() {
        return Err("Choose two images with the same dimensions.".into());
    }
    let mut changes = 0;
    let diff = RgbaImage::from_fn(a.width(), a.height(), |x, y| {
        let (p, q) = (a[(x, y)], b[(x, y)]);
        if p != q {
            changes += 1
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
        "Compare images",
        &format!("{changes} pixels differ"),
        &diff,
        prefs,
    )
}
pub(super) fn run(cmd: &str, prefs: &Value) -> Res<()> {
    match cmd {
        "analyze" => appearance::analyze(&load(&pick(IMAGES)?)?),
        "combine" | "contact-sheet" => {
            let files = pick_many(IMAGES)?;
            let img = join(&files, cmd == "contact-sheet")?;
            show_image_result(
                "Combined image",
                &format!("{} x {} px", img.width(), img.height()),
                &img,
                prefs,
            )
        }
        "compare" => compare(prefs),
        "split" => split(prefs),
        _ => batch(cmd, prefs),
    }
}
