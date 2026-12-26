//! Optional local foreground masks. Never download a model or send pixels elsewhere.
use super::*;
use crate::localized::*;
use crate::ui_lang;
use windows::{
    core::{Error, Interface, HSTRING},
    Win32::System::Com::CoIncrementMTAUsage,
    AI::MachineLearning::*,
};
fn dim(v: i64) -> windows::core::Result<u32> {
    match v {
        -1 => Ok(1024),
        1..=4096 => Ok(v as u32),
        _ => Err(Error::from_hresult(windows::core::HRESULT(
            0x80070057u32 as i32,
        ))),
    }
}
fn mask(src: &RgbaImage, path: &Path, device: u32) -> windows::core::Result<image::GrayImage> {
    let lang = ui_lang();
    let invalid = || {
        Error::new(
            windows::core::HRESULT(0x80070057u32 as i32),
            tr_util_segmentation_error_invalid_model(lang),
        )
    };
    unsafe {
        CoIncrementMTAUsage()?;
    }
    let model = LearningModel::LoadFromFilePath(&HSTRING::from(path.as_os_str()))?;
    let features = model.InputFeatures()?;
    if features.Size()? != 1 {
        return Err(invalid());
    }
    let descriptor = features.GetAt(0)?;
    let input = descriptor.cast::<TensorFeatureDescriptor>()?;
    let shape = input.Shape()?;
    if input.TensorKind()? != TensorKind::Float || shape.Size()? != 4 || shape.GetAt(1)? != 3 {
        return Err(invalid());
    }
    let (w, h) = (dim(shape.GetAt(3)?)?, dim(shape.GetAt(2)?)?);
    let resized = image::imageops::resize(src, w, h, image::imageops::Triangle);
    let n = (w * h) as usize;
    let mut values = vec![0f32; 3 * n];
    for (i, px) in resized.pixels().enumerate() {
        for c in 0..3 {
            values[c * n + i] =
                (px[c] as f32 / 255.0 - [0.485, 0.456, 0.406][c]) / [0.229, 0.224, 0.225][c];
        }
    }
    let tensor =
        TensorFloat::CreateFromShapeArrayAndDataArray(&[1, 3, h as i64, w as i64], &values)?;
    let run = |kind| -> windows::core::Result<TensorFloat> {
        let session = LearningModelSession::CreateFromModelOnDevice(
            &model,
            &LearningModelDevice::Create(kind)?,
        )?;
        let binding = LearningModelBinding::CreateFromSession(&session)?;
        binding.Bind(&descriptor.Name()?, &tensor)?;
        let result = session.Evaluate(&binding, &HSTRING::from("Picarina"))?;
        result
            .Outputs()?
            .Lookup(&model.OutputFeatures()?.GetAt(0)?.Name()?)?
            .cast()
    };
    let output = match device {
        1 => run(LearningModelDeviceKind::Cpu)?,
        2 => run(LearningModelDeviceKind::DirectX)?,
        _ => {
            run(LearningModelDeviceKind::DirectX).or_else(|_| run(LearningModelDeviceKind::Cpu))?
        }
    };
    let shape = output.Shape()?;
    let count = shape.Size()?;
    if count < 2 {
        return Err(invalid());
    }
    let (w, h) = (dim(shape.GetAt(count - 1)?)?, dim(shape.GetAt(count - 2)?)?);
    let data = output.GetAsVectorView()?;
    if data.Size()? != w * h {
        return Err(invalid());
    }
    let mut vals = vec![0f32; (w * h) as usize];
    if data.GetMany(0, &mut vals)? != w * h {
        return Err(invalid());
    }
    let (lo, hi) = vals
        .iter()
        .fold((f32::INFINITY, f32::NEG_INFINITY), |(a, b), &v| {
            (a.min(v), b.max(v))
        });
    if !lo.is_finite() || !hi.is_finite() || hi - lo < 1e-6 {
        return Err(invalid());
    }
    image::GrayImage::from_raw(
        w,
        h,
        vals.iter()
            .map(|v| ((v - lo) * 255.0 / (hi - lo)) as u8)
            .collect(),
    )
    .ok_or_else(invalid)
}
pub(super) fn remove(img: &mut RgbaImage, path: &Path, device: u32) -> Res<()> {
    if !path.is_file()
        || !path
            .extension()
            .is_some_and(|x| x.eq_ignore_ascii_case("onnx"))
    {
        return Err(tr_util_segmentation_error_choose_model(ui_lang()).into());
    }
    let raw = mask(img, path, device).map_err(|e| e.to_string())?;
    let alpha = image::imageops::resize(&raw, img.width(), img.height(), image::imageops::Triangle);
    for (p, &a) in img.pixels_mut().zip(alpha.as_raw()) {
        p[3] = ((u16::from(p[3]) * u16::from(a) + 127) / 255) as u8;
        if p[3] == 0 {
            p.0 = [0; 4]
        }
    }
    Ok(())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn local_winml_cpu() {
        if std::env::var("PICARINA_TEST_WINML").as_deref() != Ok("1") {
            return;
        }
        // ONNX opset 11 ReduceMean, NCHW RGB to a single 16x16 mask.
        let model = &[
            8, 7, 58, 107, 10, 36, 10, 3, 114, 103, 98, 18, 4, 109, 97, 115, 107, 34, 10, 82, 101,
            100, 117, 99, 101, 77, 101, 97, 110, 42, 11, 10, 4, 97, 120, 101, 115, 64, 1, 160, 1,
            7, 18, 4, 116, 101, 115, 116, 90, 29, 10, 3, 114, 103, 98, 18, 22, 10, 20, 8, 1, 18,
            16, 10, 2, 8, 1, 10, 2, 8, 3, 10, 2, 8, 16, 10, 2, 8, 16, 98, 30, 10, 4, 109, 97, 115,
            107, 18, 22, 10, 20, 8, 1, 18, 16, 10, 2, 8, 1, 10, 2, 8, 1, 10, 2, 8, 16, 10, 2, 8,
            16, 66, 2, 16, 11,
        ][..];
        let path = std::env::temp_dir().join(format!("picarina-{}-mean.onnx", std::process::id()));
        let mut img = RgbaImage::from_fn(64, 48, |x, y| {
            if (16..48).contains(&x) && (12..36).contains(&y) {
                image::Rgba([255; 4])
            } else {
                image::Rgba([0, 0, 0, 255])
            }
        });
        std::fs::write(&path, model).unwrap();
        let outcome = remove(&mut img, &path, 1);
        std::fs::remove_file(path).unwrap();
        outcome.unwrap();
        assert!(img[(30, 24)][3] >= 254);
        assert_eq!(img[(2, 2)][3], 0);
    }

    #[test]
    fn segmentation_localization_en_and_ru() {
        let m_en = segmentation_model(UiLang::En, "C:\\models\\fg.onnx");
        assert_eq!(m_en["title"], "Remove background");
        assert_eq!(m_en["fields"][1]["value"], "true");
        assert_eq!(m_en["fields"][2]["value"], "C:\\models\\fg.onnx");
        assert_eq!(m_en["fields"][4]["choices"][0], "Automatic");
        assert_eq!(m_en["buttons"][1], "Remove");

        let m_ru = segmentation_model(UiLang::Ru, "");
        assert_eq!(m_ru["title"], "Удаление фона");
        assert_eq!(m_ru["fields"][0]["label"], "Допуск цвета");
        assert_eq!(m_ru["fields"][1]["value"], "false");
        assert_eq!(m_ru["fields"][3]["label"], "Обзор");
        assert_eq!(m_ru["fields"][4]["choices"][0], "Автоматически");
        assert_eq!(m_ru["fields"][4]["choices"][1], "ЦП");
        assert_eq!(m_ru["fields"][4]["choices"][2], "DirectX GPU");
        assert_eq!(m_ru["buttons"][0], "Отмена");
        assert_eq!(m_ru["buttons"][1], "Удалить");

        let mut img = RgbaImage::new(2, 2);
        let err = remove(&mut img, Path::new("missing.txt"), 0).unwrap_err();
        assert_eq!(err, tr_util_segmentation_error_choose_model(ui_lang()));
    }
}

