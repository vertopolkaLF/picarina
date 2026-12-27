use super::*;
use std::process::Command;

const COPY: [&str; 7] = [
    "Image",
    "None",
    "File",
    "File path",
    "Folder path",
    "OCR text",
    "QR contents",
];
const ACTIONS: [&str; 10] = [
    "",
    "capture-edit",
    "capture-pin",
    "ocr",
    "qr",
    "color",
    "quick",
    "capture-save",
    "text-color",
    "annotate",
];

pub(super) fn profile(prefs: &Value, id: u32) -> Res<Value> {
    prefs["Flows"]
        .as_array()
        .into_iter()
        .flatten()
        .find(|f| f["Id"] == id)
        .cloned()
        .ok_or(loc::tr_tools_removed(crate::ui_lang()).into())
}
// One-shot choices share the stable bit layout of src/shot_menu.blood.
pub(super) fn choice(id: u32, prefs: &Value, source: &Value) -> Res<Value> {
    let mut f = match id {
        6 => json!({"Clipboard":"Image"}),
        7 => json!({"Editor":true,"Clipboard":"Image"}),
        8 => json!({"Save":true}),
        9 => json!({"SaveAs":true}),
        10 => json!({"Pin":true,"Notify":false}),
        11 => json!({"Print":true,"Notify":false}),
        12 => json!({"Clipboard":"OCR text"}),
        13 => json!({"Clipboard":"QR contents"}),
        1 => {
            let mut f = profile(prefs, 0)?;
            f["Editor"] = json!(true);
            f
        }
        1000..=61000 => profile(prefs, id - 1000)?,
        65536..=131071 => {
            let mut f = source.clone();
            let copy = COPY
                .get(((id >> 11) & 7) as usize)
                .ok_or(loc::tr_tools_bad_clipboard(crate::ui_lang()))?;
            let file = (id >> 14) & 3;
            if file > 2 {
                return Err(loc::tr_tools_save_mode(crate::ui_lang()).into());
            }
            f["Clipboard"] = json!(copy);
            f["Save"] = json!(file == 1);
            f["SaveAs"] = json!(file == 2);
            for (bit, key) in [
                "Editor",
                "Thumbnail",
                "Pin",
                "Print",
                "History",
                "Reveal",
                "Analyze",
                "Notify",
                "ShowText",
                "ShowQR",
                "RunApp",
            ]
            .iter()
            .enumerate()
            {
                f[*key] =
                    json!(id & (1 << bit) != 0 && (*key != "RunApp" || source["RunApp"] == true));
            }
            f
        }
        _ => return Err(loc::tr_tools_action(crate::ui_lang()).into()),
    };
    f["Quick"] = json!(false);
    if f["Clipboard"].is_null() {
        f["Clipboard"] = json!("None")
    }
    if f["Notify"].is_null() {
        f["Notify"] = json!(true)
    }
    Ok(f)
}
fn fit(img: &RgbaImage, edge: u32) -> RgbaImage {
    let (w, h) = img.dimensions();
    if w.max(h) <= edge {
        return img.clone();
    }
    let (a, b) = if w >= h {
        (
            edge,
            ((h as u64 * edge as u64 + w as u64 / 2) / w as u64).max(1) as u32,
        )
    } else {
        (
            ((w as u64 * edge as u64 + h as u64 / 2) / h as u64).max(1) as u32,
            edge,
        )
    };
    image::imageops::thumbnail(img, a, b)
}
fn card(img: &RgbaImage, mut request: Value) -> Res<u32> {
    let thumb = fit(img, 96);
    request["kind"] = json!("card");
    request["w"] = json!(img.width());
    request["h"] = json!(img.height());
    Ok(dialog(request, Some(&thumb))?.0)
}
fn reveal(file: &Path) -> Res<()> {
    show_file(file, true)
}
pub(super) fn show_file(file: &Path, select: bool) -> Res<()> {
    let dir = std::env::var_os("WINDIR").ok_or(loc::tr_tools_windir(crate::ui_lang()))?;
    Command::new(PathBuf::from(dir).join("explorer.exe"))
        .args(select.then_some("/select,"))
        .arg(file)
        .spawn()
        .map(|_| ())
        .map_err(|e| e.to_string())
}
fn run_external(flow: &Value, file: &Path) -> Res<()> {
    let path = Path::new(flow["ExternalApp"].as_str().unwrap_or(""));
    if !path.is_absolute()
        || !path.is_file()
        || !path
            .extension()
            .is_some_and(|ext| ext.eq_ignore_ascii_case("exe"))
    {
        return Err(loc::tr_tools_program(crate::ui_lang()).into());
    }
    let arg = flow["ExternalArgs"]
        .as_str()
        .unwrap_or("\"{file}\"")
        .replace("{file}", &file.to_string_lossy())
        .replace("{folder}", &file.parent().unwrap().to_string_lossy());
    Command::new(path)
        .current_dir(path.parent().unwrap())
        .raw_arg(arg)
        .spawn()
        .map(|_| ())
        .map_err(|e| e.to_string())
}
pub(super) fn workflow(
    mut frame: Frame,
    command: &str,
    prefs: &Value,
    selected: Option<Value>,
) -> Res<()> {
    let cmd = if frame.action == 0 {
        command
    } else {
        ACTIONS
            .get(frame.action as usize)
            .ok_or(loc::tr_tools_bad_mode(crate::ui_lang()))?
    };
    // The sample is input to the picker, never a screenshot for the result card.
    if matches!(cmd, "color" | "text-color") {
        let value = appearance::color(
            &frame.img,
            prefs["ColorFormat"].as_str().unwrap_or("HEX"),
            cmd == "text-color",
        );
        return copy_text(&value);
    }
    let mut flow = selected.unwrap_or_else(|| prefs["Flows"][0].clone());
    let mut direct = None;
    let mut layered_project = None;
    let pos = Some((frame.x, frame.y));
    match cmd {
        "capture-pin" => return recognition::pin(&frame.img, pos, prefs),
        "ruler" | "editor" => return editor::edit(frame.img, None, cmd, prefs).map(|_| ()),
        "capture-save" => flow = choice(8, prefs, &flow)?,
        "qr" | "ocr" => {
            let mut s = recognition::qr(&frame.img)?;
            if cmd == "ocr" && s.is_empty() {
                if prefs["ReviewOcr"] == true {
                    return recognition::review(&frame.img, prefs);
                }
                s = recognition::ocr(&frame.img, prefs)?;
            }
            if s.trim().is_empty() {
                return Err(loc::tr_tools_no_text(crate::ui_lang()).into());
            }
            direct = Some(s);
            flow = json!({"Notify":true,"Clipboard":"Text"});
        }
        _ => {
            if cmd == "quick" || flow["Quick"] == true {
                let id = card(
                    &frame.img,
                    json!({"title":"After capture","verb":"","ask":true,"profile":flow["Id"].as_u64().unwrap_or(0)}),
                )?;
                match id {
                    5 => return Ok(()),
                    17 => (),
                    _ => flow = choice(id, prefs, &flow)?,
                }
            }
            if flow["Beautify"] == true
                || flow["ApplyWatermark"] == true
                || flow["Effect"]
                    .as_str()
                    .is_some_and(|s| !s.is_empty() && s != "Original")
                || flow["Recipe"].as_str().is_some_and(|s| !s.is_empty())
            {
                appearance::prepare(&mut frame.img, &flow, prefs)?;
            }
            if flow["Editor"] == true
                || matches!(cmd, "capture-edit" | "annotate" | "scroll" | "scroll-up")
            {
                let Some((img, project)) =
                    editor::edit_capture(frame.img, cmd, prefs, flow["History"] == true)?
                else {
                    return Ok(());
                };
                layered_project = project;
                frame.img = img;
            }
        }
    }
    let mut output = prefs.clone();
    for key in ["Folder", "Pattern", "Format"] {
        if flow[key].as_str().is_some_and(|s| !s.trim().is_empty()) {
            output[key] = flow[key].clone()
        }
    }
    let img = &frame.img;
    let copy = flow["Clipboard"].as_str().unwrap_or("None");
    // Encoding a full-size screenshot dominates CPU time. Share exactly one
    // lossless stream between autosave, clipboard retries and history.
    let png = if copy == "Image" || (flow["History"] == true && layered_project.is_none()) {
        Some(
            crate::encode_png(img.width(), img.height(), img)
                .ok_or(loc::tr_tools_encode(crate::ui_lang()))?,
        )
    } else {
        None
    };
    let file = if flow["SaveAs"] == true {
        Some(save_as(img, &output)?)
    } else if flow["Save"] == true
        || flow["Reveal"] == true
        || flow["RunApp"] == true
        || matches!(copy, "File" | "File path" | "Folder path")
    {
        let ext = output["Format"].as_str().unwrap_or("png");
        Some(match png.as_deref() {
            Some(data) if ext.eq_ignore_ascii_case("png") => save_encoded(img, &output, ext, data)?,
            _ => save(img, &output)?,
        })
    } else {
        None
    };
    let mut text = direct;
    let mut qr = None;
    if copy == "QR contents" || flow["ShowQR"] == true {
        qr = Some(recognition::qr(img)?)
    }
    if copy == "QR contents" {
        text = qr.clone()
    }
    if copy == "OCR text" {
        text = Some(recognition::ocr(img, prefs)?)
    }
    let missing = text.as_ref().is_some_and(|v| v.trim().is_empty());
    let publish = |data: Option<&[u8]>| -> Res<()> {
        match copy {
            "Image" => copy_png(img, data.ok_or(loc::tr_tools_png(crate::ui_lang()))?),
            "File" => copy_files(std::slice::from_ref(file.as_ref().unwrap())),
            "File path" => copy_text(&file.as_ref().unwrap().to_string_lossy()),
            "Folder path" => copy_text(
                &file
                    .as_ref()
                    .unwrap()
                    .parent()
                    .ok_or(loc::tr_tools_no_folder(crate::ui_lang()))?
                    .to_string_lossy(),
            ),
            _ => {
                if let Some(v) = text.as_deref().filter(|_| !missing) {
                    copy_text(v)
                } else {
                    Ok(())
                }
            }
        }
    };
    let mut error = publish(png.as_deref()).err();
    if flow["Thumbnail"] == true {
        let thumb = fit(
            img,
            flow["ThumbnailSize"].as_u64().unwrap_or(320).clamp(1, 8192) as u32,
        );
        let dir = file
            .as_deref()
            .and_then(Path::parent)
            .unwrap_or_else(|| Path::new(output["Folder"].as_str().unwrap_or("")));
        let stem = file
            .as_deref()
            .and_then(Path::file_stem)
            .and_then(|n| n.to_str())
            .map(String::from)
            .unwrap_or_else(|| storage::name(img, &output));
        unique(
            dir,
            &format!("{stem}-thumb"),
            "png",
            &crate::encode_png(thumb.width(), thumb.height(), &thumb)
                .ok_or(loc::tr_tools_thumb(crate::ui_lang()))?,
        )?;
    }
    if let Some(project) = layered_project {
        storage::protect_project(project, prefs)?;
    } else if flow["History"] == true {
        history(
            png.as_deref().ok_or(loc::tr_tools_png(crate::ui_lang()))?,
            prefs,
        )?
    }
    // Keep the compressed data only if a retry actually needs it.
    let mut retry = png.filter(|_| error.is_some());
    if flow["Print"] == true {
        print_image(img)?
    }
    if let Some(path) = &file {
        if flow["Reveal"] == true {
            reveal(path)?
        }
        if flow["RunApp"] == true {
            run_external(&flow, path)?
        }
    }
    if flow["Analyze"] == true {
        appearance::analyze(img)?
    }
    if flow["ShowText"] == true {
        recognition::review(img, prefs)?
    }
    if flow["ShowQR"] == true {
        report(
            loc::tr_tools_qr(crate::ui_lang()),
            qr.as_deref()
                .filter(|v| !v.is_empty())
                .unwrap_or(loc::tr_tools_no_qr(crate::ui_lang())),
        )?
    }
    let mut result = || -> Res<u32> {
        if flow["Notify"] != true && error.is_none() && !missing {
            return Ok(5);
        }
        loop {
            let title = if error.is_some() {
                "Could not copy"
            } else if missing {
                "Nothing recognized. Clipboard unchanged."
            } else if let Some(path) = &file {
                path.file_name()
                    .and_then(|s| s.to_str())
                    .unwrap_or("Screenshot")
            } else if copy != "None" {
                "Screenshot copied"
            } else {
                "Capture complete"
            };
            let verb = if error.is_some() {
                "Failed"
            } else if missing {
                "No result"
            } else if copy != "None" {
                "Copied"
            } else if file.is_some() {
                "Saved"
            } else {
                "Done"
            };
            let response = card(
                img,
                json!({"title":title,"verb":verb,"folder":file.is_some(),"text":text.is_some()&&!missing,"retry":error.is_some(),"missing":missing}),
            )?;
            if response != 14 || error.is_none() {
                return Ok(response);
            }
            error = publish(retry.as_deref()).err();
            if error.is_none() {
                retry = None;
            }
        }
    };
    if flow["Pin"] == true {
        return std::thread::scope(|scope| {
            let pin = scope.spawn(|| recognition::pin(img, pos, prefs));
            // The result card must remain usable while the pin stays open.
            let id = result()?;
            if id != 5 {
                let other = Frame {
                    img: img.clone(),
                    x: frame.x,
                    y: frame.y,
                    action: 0,
                };
                handle_result(id, other, prefs, file.as_deref(), text.as_deref())?;
            }
            pin.join()
                .map_err(|_| loc::tr_tools_pin_failed(crate::ui_lang()))?
        });
    }
    let id = result()?;
    handle_result(id, frame, prefs, file.as_deref(), text.as_deref())
}

