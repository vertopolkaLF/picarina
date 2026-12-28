use super::*;
pub(super) use crate::localized::*;
pub(super) use crate::ui_lang;
pub(super) const FORMATS: &[&str] = &[
    "png", "jpg", "webp", "bmp", "gif", "tiff", "avif", "jxl", "ico",
];
pub(super) fn all_files_filter(lang: UiLang) -> String {
    format!("{}|*.*", tr_util_filter_all_files(lang))
}
pub(super) fn images_filter(lang: UiLang) -> String {
    format!(
        "{}|*.png;*.jpg;*.jpeg;*.webp;*.bmp;*.gif;*.tif;*.tiff;*.svg;*.avif;*.jxl;*.ico;*.heic;*.heif|{}|*.*",
        tr_util_filter_images(lang),
        tr_util_filter_all_files(lang)
    )
}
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

pub(super) fn filter_label(id: &str, lang: UiLang) -> &'static str {
    match id {
        "Original" => tr_util_effect_original(lang),
        "Grayscale" => tr_util_effect_grayscale(lang),
        "Invert" => tr_util_effect_invert(lang),
        "Sepia" => tr_util_effect_sepia(lang),
        "Brightness" => tr_util_effect_brightness(lang),
        "Contrast" => tr_util_effect_contrast(lang),
        "Saturation" => tr_util_effect_saturation(lang),
        "Gamma" => tr_util_effect_gamma(lang),
        "Threshold" => tr_util_effect_threshold(lang),
        "Sharpen" => tr_util_effect_sharpen(lang),
        "Blur" => tr_util_effect_blur(lang),
        "Pixelate" => tr_util_effect_pixelate(lang),
        "Vignette" => tr_util_effect_vignette(lang),
        "Warmth" => tr_util_effect_warmth(lang),
        "Noise" => tr_util_effect_noise(lang),
        "Posterize" => tr_util_effect_posterize(lang),
        "Edge detection" => tr_util_effect_edge_detection(lang),
        "Emboss" => tr_util_effect_emboss(lang),
        "Opacity" => tr_util_effect_opacity(lang),
        "Remove edge color" => tr_util_effect_remove_edge_color(lang),
        "Exposure" => tr_util_effect_exposure(lang),
        "Vibrance" => tr_util_effect_vibrance(lang),
        "Hue" => tr_util_effect_hue(lang),
        "Shadows" => tr_util_effect_shadows(lang),
        "Highlights" => tr_util_effect_highlights(lang),
        "Solarize" => tr_util_effect_solarize(lang),
        "Duotone" => tr_util_effect_duotone(lang),
        "Trim borders" => tr_util_effect_trim_borders(lang),
        _ => tr_util_effect_original(lang),
    }
}

pub(super) fn filter_labels(lang: UiLang) -> Vec<&'static str> {
    FILTER_NAMES.iter().map(|&id| filter_label(id, lang)).collect()
}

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
    let lang = ui_lang();
    let preview = appearance::fit_image(img, 960)?;
    let mut status = String::new();
    let build = |status: &str| {
        let fields = vec![
            f_image(preview.width(), preview.height(), 360),
            f_label(subtitle),
            f_buttons(
                &[
                    tr_util_action_copy_image(lang),
                    tr_util_action_save_as(lang),
                    tr_util_action_edit(lang),
                ],
                0,
            ),
        ];
        form_model(
            title,
            status,
            fields,
            &[tr_util_action_close(lang)],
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
                Ok(()) => status = tr_util_status_copied_to_clipboard(lang).into(),
                Err(e) => status = e,
            },
            101 => match save_as(img, prefs) {
                Ok(path) => status = tr_util_status_saved_path(lang, &path.display().to_string()),
                Err(e) if !e.is_empty() => status = e,
                Err(_) => {}
            },
            102 => {
                let image = img.clone();
                let options = prefs.clone();
                open_child_tool(move || editor::edit(image, None, "edit", &options).map(|_| ()))?;
            }
            _ => {}
        }
        Ok(Some((build(&status), Some(preview.clone()))))
    })?;
    Ok(())
}