fn segmentation_model(lang: UiLang, path: &str) -> Value {
    json!({
        "title": tr_util_segmentation_title(lang),
        "body": tr_util_segmentation_body(lang),
        "width": 590,
        "height": 466,
        "fields": [
            {"kind":"slider","label":tr_util_segmentation_color_tolerance(lang),"min":0,"max":100,"value":"18"},
            {"kind":"switch","label":tr_util_segmentation_use_onnx(lang),"value":(!path.is_empty()).to_string()},
            {"kind":"input","label":tr_util_segmentation_model(lang),"value":path},
            {"kind":"button","label":tr_util_action_browse(lang),"value":"0"},
            {"kind":"choice","label":tr_util_segmentation_device(lang),"choices":[
                tr_util_segmentation_device_auto(lang),
                tr_util_segmentation_device_cpu(lang),
                tr_util_segmentation_device_gpu(lang)
            ],"value":"0"}
        ],
        "buttons": [tr_util_action_cancel(lang), tr_util_action_remove(lang)]
    })
}

pub(super) fn choose(img: &mut RgbaImage, prefs: &Value) -> Res<()> {
    let lang = ui_lang();
    let path = prefs["OnnxPath"].as_str().unwrap_or("");
    let mut model = segmentation_model(lang, path);
    let onnx_filter = format!("{}|*.onnx", tr_util_filter_onnx(lang));
    let (code, reply) = live(model.clone(), None, |code, data| {
        for (field, val) in model["fields"]
            .as_array_mut()
            .unwrap()
            .iter_mut()
            .zip(data.as_array().into_iter().flatten())
        {
            field["value"] = val.clone();
        }
        if code == 100 {
            if let Ok(path) = pick(&onnx_filter) {
                model["fields"][2]["value"] = json!(path);
                model["fields"][1]["value"] = json!("true");
            }
        }
        Ok(Some((model.clone(), None)))
    })?;
    if code != 11 {
        return Err(String::new());
    }
    if reply[1] == "true" {
        remove(
            img,
            Path::new(reply[2].as_str().unwrap_or("")),
            reply[4].as_str().and_then(|x| x.parse().ok()).unwrap_or(0),
        )
    } else {
        filter(
            img,
            "Remove edge color",
            reply[0].as_str().and_then(|x| x.parse().ok()).unwrap_or(18),
        )
    }
}