fn handle_result(
    id: u32,
    mut frame: Frame,
    prefs: &Value,
    file: Option<&Path>,
    text: Option<&str>,
) -> Res<()> {
    match id {
        5 => Ok(()),
        15 => {
            if let Some(path) = file {
                reveal(path)
            } else {
                Ok(())
            }
        }
        16 => report(loc::tr_tools_copied(crate::ui_lang()), text.unwrap_or("")),
        _ => {
            frame.action = 0;
            let cmd = match id {
                1 => "editor",
                2 => "capture-pin",
                3 => "capture-save",
                _ => "area",
            };
            let selected = if id > 3 {
                Some(choice(id, prefs, &prefs["Flows"][0])?)
            } else {
                None
            };
            workflow(frame, cmd, prefs, selected)
        }
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn card_choices_do_not_repeat_save_or_raise_permissions() {
        let p = json!({"Flows":[{"Id":0,"Save":true,"Quick":true,"RunApp":false}]});
        let f = choice(6, &p, &p["Flows"][0]).unwrap();
        assert_ne!(f["Save"], true);
        assert_eq!(f["Clipboard"], "Image");
        let f = choice(65536 + 1024, &p, &p["Flows"][0]).unwrap();
        assert_eq!(f["RunApp"], false);
        assert!(choice(65536 + 7 * 2048, &p, &p["Flows"][0]).is_err());
        assert!(choice(1045, &p, &p["Flows"][0]).is_err());
    }
}
