//! Versioned project records compatible with existing .picarina files and protected history.
use super::*;
use std::io::{Read, Write};
const LIMIT: usize = 192 * 1024 * 1024;
fn length(bytes: &mut &[u8], lang: UiLang) -> Res<usize> {
    let mut n = [0; 4];
    bytes
        .read_exact(&mut n)
        .map_err(|_| tr_editor_error_project_incomplete(lang))?;
    Ok(u32::from_le_bytes(n) as usize)
}
fn take<'a>(bytes: &mut &'a [u8], n: usize, lang: UiLang) -> Res<&'a [u8]> {
    if n > bytes.len() {
        return Err(tr_editor_error_project_truncated(lang).into());
    }
    let (v, rest) = bytes.split_at(n);
    *bytes = rest;
    Ok(v)
}
fn read_asset(bytes: &mut &[u8], budget: &mut usize, lang: UiLang) -> Res<Option<Arc<RgbaImage>>> {
    let n = length(bytes, lang)?;
    if n == 0 {
        return Ok(None);
    }
    let (w, h, raw) = crate::decode(crate::AUTO, take(bytes, n, lang)?)
        .ok_or_else(|| tr_editor_error_project_decode_image(lang))?;
    *budget = budget
        .checked_sub(raw.len())
        .ok_or_else(|| tr_editor_error_project_images_limit(lang))?;
    Ok(Some(Arc::new(
        RgbaImage::from_raw(w, h, raw)
            .ok_or_else(|| tr_editor_error_project_invalid_image_size(lang))?,
    )))
}
#[cfg(test)]
pub(super) fn unpack(bytes: &[u8]) -> Res<Document> {
    unpack_lang(bytes, ui_lang())
}
pub(super) fn unpack_lang(mut bytes: &[u8], lang: UiLang) -> Res<Document> {
    let version = length(&mut bytes, lang)?;
    if !(1..=2).contains(&version) || bytes.len() > LIMIT {
        return Err(tr_editor_error_project_unsupported_format(lang).into());
    }
    let mut n = 0;
    for shift in (0..35).step_by(7) {
        let b = take(&mut bytes, 1, lang)?[0];
        n |= ((b & 127) as usize) << shift;
        if b < 128 {
            break;
        }
    }
    if n > 16 * 1024 * 1024 {
        return Err(tr_editor_error_project_invalid_description(lang).into());
    }
    let mut desc: Value = serde_json::from_slice(take(&mut bytes, n, lang)?)
        .map_err(|_| tr_editor_error_project_invalid_description(lang))?;
    let background = desc["Background"].take();
    let list = desc["Marks"]
        .as_array_mut()
        .ok_or_else(|| tr_editor_error_project_missing_layers(lang))?;
    if list.len() > 4096 || !background.is_object() {
        return Err(tr_editor_error_project_invalid_layer_data(lang).into());
    }
    let mut budget = 512 * 1024 * 1024;
    let src = read_asset(&mut bytes, &mut budget, lang)?
        .ok_or_else(|| tr_editor_error_project_missing_image(lang))?;
    let backdrop = read_asset(&mut bytes, &mut budget, lang)?;
    let mut layers = Vec::new();
    for m in list {
        if !m.is_object()
            || !m["Kind"].as_u64().is_some_and(|k| k < 25)
            || m["Points"].as_array().is_some_and(|v| v.len() % 2 != 0)
        {
            return Err(tr_editor_error_project_invalid_layer(lang).into());
        }
        if !m["Style"].is_object() {
            m["Style"] = json!({})
        }
        for key in [
            "X", "Y", "EndX", "EndY", "Width", "Size", "Radius", "Bend", "Zoom",
        ] {
            if num(m, key, 0.).abs() > 1_000_000. {
                return Err(tr_editor_error_project_invalid_layer_bounds(lang).into());
            }
        }
        layers.push(Layer {
            m: m.take(),
            asset: read_asset(&mut bytes, &mut budget, lang)?,
            mask: if version == 2 {
                read_asset(&mut bytes, &mut budget, lang)?
            } else {
                None
            },
        });
    }
    if !bytes.is_empty() {
        return Err(tr_editor_error_project_trailing_data(lang).into());
    }
    Ok(Document {
        src,
        background,
        backdrop,
        layers,
    })
}
fn asset(dst: &mut Vec<u8>, img: Option<&RgbaImage>, lang: UiLang) -> Res<()> {
    if let Some(img) = img {
        let bytes = crate::encode_png(img.width(), img.height(), img)
            .ok_or_else(|| tr_editor_error_project_encode_image(lang))?;
        if dst.len() + bytes.len() + 4 > LIMIT {
            return Err(tr_editor_error_project_size_limit(lang).into());
        }
        dst.extend((bytes.len() as u32).to_le_bytes());
        dst.extend(bytes)
    } else {
        dst.extend([0; 4]);
    }
    Ok(())
}
pub(super) fn pack(doc: &Document) -> Res<Vec<u8>> {
    pack_lang(doc, ui_lang())
}
pub(super) fn pack_lang(doc: &Document, lang: UiLang) -> Res<Vec<u8>> {
    let mut out = 2u32.to_le_bytes().to_vec();
    let desc = serde_json::to_vec(
        &json!({"Marks":doc.layers.iter().map(|l|&l.m).collect::<Vec<_>>(),"Background":doc.background}),
    )
    .map_err(|e| e.to_string())?;
    let mut n = desc.len();
    if n > 16 * 1024 * 1024 || doc.layers.len() > 4096 {
        return Err(tr_editor_error_project_too_many_layers(lang).into());
    }
    while n >= 128 {
        out.push((n as u8) | 128);
        n >>= 7
    }
    out.push(n as u8);
    out.extend(desc);
    asset(&mut out, Some(&doc.src), lang)?;
    asset(&mut out, doc.backdrop.as_deref(), lang)?;
    for layer in &doc.layers {
        asset(&mut out, layer.asset.as_deref(), lang)?;
        asset(&mut out, layer.mask.as_deref(), lang)?;
    }
    Ok(out)
}
pub(super) fn read(path: &Path, encrypted: bool) -> Res<Document> {
    read_lang(path, encrypted, ui_lang())
}
pub(super) fn read_lang(path: &Path, encrypted: bool, lang: UiLang) -> Res<Document> {
    if std::fs::metadata(path).map_err(|e| e.to_string())?.len() > LIMIT as u64 + 1048576 {
        return Err(tr_editor_error_project_too_large(lang).into());
    }
    let data = std::fs::read(path).map_err(|e| e.to_string())?;
    unpack_lang(
        &if encrypted {
            storage::unprotect_project(data)?
        } else {
            data
        },
        lang,
    )
}
pub(super) fn write(doc: &Document, lang: UiLang) -> Res<()> {
    let path = choose_save(&project_filter(lang), "Image.picarina")?;
    write_to_path(doc, &path, lang)
}
pub(super) fn write_to_path(doc: &Document, path: &Path, lang: UiLang) -> Res<()> {
    let bytes = pack_lang(doc, lang)?;
    let tmp = path.with_file_name(format!(
        ".{}.tmp",
        unsafe { windows::Win32::System::Com::CoCreateGuid() }
            .map_err(|e| e.to_string())?
            .to_u128()
    ));
    let mut file = std::fs::File::create_new(&tmp).map_err(|e| e.to_string())?;
    let done = file.write_all(&bytes).and_then(|_| file.flush());
    drop(file);
    done.and_then(|_| std::fs::rename(&tmp, path)).map_err(|e| {
        let _ = std::fs::remove_file(tmp);
        e.to_string()
    })
}
pub(super) fn entries() -> Vec<PathBuf> {
    let mut entries: Vec<_> = std::fs::read_dir(data_dir().join("History"))
        .into_iter()
        .flatten()
        .flatten()
        .map(|f| f.path())
        .filter(|p| p.extension().is_some_and(|s| s == "pic"))
        .collect();
    entries.sort_by(|a, b| b.cmp(a));
    entries
}
pub(super) fn history_dialog_model(lang: UiLang, labels: &[String], index: usize) -> Value {
    json!({
        "title": tr_editor_open_capture_history(lang),
        "width": 670,
        "height": 481,
        "fields": [
            {"kind": "choice", "label": tr_editor_field_capture(lang), "value": index.to_string(), "choices": labels},
            {"kind": "image", "min": 380, "max": 210, "value": "210"}
        ],
        "buttons": [
            tr_editor_action_close(lang),
            tr_editor_layer_delete(lang),
            tr_editor_bar_pin(lang),
            tr_editor_file_save_as(lang),
            tr_editor_bar_copy(lang),
            tr_editor_action_open(lang),
        ]
    })
}
pub(super) fn browse(prefs: &Value, restore: bool) -> Res<()> {
    let lang = ui_lang();
    loop {
        let files = entries();
        if files.is_empty() {
            return editor_report(
                lang,
                tr_editor_open_capture_history(lang),
                tr_editor_history_empty(lang),
            );
        }
        if restore {
            return run(
                read_lang(&files[0], true, lang)?,
                tr_editor_tab_previous_capture(lang).into(),
                "edit",
                prefs,
            )
            .map(|_| ());
        }
        let labels = files
            .iter()
            .map(|p| {
                p.file_stem()
                    .unwrap()
                    .to_string_lossy()
                    .split('-')
                    .next()
                    .unwrap_or("")
                    .to_owned()
            })
            .map(|s| {
                if s.len() >= 14 && s.is_ascii() {
                    format!(
                        "{}-{}-{}   {}:{}:{}",
                        &s[..4],
                        &s[4..6],
                        &s[6..8],
                        &s[8..10],
                        &s[10..12],
                        &s[12..14]
                    )
                } else {
                    s
                }
            })
            .collect::<Vec<_>>();
        let mut index = 0;
        let mut doc = read_lang(&files[0], true, lang)?;
        let mut preview = image::imageops::thumbnail(&doc.render()?, 380, 210);
        let (code, _) = live(
            history_dialog_model(lang, &labels, 0),
            Some(&preview.clone()),
            |_, v| {
                let next = index_of(&v[0]).min(files.len() - 1);
                if next != index {
                    doc = read_lang(&files[next], true, lang)?;
                    index = next;
                    preview = image::imageops::thumbnail(&doc.render()?, 380, 210);
                }
                Ok(Some((
                    history_dialog_model(lang, &labels, index),
                    Some(preview.clone()),
                )))
            },
        )?;
        match code {
            11 => {
                if confirm(
                    lang,
                    tr_editor_confirm_delete_capture_title(lang),
                    tr_editor_confirm_delete_capture_body(lang),
                    tr_editor_layer_delete(lang),
                )? {
                    std::fs::remove_file(&files[index]).map_err(|e| e.to_string())?
                }
            }
            12 => recognition::pin(&doc.render()?, None, prefs)?,
            13 => {
                save_as(&doc.render()?, prefs)?;
            }
            14 => copy_image(&doc.render()?)?,
            15 => return run(doc, labels[index].clone(), "edit", prefs).map(|_| ()),
            _ => return Ok(()),
        }
    }
}
