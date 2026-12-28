use super::*;
use common::*;
use std::{fs, io::Read};
mod common;
mod images;
mod system;
fn ask(title: &str, fields: Vec<Value>, action: &str) -> Res<Value> {
    let lang = ui_lang();
    let (c, v) = dialog(
        form_model(
            title,
            "",
            fields.clone(),
            &[tr_util_action_cancel(lang), action],
            590,
            (190 + fields.len() as u32 * 54).min(765),
            None,
            0,
            false,
        ),
        None,
    )?;
    if c == 11 {
        Ok(v)
    } else {
        Err(String::new())
    }
}
fn entry(name: &str, val: impl ToString) -> Value {
    json!({"kind":"input","label":name,"value":val.to_string()})
}
fn choose(name: &str, items: &[&str], i: usize) -> Value {
    json!({"kind":"choice","label":name,"choices":items,"value":i.to_string()})
}
fn number_lang(v: &Value, min: usize, max: usize, lang: UiLang) -> Res<usize> {
    v.as_str()
        .and_then(|s| s.parse::<usize>().ok())
        .filter(|n| (min..=max).contains(n))
        .ok_or_else(|| tr_util_error_enter_value_between(lang, &max.to_string(), &min.to_string()))
}
fn number(v: &Value, min: usize, max: usize) -> Res<usize> {
    number_lang(v, min, max, ui_lang())
}
fn item<'a>(v: &Value, list: &[&'a str]) -> Res<&'a str> {
    Ok(list[number(v, 0, list.len() - 1)?])
}
fn output(title: &str, text: &str) -> Res<()> {
    let lang = ui_lang();
    let preview = text.chars().take(64000).collect::<String>();
    let (c, _) = dialog(
        json!({
            "title": title,
            "body": preview,
            "width": 780,
            "height": 580,
            "buttons": [
                tr_util_action_close(lang),
                tr_util_action_save_as(lang),
                tr_util_action_copy(lang)
            ]
        }),
        None,
    )?;
    match c {
        11 => {
            let filter = format!("{}|*.txt", tr_util_filter_text(lang));
            let path = choose_save(&filter, "Report.txt")?;
            fs::write(path, text).map_err(|e| e.to_string())
        }
        12 => copy_text(text),
        _ => Ok(()),
    }
}
fn make_qr(text: &str, level: u32, size: u32) -> Res<RgbaImage> {
    let lang = ui_lang();
    if text.is_empty() {
        return Err(tr_util_qr_error_empty(lang).into());
    }
    let mut bits = vec![0; 177 * 177];
    let n = unsafe {
        crate::qr::pp_qr_make(
            text.as_ptr(),
            text.len(),
            level,
            bits.as_mut_ptr(),
            bits.len(),
        )
    };
    if n < 1 {
        return Err(tr_util_qr_error_text_fits(lang).into());
    }
    let n = n as u32;
    let side = (n + 8) * size;
    crate::rgba_len(side, side).ok_or_else(|| tr_util_qr_error_smaller_module(lang).to_string())?;
    Ok(RgbaImage::from_fn(side, side, |x, y| {
        let (x, y) = (x / size, y / size);
        let dark =
            x >= 4 && y >= 4 && x < n + 4 && y < n + 4 && bits[((y - 4) * n + x - 4) as usize] != 0;
        let c = if dark { 0 } else { 255 };
        image::Rgba([c, c, c, 255])
    }))
}
fn palette() -> Res<()> {
    let lang = ui_lang();
    let formats = ["HEX", "HEXA", "RGB", "RGBA", "HSL", "OKLCH"];
    let v = ask(
        tr_util_palette_title(lang),
        vec![
            entry(tr_util_palette_foreground(lang), "#1A1D25"),
            entry(tr_util_palette_background(lang), "#FFFFFF"),
            choose(tr_util_palette_copy_as(lang), &formats, 0),
        ],
        tr_util_action_preview(lang),
    )?;
    let parse = |i: usize| appearance::parse_color(v[i].as_str().unwrap_or(""));
    let (fg, bg) = (parse(0)?, parse(1)?);
    let rgb = |c: [u8; 4]| u32::from_be_bytes([0, c[0], c[1], c[2]]);
    let light = |c: [u8; 4]| -> f64 {
        let [r, g, b, _] = c.map(|n| {
            let x = n as f64 / 255.;
            if x <= 0.04045 {
                x / 12.92
            } else {
                ((x + 0.055) / 1.055).powf(2.4)
            }
        });
        0.2126 * r + 0.7152 * g + 0.0722 * b
    };
    let (a, b) = (light(fg), light(bg));
    let ratio = (a.max(b) + 0.05) / (a.min(b) + 0.05);
    let value = appearance::color(
        &RgbaImage::from_pixel(1, 1, image::Rgba(fg)),
        item(&v[2], &formats)?,
        false,
    );
    let ratio_str = format!("{ratio:.2}");
    let (c, _) = dialog(
        json!({
            "title": tr_util_palette_title(lang),
            "height": 310,
            "body": tr_util_palette_contrast_ratio(lang, &ratio_str),
            "fields": [{"kind":"sample","min":rgb(bg),"max":rgb(fg),"label":value}],
            "buttons": [tr_util_action_close(lang), tr_util_action_copy_color(lang)]
        }),
        None,
    )?;
    if c == 11 {
        copy_text(&value)?
    }
    Ok(())
}
fn hashes() -> Res<()> {
    use sha2::{Digest, Sha256, Sha512};
    use std::fmt::Write;
    let lang = ui_lang();
    let files = pick_many(&all_files_filter(lang))?;
    let mut s = String::new();
    let mut buf = [0u8; 65536];
    for path in files {
        let mut f = fs::File::open(&path).map_err(|e| e.to_string())?;
        let (mut sha, mut wide) = (Sha256::new(), Sha512::new());
        loop {
            let n = f.read(&mut buf).map_err(|e| e.to_string())?;
            if n == 0 {
                break;
            }
            sha.update(&buf[..n]);
            wide.update(&buf[..n]);
        }
        writeln!(
            s,
            "{}\nSHA-256   {:x}\nSHA-512   {:x}\n",
            path.display(),
            sha.finalize(),
            wide.finalize()
        )
        .unwrap();
    }
    output(tr_util_hash_title(lang), &s)
}
fn format_index_summary(lang: UiLang, count: usize, size: u64) -> String {
    let files = tr_util_index_files(lang, u32::try_from(count).unwrap_or(u32::MAX));
    let bytes = match u32::try_from(size) {
        Ok(n) => tr_util_index_bytes(lang, n),
        Err(_) => tr_util_index_bytes_large(lang, &size.to_string()),
    };
    format!("{files}   {bytes}")
}
fn index() -> Res<()> {
    use std::{fmt::Write, os::windows::fs::MetadataExt};
    let lang = ui_lang();
    let root = pick_folder()?;
    let mut pending = vec![root.clone()];
    let mut count = 0usize;
    let mut size = 0u64;
    let mut s = String::new();
    while let Some(dir) = pending.pop() {
        let error = |e: std::io::Error| format!("{}   {e}", dir.display());
        for entry in fs::read_dir(&dir).map_err(error)? {
            let f = entry.map_err(error)?;
            let meta = f.metadata().map_err(|e| format!("{}   {e}", f.path().display()))?;
            if meta.file_attributes() & 0x400 != 0 {
                continue;
            }
            if meta.is_dir() {
                pending.push(f.path())
            } else {
                count += 1;
                size += meta.len();
                writeln!(
                    s,
                    "{}\t{}",
                    meta.len(),
                    f.path().strip_prefix(&root).unwrap_or(&f.path()).display()
                )
                .unwrap();
                if s.len() > 64 * 1024 * 1024 {
                    return Err(tr_util_index_error_smaller_dir(lang).into());
                }
            }
        }
    }
    output(
        tr_util_index_title(lang),
        &format!("{}\n\n{s}", format_index_summary(lang, count, size)),
    )
}
pub(super) fn run(cmd: &str, prefs: &Value, fg: isize) -> Res<()> {
    let lang = ui_lang();
    match cmd {
        "combine" | "contact-sheet" | "compare" | "split" | "batch" | "thumbnails"
        | "watermark" | "icon" | "remove-meta" | "batch-effects" | "analyze" => {
            images::run(cmd, prefs)
        }
        "qr-make" => {
            let v = ask(
                tr_util_qr_create_title(lang),
                vec![
                    entry(tr_util_qr_text(lang), ""),
                    choose(
                        tr_util_qr_error_correction(lang),
                        &[
                            tr_util_qr_ec_low(lang),
                            tr_util_qr_ec_medium(lang),
                            tr_util_qr_ec_quartile(lang),
                            tr_util_qr_ec_high(lang),
                        ],
                        1,
                    ),
                    number_field(
                        tr_util_qr_module_size(lang),
                        10,
                        1..=32,
                        1,
                        loc::tr_settings_common_unit_px(lang),
                    ),
                ],
                tr_util_action_create(lang),
            )?;
            let img = make_qr(
                v[0].as_str().unwrap_or(""),
                number(&v[1], 0, 3)? as u32,
                number(&v[2], 1, 32)? as u32,
            )?;
            show_image_result(tr_util_qr_result_title(lang), "", &img, prefs)
        }
        "palette" => palette(),
        "hash" => hashes(),
        "index" => index(),
        "clipboard-view" => {
            if let Some(text) = platform::clipboard_text()? {
                output(tr_util_clipboard_text_title(lang), &text)
            } else {
                show_image_result(
                    tr_util_clipboard_image_title(lang),
                    "",
                    &clipboard_image()?,
                    prefs,
                )
            }
        }
        "metadata" | "inspect" | "borderless" | "network" | "watch" | "monitor-test" => {
            system::run(cmd, prefs, fg)
        }
        "highlighter" => media::record::toggle_pointer(prefs),
        _ => Err(tr_util_error_unknown_utility(lang).into()),
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn empty_qr_has_a_specific_prompt() {
        assert_eq!(make_qr("", 1, 6).unwrap_err(), tr_util_qr_error_empty(ui_lang()));
    }

    #[test]
    fn generated_qr_decodes_with_quiet_zone() {
        let code = make_qr("Picarina QR", 1, 6).unwrap();
        assert_eq!(recognition::qr(&code).unwrap(), "Picarina QR");
        assert_eq!(code[(0, 0)][0], 255);
    }

    #[test]
    fn util_localization_en_ru_plurals_and_ids() {
        // Distinct argument order checks.
        assert_eq!(
            number_lang(&json!("bad"), 5, 99, UiLang::En).unwrap_err(),
            "Enter a value between 5 and 99."
        );
        assert_eq!(
            number_lang(&json!("bad"), 5, 99, UiLang::Ru).unwrap_err(),
            "Введите значение от 5 до 99."
        );
        assert_eq!(
            tr_util_combine_dimensions_px(UiLang::En, "480", "640"),
            "640 x 480 px"
        );
        assert_eq!(
            tr_util_combine_dimensions_px(UiLang::Ru, "480", "640"),
            "640 x 480 пикс."
        );
        assert_eq!(
            tr_util_network_rates(UiLang::Ru, "Wi-Fi", "12.3", "4.5"),
            "Wi-Fi\nПолучено   12.3 КиБ/с      Отправлено   4.5 КиБ/с"
        );
        assert_eq!(
            tr_util_palette_contrast_ratio(UiLang::Ru, "4.50"),
            "Контраст   4.50 : 1"
        );

        // File filters preserve globs across locales.
        assert_eq!(all_files_filter(UiLang::En), "All files|*.*");
        assert_eq!(all_files_filter(UiLang::Ru), "Все файлы|*.*");
        assert!(images_filter(UiLang::Ru).starts_with("Изображения|*.png;"));
        assert!(images_filter(UiLang::Ru).ends_with("|Все файлы|*.*"));

        // Effect labels preserve canonical FILTER_NAMES order and IDs.
        let en_labels = filter_labels(UiLang::En);
        let ru_labels = filter_labels(UiLang::Ru);
        assert_eq!(en_labels.len(), FILTER_NAMES.len());
        assert_eq!(ru_labels.len(), FILTER_NAMES.len());
        assert_eq!(en_labels[0], "Original");
        assert_eq!(ru_labels[0], "Оригинал");
        assert_eq!(en_labels[1], "Grayscale");
        assert_eq!(ru_labels[1], "Оттенки серого");
        assert_eq!(en_labels[FILTER_NAMES.len() - 1], "Trim borders");
        assert_eq!(ru_labels[FILTER_NAMES.len() - 1], "Обрезать поля");

        // Plural rules across boundary counts in EN and RU.
        let cases = [
            (0u32, "файлов", "байт", "Сохранено 0 файлов", "Сохранено 0 фрагментов", "Отличается 0 пикселей"),
            (1, "файл", "байт", "Сохранён 1 файл", "Сохранён 1 фрагмент", "Отличается 1 пиксель"),
            (2, "файла", "байта", "Сохранено 2 файла", "Сохранено 2 фрагмента", "Отличаются 2 пикселя"),
            (4, "файла", "байта", "Сохранено 4 файла", "Сохранено 4 фрагмента", "Отличаются 4 пикселя"),
            (5, "файлов", "байт", "Сохранено 5 файлов", "Сохранено 5 фрагментов", "Отличается 5 пикселей"),
            (11, "файлов", "байт", "Сохранено 11 файлов", "Сохранено 11 фрагментов", "Отличается 11 пикселей"),
            (12, "файлов", "байт", "Сохранено 12 файлов", "Сохранено 12 фрагментов", "Отличается 12 пикселей"),
            (14, "файлов", "байт", "Сохранено 14 файлов", "Сохранено 14 фрагментов", "Отличается 14 пикселей"),
            (21, "файл", "байт", "Сохранён 21 файл", "Сохранён 21 фрагмент", "Отличается 21 пиксель"),
            (22, "файла", "байта", "Сохранено 22 файла", "Сохранено 22 фрагмента", "Отличаются 22 пикселя"),
            (101, "файл", "байт", "Сохранён 101 файл", "Сохранён 101 фрагмент", "Отличается 101 пиксель"),
            (111, "файлов", "байт", "Сохранено 111 файлов", "Сохранено 111 фрагментов", "Отличается 111 пикселей"),
        ];
        for (n, f_ru, b_ru, saved_ru, tiles_ru, diff_ru) in cases {
            assert_eq!(
                format_index_summary(UiLang::Ru, n as usize, u64::from(n)),
                format!("{n} {f_ru}   {n} {b_ru}")
            );
            assert_eq!(
                tr_util_batch_saved_files(UiLang::Ru, n, "C:\\out"),
                format!("{saved_ru} в C:\\out")
            );
            assert_eq!(
                tr_util_split_saved_tiles(UiLang::Ru, n, "C:\\out"),
                format!("{tiles_ru} в C:\\out")
            );
            assert_eq!(tr_util_compare_pixels_differ(UiLang::Ru, n), diff_ru);

            let f_en = if n == 1 { "file" } else { "files" };
            let b_en = if n == 1 { "byte" } else { "bytes" };
            let t_en = if n == 1 { "tile" } else { "tiles" };
            let p_en = if n == 1 { "pixel differs" } else { "pixels differ" };
            assert_eq!(
                format_index_summary(UiLang::En, n as usize, u64::from(n)),
                format!("{n} {f_en}   {n} {b_en}")
            );
            assert_eq!(
                tr_util_batch_saved_files(UiLang::En, n, "C:\\out"),
                format!("Saved {n} {f_en} in C:\\out")
            );
            assert_eq!(
                tr_util_split_saved_tiles(UiLang::En, n, "C:\\out"),
                format!("Saved {n} {t_en} in C:\\out")
            );
            assert_eq!(tr_util_compare_pixels_differ(UiLang::En, n), format!("{n} {p_en}"));
        }
        // Large u64 byte counts (> u32::MAX) format safely without truncation.
        assert_eq!(
            format_index_summary(UiLang::Ru, 2, 5_000_000_000u64),
            "2 файла   5000000000 байт"
        );
        assert_eq!(
            format_index_summary(UiLang::En, 2, 5_000_000_000u64),
            "2 files   5000000000 bytes"
        );

        // Runtime env language is reflected by crate::ui_lang().
        let active = ui_lang();
        let err = run("no-such-util", &json!({}), 0).unwrap_err();
        assert_eq!(err, tr_util_error_unknown_utility(active));
    }
}
