use super::*;
pub(super) const FORMATS: &[&str] = &[
    "png", "jpg", "webp", "bmp", "gif", "tiff", "avif", "jxl", "ico",
];
pub(super) const FILTER_NAMES: &[&str] = &[
    "Original",
    "Grayscale",
    "Invert",
    "Sepia",
    "Brightness",
    "Contrast",
    "Saturation",
    "Gamma",
    "Threshold",
    "Sharpen",
    "Blur",
    "Pixelate",
    "Vignette",
    "Warmth",
    "Noise",
    "Posterize",
    "Edge detection",
    "Emboss",
    "Opacity",
    "Remove edge color",
    "Exposure",
    "Vibrance",
    "Hue",
    "Shadows",
    "Highlights",
    "Solarize",
    "Duotone",
    "Trim borders",
];

pub(super) fn form_model(
    title: &str,
    body: &str,
    fields: Vec<Value>,
    buttons: &[&str],
    width: u32,
    height: u32,
    preview_dims: Option<(u32, u32)>,
    interval: u64,
    done: bool,
) -> Value {
    let (pw, ph) = preview_dims.unwrap_or((0, 0));
    json!({
        "kind": "dialog",
        "title": title,
        "body": body,
        "fields": fields,
        "buttons": buttons,
        "width": width,
        "height": height,
        "pw": pw,
        "ph": ph,
        "interval": interval,
        "done": done,
    })
}

pub(super) fn f_label(text: impl Into<String>) -> Value {
    json!({
        "kind": "label",
        "label": text.into(),
        "value": "",
        "enabled": true,
        "hide": false,
        "min": 0,
        "max": 0,
        "choices": []
    })
}

pub(super) fn f_buttons(labels: &[&str], base_action_id: usize) -> Value {
    json!({
        "kind": "buttons",
        "label": "",
        "value": base_action_id.to_string(),
        "enabled": true,
        "hide": false,
        "min": 0,
        "max": 0,
        "choices": labels
    })
}

pub(super) fn f_image(w: u32, h: u32, display_h: u32) -> Value {
    json!({
        "kind": "image",
        "label": "",
        "value": display_h.min(440).to_string(),
        "enabled": true,
        "hide": false,
        "min": w as i32,
        "max": h as i32,
        "choices": []
    })
}

pub(super) fn show_image_result(
    title: &str,
    subtitle: &str,
    img: &RgbaImage,
    prefs: &Value,
) -> Res<()> {
    let preview = appearance::fit_image(img, 960)?;
    let mut status = String::new();
    let build = |status: &str| {
        let fields = vec![
            f_image(preview.width(), preview.height(), 360),
            f_label(subtitle),
            f_buttons(&["Copy image", "Save as", "Edit"], 0),
        ];
        form_model(
            title,
            status,
            fields,
            &["Close"],
            760,
            560,
            Some((preview.width(), preview.height())),
            0,
            false,
        )
    };
    let _ = live(build(""), Some(&preview), |code, _| {
        match code {
            100 => match copy_image(img) {
                Ok(()) => status = "Copied to clipboard.".into(),
                Err(e) => status = e,
            },
            101 => match save_as(img, prefs) {
                Ok(path) => status = format!("Saved {}", path.display()),
                Err(_) => {}
            },
            102 => {
                editor::edit(img.clone(), None, "edit", prefs)?;
            }
            _ => {}
        }
        Ok(Some((build(&status), Some(preview.clone()))))
    })?;
    Ok(())
}
