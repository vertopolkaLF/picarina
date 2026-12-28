//! Native settings store for the Blood UI. Only patch fields exposed by the
//! capture form. Editor-owned tool layouts, recipes and unknown keys survive.
use serde_json::{json, Value};
use std::{fs, os::windows::ffi::OsStrExt, path::Path};
use windows::Media::Ocr::OcrEngine;

#[link(name = "kernel32")]
extern "system" {
    fn WritePrivateProfileStringW(
        section: *const u16,
        key: *const u16,
        value: *const u16,
        path: *const u16,
    ) -> i32;
}

fn defaults(folder: &str) -> Value {
    let mut data: Value = serde_json::from_str(include_str!("capture_defaults.json")).unwrap();
    data["Folder"] = json!(folder);
    data
}

fn blank() -> Value {
    defaults("")["Flows"][0].take()
}

fn flatten(template: &Value, src: &Value) -> Vec<Value> {
    let mut values = vec![];
    for (key, fallback) in template.as_object().unwrap() {
        if fallback.is_array() {
            continue;
        }
        if fallback.is_object() {
            for mut pair in flatten(fallback, &src[key]) {
                pair["key"] = json!(format!("{}.{}", key, pair["key"].as_str().unwrap()));
                values.push(pair);
            }
        } else {
            let v = src.get(key).filter(|v| !v.is_null()).unwrap_or(fallback);
            let raw = v
                .as_str()
                .map(str::to_owned)
                .unwrap_or_else(|| v.to_string());
            values.push(json!({"key":key, "value":raw}));
        }
    }
    values
}

type Result<T> = std::result::Result<T, String>;

fn patch(dst: &mut Value, template: &Value, values: &Value) -> Result<()> {
    for pair in
        values
            .as_array()
            .ok_or(crate::localized::tr_capture_validation_missing_settings(
                crate::ui_lang(),
            ))?
    {
        let key =
            pair["key"]
                .as_str()
                .ok_or(crate::localized::tr_capture_validation_missing_key(
                    crate::ui_lang(),
                ))?;
        let raw =
            pair["value"]
                .as_str()
                .ok_or(crate::localized::tr_capture_validation_missing_value(
                    crate::ui_lang(),
                ))?;
        let (field, expected) = if let Some((outer, inner)) = key.split_once('.') {
            (&mut dst[outer][inner], &template[outer][inner])
        } else {
            (&mut dst[key], &template[key])
        };
        *field = match expected {
            Value::String(_) => json!(raw),
            Value::Bool(_) => json!(raw.parse::<bool>().map_err(|_| {
                crate::localized::tr_capture_validation_invalid(crate::ui_lang(), key)
            })?),
            Value::Number(_) => json!(raw.parse::<i32>().map_err(|_| {
                crate::localized::tr_capture_validation_invalid(crate::ui_lang(), key)
            })?),
            _ => {
                return Err(crate::localized::tr_capture_validation_unknown(
                    crate::ui_lang(),
                    key,
                ))
            }
        };
    }
    Ok(())
}

pub(crate) fn read(root: &Path) -> Result<Value> {
    let mut data: Value = match fs::read(root.join("Capture.json")) {
        Ok(bytes) => serde_json::from_slice(bytes.strip_prefix(b"\xef\xbb\xbf").unwrap_or(&bytes))
            .map_err(|_| {
                crate::localized::tr_capture_validation_invalid_capture_json(crate::ui_lang())
            })?,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => json!({}),
        Err(e) => return Err(e.to_string()),
    };
    if !data.is_object() {
        return Err(
            crate::localized::tr_capture_validation_invalid_capture_preferences(crate::ui_lang())
                .into(),
        );
    }
    for key in ["HistoryLimit", "ReviewOcr", "CopyReviewedText"] {
        data.as_object_mut().unwrap().remove(key);
    }
    // Migrate before both the settings form and the recorder apply defaults.
    if data["AudioMode"].is_null() && data["Audio"].as_str().is_some_and(|s| !s.is_empty()) {
        data["AudioMode"] = json!("mic");
    }
    if data.get("Flows").is_none() {
        data["Flows"] = defaults("")["Flows"].take();
    }
    let flows = data["Flows"]
        .as_array_mut()
        .filter(|f| (4..=257).contains(&f.len()))
        .ok_or(
            crate::localized::tr_capture_validation_incomplete_capture_workflows(crate::ui_lang()),
        )?;
    let mut ids = std::collections::HashSet::new();
    for (i, f) in flows.iter_mut().enumerate() {
        if !f.is_object() {
            return Err(
                crate::localized::tr_capture_validation_invalid_workflow(crate::ui_lang()).into(),
            );
        }
        for key in ["History", "ShowText"] {
            f.as_object_mut().unwrap().remove(key);
        }
        if i < 4 {
            f["Id"] = json!(i);
        }
        let id =
            f["Id"]
                .as_u64()
                .ok_or(crate::localized::tr_capture_validation_missing_workflow_id(
                    crate::ui_lang(),
                ))?;
        if id > 60000 || !ids.insert(id) {
            return Err(crate::localized::tr_capture_validation_invalid_workflow_id(
                crate::ui_lang(),
            )
            .into());
        }
    }
    // Older versions used the default screenshot workflow for recording cards.
    if data["RecordingNotify"].is_null() {
        data["RecordingNotify"] = json!(data["Flows"][0]["Notify"] != false);
    }
    Ok(data)
}

