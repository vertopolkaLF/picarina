//! Local URLs deliberately accept a fixed vocabulary. External callers cannot
//! supply a path, executable, arbitrary workflow ID or command arguments.
use super::*;
#[link(name = "user32")]
extern "system" {
    fn GetForegroundWindow() -> *mut std::ffi::c_void;
}

fn parse(url: &str) -> Res<(String, u32, Option<Value>)> {
    let s = url.to_ascii_lowercase();
    if s.len() > 512 || !s.is_ascii() || s.chars().any(|c| c.is_control()) {
        return Err(loc::tr_tools_link(crate::ui_lang()).into());
    }
    let tail = s
        .strip_prefix("picarina://")
        .ok_or(loc::tr_tools_link_scheme(crate::ui_lang()))?;
    let (path, then) = tail
        .split_once('?')
        .map_or((tail, None), |(k, v)| (k, Some(v)));
    let mut delay = 0;
    let cmd = match path.trim_end_matches('/') {
        "show" => "editor",
        "settings" => "capture-settings",
        "grab/fullscreen" => "monitor",
        "grab/desktop" => "desktop",
        "grab/area" => "area",
        "grab/repeat" => "last",
        "grab/window" => "window",
        "grab/scrolling" => "scroll",
        "grab/scrolling/reverse" => "scroll-up",
        "grab/append" => "append",
        "ocr" => "ocr",
        "load/clipboard" => "clipboard",
        "load/file" => "file",
        "history" => "history",
        k if k == "grab/delayed" || k.starts_with("grab/delayed=") => {
            delay = k
                .split_once('=')
                .map_or(Some(3), |(_, v)| v.parse().ok())
                .filter(|n| (1..=300).contains(n))
                .ok_or(loc::tr_tools_delay_range(crate::ui_lang()))?;
            "area"
        }
        _ => return Err(loc::tr_tools_unknown_link(crate::ui_lang()).into()),
    };
    let selected = if let Some(then) = then {
        if matches!(
            cmd,
            "editor" | "capture-settings" | "history" | "ocr" | "append"
        ) {
            return Err(loc::tr_tools_no_args(crate::ui_lang()).into());
        }
        let mut flow = json!({"Clipboard":"None","Notify":false});
        for verb in then
            .strip_prefix("then=")
            .ok_or(loc::tr_tools_then(crate::ui_lang()))?
            .replace("%2c", ",")
            .split(',')
        {
            match verb {
                "copy" => flow["Clipboard"] = json!("Image"),
                "save" => flow["Save"] = json!(true),
                "edit" => flow["Editor"] = json!(true),
                "thumbnail" => flow["Notify"] = json!(true),
                "pin" => flow["Pin"] = json!(true),
                _ => return Err(loc::tr_tools_allowed(crate::ui_lang()).into()),
            }
        }
        Some(flow)
    } else {
        None
    };
    Ok((cmd.into(), delay, selected))
}
pub(super) fn open(url: &str, external: bool, prefs: &Value) -> Res<()> {
    let (cmd, delay, mut flow) = parse(url)?;
    let fg = unsafe { GetForegroundWindow() } as isize;
    if external {
        if dialog(json!({"title":"Picarina","body":loc::tr_tools_confirm(crate::ui_lang(), url),"buttons":[loc::tr_tools_cancel(crate::ui_lang()),loc::tr_tools_run(crate::ui_lang())],"height":300}),None)?.0!=11{return Ok(())}
        if flow.is_none()
            && !matches!(
                cmd.as_str(),
                "editor" | "capture-settings" | "history" | "clipboard" | "file" | "append"
            )
        {
            flow = Some(json!({"Editor":true,"Clipboard":"None","Notify":false}));
        }
    }
    if delay != 0 {
        std::thread::sleep(std::time::Duration::from_secs(delay as u64));
    }
    match cmd.as_str() {
        "editor" | "capture-settings" | "history" => dispatch(&cmd, prefs, fg),
        "file" | "clipboard" => {
            let img = if cmd == "file" {
                load(&pick(IMAGES)?)?
            } else {
                clipboard_image()?
            };
            if flow.is_none() {
                return editor::edit(img, None, "edit", prefs).map(|_| ());
            }
            workflow(img.into(), "area", prefs, flow)
        }
        "append" => {
            let first = clipboard_image()?;
            let second = grab(0)?.img;
            let w = first.width().max(second.width());
            let h = first.height() + second.height();
            crate::rgba_len(w, h).ok_or(loc::tr_tools_combined(crate::ui_lang()))?;
            let mut img = RgbaImage::new(w, h);
            image::imageops::replace(&mut img, &first, 0, 0);
            image::imageops::replace(&mut img, &second, 0, first.height() as i64);
            editor::edit(img, None, "edit", prefs).map(|_| ())
        }
        _ => workflow(capture::get(&cmd, fg, prefs)?, &cmd, prefs, flow),
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn validate_commands() {
        for url in [
            "file://bad",
            "picarina://host@grab/area",
            "picarina://load/file?file=x",
            "picarina://show?then=save",
            "picarina://grab/area?then=run",
            "picarina://grab/delayed=0",
            "picarina://grab/delayed=301",
        ] {
            assert!(parse(url).is_err(), "{url}");
        }
        let (cmd, d, f) = parse("picarina://grab/delayed=4?then=save%2Ccopy").unwrap();
        assert_eq!((cmd.as_str(), d), ("area", 4));
        assert_eq!(f.unwrap()["Clipboard"], "Image");
    }
}
