use super::*;
use common::*;
use std::{fs, io::Read};
mod common;
mod images;
mod system;
const ALL: &str = "All files|*.*";
fn ask(title: &str, fields: Vec<Value>, action: &str) -> Res<Value> {
    let (c, v) = dialog(
        form_model(
            title,
            "",
            fields.clone(),
            &["Cancel", action],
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
fn number(v: &Value, min: usize, max: usize) -> Res<usize> {
    v.as_str()
        .and_then(|s| s.parse::<usize>().ok())
        .filter(|n| (min..=max).contains(n))
        .ok_or_else(|| format!("Enter a value between {min} and {max}."))
}
fn item<'a>(v: &Value, list: &[&'a str]) -> Res<&'a str> {
    Ok(list[number(v, 0, list.len() - 1)?])
}
fn output(title: &str, text: &str) -> Res<()> {
    let preview = text.chars().take(64000).collect::<String>();
    let (c, _) = dialog(
        json!({"title":title,"body":preview,"width":780,"height":580,"buttons":["Close","Save as","Copy"]}),
        None,
    )?;
    match c {
        11 => {
            let path = choose_save("Text|*.txt", "Report.txt")?;
            fs::write(path, text).map_err(|e| e.to_string())
        }
        12 => copy_text(text),
        _ => Ok(()),
    }
}
fn make_qr(text: &str, level: u32, size: u32) -> Res<RgbaImage> {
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
        return Err("Enter text that fits in a QR code.".into());
    }
    let n = n as u32;
    let side = (n + 8) * size;
    crate::rgba_len(side, side).ok_or("Choose a smaller module size.")?;
    Ok(RgbaImage::from_fn(side, side, |x, y| {
        let (x, y) = (x / size, y / size);
        let dark =
            x >= 4 && y >= 4 && x < n + 4 && y < n + 4 && bits[((y - 4) * n + x - 4) as usize] != 0;
        let c = if dark { 0 } else { 255 };
        image::Rgba([c, c, c, 255])
    }))
}
fn palette() -> Res<()> {
    let formats = ["HEX", "HEXA", "RGB", "RGBA", "HSL", "OKLCH"];
    let v = ask(
        "Color picker",
        vec![
            entry("Foreground", "#1A1D25"),
            entry("Background", "#FFFFFF"),
            choose("Copy as", &formats, 0),
        ],
        "Preview",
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
    let (c, _) = dialog(
        json!({"title":"Color picker","height":310,"body":format!("Contrast   {ratio:.2} : 1"),"fields":[{"kind":"sample","min":rgb(bg),"max":rgb(fg),"label":value}],"buttons":["Close","Copy color"]}),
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
    let files = pick_many(ALL)?;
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
    output("File hashes", &s)
}
fn index() -> Res<()> {
    use std::{fmt::Write, os::windows::fs::MetadataExt};
    let root = pick_folder()?;
    let mut pending = vec![root.clone()];
    let mut count = 0;
    let mut size = 0;
    let mut s = String::new();
    while let Some(dir) = pending.pop() {
        for f in fs::read_dir(dir).into_iter().flatten().flatten() {
            let Ok(meta) = f.metadata() else { continue };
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
                    return Err("Select a smaller directory.".into());
                }
            }
        }
    }
    output(
        "Folder index",
        &format!("{count} files   {size} bytes\n\n{s}"),
    )
}
pub(super) fn run(cmd: &str, prefs: &Value, fg: isize) -> Res<()> {
    match cmd {
        "combine" | "contact-sheet" | "compare" | "split" | "batch" | "thumbnails"
        | "watermark" | "icon" | "remove-meta" | "batch-effects" | "analyze" => {
            images::run(cmd, prefs)
        }
        "qr-make" => {
            let v = ask(
                "Create QR code",
                vec![
                    entry("Text", ""),
                    choose(
                        "Error correction",
                        &["Low", "Medium", "Quartile", "High"],
                        1,
                    ),
                    number_field("Module size", 10, 1..=32, 1, " px"),
                ],
                "Create",
            )?;
            let img = make_qr(
                v[0].as_str().unwrap_or(""),
                number(&v[1], 0, 3)? as u32,
                number(&v[2], 1, 32)? as u32,
            )?;
            show_image_result("QR code", "", &img, prefs)
        }
        "palette" => palette(),
        "hash" => hashes(),
        "index" => index(),
        "clipboard-view" => {
            if let Ok(text) = platform::clipboard_text() {
                output("Clipboard text", &text)
            } else {
                show_image_result("Clipboard image", "", &clipboard_image()?, prefs)
            }
        }
        "metadata" | "inspect" | "borderless" | "network" | "watch" | "monitor-test" => {
            system::run(cmd, prefs, fg)
        }
        "highlighter" => media::record::toggle_pointer(prefs),
        _ => Err("Unknown utility".into()),
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn generated_qr_decodes_with_quiet_zone() {
        let code = make_qr("Picarina QR", 1, 6).unwrap();
        assert_eq!(recognition::qr(&code).unwrap(), "Picarina QR");
        assert_eq!(code[(0, 0)][0], 255);
    }
}