fn model(data: &Value, folder: &str) -> Value {
    let mut languages = vec![];
    if let Ok(available) = OcrEngine::AvailableRecognizerLanguages() {
        for lang in available {
            if let Ok(tag) = lang.LanguageTag() {
                languages.push(tag.to_string());
            }
        }
    }
    languages.sort();
    let recipes: Vec<_> = data["Recipes"]
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(|v| v["Name"].as_str())
        .collect();
    let flow = blank();
    let mut next = data["NextFlowId"].as_u64().unwrap_or(4);
    let flows: Vec<_> = data["Flows"]
        .as_array()
        .unwrap()
        .iter()
        .map(|f| {
            let id = f["Id"].as_u64().unwrap();
            next = next.max(id + 1);
            json!({"id":id,"values":flatten(&flow,f)})
        })
        .collect();
    json!({"values":flatten(&defaults(folder),data),"flows":flows,"next_id":next,
        "blank":flatten(&flow,&Value::Null),"languages":languages,"recipes":recipes})
}

fn active(f: &Value) -> bool {
    [
        "Quick",
        "Editor",
        "Save",
        "SaveAs",
        "Pin",
        "Print",
        "Thumbnail",
        "Reveal",
        "Beautify",
        "ApplyWatermark",
        "RunApp",
        "Analyze",
        "ShowQR",
    ]
    .iter()
    .any(|k| f[*k] == true)
        || f["Clipboard"] != "Image"
        || f["Notify"] == false
        || f["Effect"] != "Original"
        || f["Recipe"] != ""
}

pub(crate) fn write(root: &Path, name: &str, bytes: &[u8]) -> Result<()> {
    let tmp = root.join(format!(".{name}.{}.tmp", std::process::id()));
    fs::write(&tmp, bytes)
        .and_then(|_| fs::rename(&tmp, root.join(name)))
        .map_err(|e| e.to_string())
}

fn save(root: &Path, mut data: Value, model: &Value) -> Result<()> {
    patch(&mut data, &defaults(""), &model["values"])?;
    if !Path::new(data["Folder"].as_str().unwrap_or("")).is_absolute()
        || data["Pattern"].as_str().unwrap_or("").trim().is_empty()
    {
        return Err(crate::localized::tr_capture_validation_enter_a_full_capture_folder_and_filename_pattern(crate::ui_lang()).into());
    }
    let template = blank();
    let mut profiles = vec![];
    let mut names = String::from("\u{feff}[Workflows]\r\n");
    let items = model["flows"]
        .as_array()
        .filter(|f| (4..=257).contains(&f.len()))
        .ok_or(crate::localized::tr_capture_validation_invalid_workflows(
            crate::ui_lang(),
        ))?;
    for item in items {
        let id = item["id"].as_u64().ok_or(
            crate::localized::tr_capture_validation_missing_workflow_id(crate::ui_lang()),
        )?;
        let mut flow = data["Flows"]
            .as_array()
            .unwrap()
            .iter()
            .find(|f| f["Id"] == id)
            .cloned()
            .unwrap_or_else(|| json!({"Id":id}));
        patch(&mut flow, &template, &item["values"])?;
        let name = flow["Name"].as_str().unwrap_or("").trim().to_owned();
        if name.is_empty() || name.chars().count() > 64 || name.chars().any(char::is_control) {
            return Err(crate::localized::tr_capture_validation_name(
                crate::ui_lang(),
                &id.to_string(),
            ));
        }
        flow["Name"] = json!(name);
        let folder = flow["Folder"].as_str().unwrap_or("");
        if !folder.is_empty() && !Path::new(folder).is_absolute() {
            return Err(crate::localized::tr_capture_validation_folder(
                crate::ui_lang(),
                &name,
            ));
        }
        if flow["RunApp"] == true {
            let file = Path::new(flow["ExternalApp"].as_str().unwrap_or(""));
            if !file.is_absolute()
                || !file.is_file()
                || !file
                    .extension()
                    .is_some_and(|s| s.eq_ignore_ascii_case("exe"))
            {
                return Err(crate::localized::tr_capture_validation_app(
                    crate::ui_lang(),
                    &name,
                ));
            }
        }
        if flow["ApplyWatermark"] == true
            && flow["Watermark"].as_str().unwrap_or("").trim().is_empty()
        {
            return Err(crate::localized::tr_capture_validation_watermark(
                crate::ui_lang(),
                &name,
            ));
        }
        if id != 0 {
            names.push_str(&format!("{id}={name}\r\n"));
        }
        profiles.push(flow);
    }
    data["Flows"] = Value::Array(profiles);
    data["NextFlowId"] = model["next_id"].clone();
    let enabled = active(&data["Flows"][0]);
    data["HasWorkflow"] = json!(enabled);
    fs::create_dir_all(root).map_err(|e| e.to_string())?;
    write(
        root,
        "Capture.json",
        &serde_json::to_vec(&data).map_err(|e| e.to_string())?,
    )?;
    write(
        root,
        "Workflows.ini",
        &names
            .encode_utf16()
            .flat_map(u16::to_le_bytes)
            .collect::<Vec<_>>(),
    )?;
    let path: Vec<_> = root
        .join("Capture.ini")
        .as_os_str()
        .encode_wide()
        .chain([0])
        .collect();
    let wide = |s: &str| s.encode_utf16().chain([0]).collect::<Vec<_>>();
    for key in ["Adjust", "AutoDetect", "Cursor", "HideLens", "Workflow"] {
        let yes = if key == "Workflow" {
            enabled
        } else {
            data[key] == true
        };
        if unsafe {
            WritePrivateProfileStringW(
                wide("Capture").as_ptr(),
                wide(key).as_ptr(),
                wide(if yes { "1" } else { "0" }).as_ptr(),
                path.as_ptr(),
            )
        } == 0
        {
            return Err(
                crate::localized::tr_capture_validation_could_not_update_quick_capture_settings(
                    crate::ui_lang(),
                )
                .into(),
            );
        }
    }
    Ok(())
}

// Panel clicks patch the latest profile, even if the settings form is closed.
// No workflow validation, INI rewrites or defaults for unrelated fields.
fn save_audio_mode(root: &Path, mut data: Value, mode: &str) -> Result<()> {
    if !matches!(mode, "none" | "system" | "mic" | "both") {
        return Err(
            crate::localized::tr_media_record_error_unknown_audio_mode(crate::ui_lang()).into(),
        );
    }
    if data["AudioMode"] == mode {
        return Ok(());
    }
    data["AudioMode"] = json!(mode);
    fs::create_dir_all(root).map_err(|e| e.to_string())?;
    write(
        root,
        "Capture.json",
        &serde_json::to_vec(&data).map_err(|e| e.to_string())?,
    )
}

/// # Safety
/// Input is a UTF-8 folder (0), edited model (1) or audio mode (2). The caller
/// consumes the result with pp_take on this same thread, including errors.
#[no_mangle]
pub unsafe extern "C" fn pp_capture_config(commit: i32, input: *const u8, len: usize) -> i64 {
    let response = std::panic::catch_unwind(|| -> Result<Vec<u8>> {
        let input = std::str::from_utf8(std::slice::from_raw_parts(input, len)).map_err(|_| {
            crate::localized::tr_capture_validation_invalid_settings_text(crate::ui_lang())
        })?;
        let base = std::env::var_os("LOCALAPPDATA").ok_or(
            crate::localized::tr_capture_validation_no_local_profile(crate::ui_lang()),
        )?;
        let root = Path::new(&base).join("Picarina");
        let data = read(&root)?;
        if commit == 0 {
            return serde_json::to_vec(&model(&data, input)).map_err(|e| e.to_string());
        }
        if commit == 2 {
            save_audio_mode(&root, data, input)?;
            return Ok(vec![]);
        }
        save(
            &root,
            data,
            &serde_json::from_str(input).map_err(|_| {
                crate::localized::tr_capture_validation_invalid_capture_draft(crate::ui_lang())
            })?,
        )?;
        Ok(vec![])
    })
    .unwrap_or_else(|_| {
        Err(
            crate::localized::tr_capture_validation_invalid_capture_settings(crate::ui_lang())
                .into(),
        )
    });
    let (bytes, sign) = match response {
        Ok(v) => (v, 1),
        Err(msg) => (msg.into_bytes(), -1),
    };
    let len = bytes.len();
    super::RESULT.replace(bytes);
    sign * len as i64
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn recorder_only_patches_audio_and_retains_confirmation() {
        let root = std::env::temp_dir().join(format!("picarina-panel-{}", std::process::id()));
        let mut data = read(&root).unwrap();
        assert_eq!(defaults("")["ConfirmRecording"], false);
        data["ConfirmRecording"] = json!(true);
        data["Audio"] = json!("USB");
        data["Extension"] = json!(42);
        for mode in ["system", "both", "mic", "none"] {
            save_audio_mode(&root, data.clone(), mode).unwrap();
            data["AudioMode"] = json!(mode);
            assert_eq!(read(&root).unwrap(), data);
        }
        assert!(save_audio_mode(&root, data.clone(), "invalid").is_err());
        assert_eq!(read(&root).unwrap(), data);
        assert!(!root.join("Workflows.ini").exists());
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn legacy_microphone_and_explicit_silence() {
        let root = std::env::temp_dir().join(format!("picarina-audio-{}", std::process::id()));
        fs::create_dir_all(&root).unwrap();
        fs::write(root.join("Capture.json"), br#"{"Audio":"USB"}"#).unwrap();
        let data = read(&root).unwrap();
        assert_eq!(data["AudioMode"], "mic");
        let mut draft = model(&data, &root.to_string_lossy());
        let pairs = draft["values"].as_array_mut().unwrap();
        let confirm = pairs.iter_mut().find(|p| p["key"] == "ConfirmRecording").unwrap();
        assert_eq!(confirm["value"], "false");
        confirm["value"] = json!("true");
        let mode = pairs.iter_mut().find(|p| p["key"] == "AudioMode").unwrap();
        mode["value"] = json!("none");
        let separate = pairs
            .iter_mut()
            .find(|p| p["key"] == "SeparateAudio")
            .unwrap();
        assert_eq!(separate["value"], "false");
        separate["value"] = json!("true");
        save(&root, data, &draft).unwrap();
        let saved = read(&root).unwrap();
        assert_eq!(saved["AudioMode"], "none");
        assert_eq!(saved["SeparateAudio"], true);
        assert_eq!(saved["ConfirmRecording"], true);
        assert_eq!(saved["Audio"], "USB");
        assert_eq!(saved["Resolution"], "native");
        assert_eq!(saved["VideoCodec"], "h264");
        assert_eq!(saved["ZoomOnClick"], false);
        fs::remove_dir_all(root).unwrap();
    }
    #[test]
    fn capture_round_trip() {
        let root = std::env::temp_dir().join(format!("picarina-form-{}", std::process::id()));
        let mut data = read(&root).unwrap();
        data["ToolKeys"] = json!({"Pen":"X"});
        let mut draft = model(&data, &root.to_string_lossy());
        let detection = draft["values"]
            .as_array_mut()
            .unwrap()
            .iter_mut()
            .find(|pair| pair["key"] == "AutoDetect")
            .unwrap();
        assert_eq!(detection["value"], "false");
        detection["value"] = json!("true");
        let output = draft["values"].as_array_mut().unwrap().iter_mut()
            .find(|pair| pair["key"] == "RecordingOutput").unwrap();
        assert_eq!(output["value"], "both");
        output["value"] = json!("copy");
        let mut profile = draft["flows"][1].clone();
        profile["id"] = json!(45);
        draft["flows"].as_array_mut().unwrap().push(profile);
        draft["next_id"] = json!(46);
        save(&root, data, &draft).unwrap();
        let mut back = read(&root).unwrap();
        assert_eq!(back["AutoDetect"], true);
        assert_eq!(back["RecordingOutput"], "copy");
        assert_eq!(back["RecordingNotify"], true);
        assert!(fs::read_to_string(root.join("Capture.ini"))
            .unwrap()
            .contains("AutoDetect=1"));
        assert_eq!(back["ToolKeys"]["Pen"], "X");
        assert_eq!(back["Flows"][4]["Id"], 45);
        assert!(!active(&back["Flows"][0]));
        assert_eq!(back["Pointer"]["Radius"], 24);
        assert_eq!(back["Flows"][1]["Editor"], true);
        assert_eq!(back["NextFlowId"], 46);
        back["Flows"][0]["History"] = json!(true);
        back["HistoryLimit"] = json!(30);
        back["ReviewOcr"] = json!(true);
        back["CopyReviewedText"] = json!(true);
        back["Flows"][0]["ShowText"] = json!(true);
        assert!(!active(&back["Flows"][0]));
        write(&root, "Capture.json", &serde_json::to_vec(&back).unwrap()).unwrap();
        let mut back = read(&root).unwrap();
        assert!(back.get("HistoryLimit").is_none());
        assert!(back.get("ReviewOcr").is_none());
        assert!(back.get("CopyReviewedText").is_none());
        assert!(back["Flows"][0].get("ShowText").is_none());
        assert!(back["Flows"][0].get("History").is_none());
        back["Flows"][0]["Save"] = json!(true);
        assert!(active(&back["Flows"][0]));
        fs::remove_dir_all(root).unwrap();
    }
}
