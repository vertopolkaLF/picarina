//! Native worker for editing, capture workflows and standalone tools.
use crate::localized as loc;
use image::RgbaImage;
use serde_json::{json, Value};
use std::{
    os::windows::process::CommandExt,
    path::{Path, PathBuf},
    process::Command,
};
type Res<T> = Result<T, String>;
mod appearance;
mod bridge;
mod capture;
mod editor;
mod links;
mod media;
mod platform;
mod recognition;
mod segmentation;
mod storage;
mod util;
mod workflow;
use bridge::{dialog, live, report};
use platform::*;
use storage::*;
use workflow::workflow;

// The dialog sends back a plain string. Units and stepping are presentation only.
fn number_field(
    label: &str,
    value: impl ToString,
    range: std::ops::RangeInclusive<i32>,
    step: i32,
    unit: &str,
) -> Value {
    let suffix = match unit {
        "" | "%" | "°" => unit.to_owned(),
        _ => format!(" {unit}"),
    };
    json!({"kind":"input","numeric":true,"label":label,"value":value.to_string(),
        "min":range.start(),"max":range.end(),"step":step,"suffix":suffix})
}

struct Frame {
    img: RgbaImage,
    x: i32,
    y: i32,
    action: u32,
}
impl From<RgbaImage> for Frame {
    fn from(img: RgbaImage) -> Self {
        Self {
            img,
            x: 0,
            y: 0,
            action: 0,
        }
    }
}
fn app() -> Res<Command> {
    let mut cmd = Command::new(std::env::current_exe().map_err(|e| e.to_string())?);
    cmd.creation_flags(0x08000000);
    Ok(cmd)
}
fn filter(img: &mut RgbaImage, effect: &str, amount: i32) -> Res<()> {
    if effect.is_empty() || effect == "Original" {
        return Ok(());
    }
    if effect == "Trim borders" {
        let p = img.get_pixel(0, 0);
        let (mut l, mut t, mut r, mut b) = (img.width(), img.height(), 0, 0);
        for (x, y, c) in img.enumerate_pixels() {
            if p.0
                .iter()
                .zip(c.0)
                .any(|(a, b)| a.abs_diff(b) as u32 > amount.unsigned_abs())
            {
                l = l.min(x);
                r = r.max(x);
                t = t.min(y);
                b = b.max(y);
            }
        }
        if l <= r && t <= b {
            let (w, h) = (r - l + 1, b - t + 1);
            let mut out = RgbaImage::new(w, h);
            crate::raster::crop(img, img.width(), img.height(), l, t, w, h, &mut out)
                .ok_or(loc::tr_tools_trim(crate::ui_lang()))?;
            *img = out;
        }
        return Ok(());
    }
    let (w, h) = img.dimensions();
    let ok = crate::filters::apply(img, w as usize, h as usize, effect, amount);
    if ok {
        Ok(())
    } else {
        Err(loc::tr_tools_effect(crate::ui_lang(), effect))
    }
}
fn grab(mode: u32) -> Res<Frame> {
    use std::io::Read;
    // Read directly into the final frame allocation. A full desktop can be
    // hundreds of MiB, so avoid buffering and compacting a second copy.
    let mut child = app()?
        .args(["--grab", &mode.to_string()])
        .stdout(std::process::Stdio::piped())
        .spawn()
        .map_err(|e| e.to_string())?;
    let mut pipe = child
        .stdout
        .take()
        .ok_or(loc::tr_tools_selector(crate::ui_lang()))?;
    let mut header = [0u8; 20];
    if pipe.read_exact(&mut header).is_err() {
        let _ = child.wait();
        return Err(String::new());
    }
    let num = |n: usize| u32::from_le_bytes(header[n * 4..n * 4 + 4].try_into().unwrap());
    let (x, y, w, h, action) = (num(0) as i32, num(1) as i32, num(2), num(3), num(4));
    if action == u32::MAX {
        return Err(loc::tr_tools_desktop(crate::ui_lang()).into());
    }
    if action > 9 {
        return Err(loc::tr_tools_mode(crate::ui_lang()).into());
    }
    let mut pixels =
        vec![0; crate::rgba_len(w, h).ok_or(loc::tr_tools_dimensions(crate::ui_lang()))?];
    pipe.read_exact(&mut pixels)
        .map_err(|_| loc::tr_tools_incomplete(crate::ui_lang()))?;
    drop(pipe);
    let _ = child.wait();
    for p in pixels.chunks_exact_mut(4) {
        p.swap(0, 2);
        p[3] = 255
    }
    Ok(Frame {
        img: RgbaImage::from_raw(w, h, pixels).unwrap(),
        x,
        y,
        action,
    })
}
const IMAGES:&str="Images|*.png;*.jpg;*.jpeg;*.webp;*.bmp;*.gif;*.tif;*.tiff;*.svg;*.avif;*.jxl;*.ico;*.heic;*.heif|All files|*.*";
fn dispatch(cmd: &str, prefs: &Value, fg: isize) -> Res<()> {
    let lang = crate::ui_lang();
    match cmd {
        "editor" | "project" | "clipboard" | "remove-background" | "beautify" | "effects" => {
            editor::open(cmd, prefs)
        }
        "pin" | "pin-file" | "pin-clipboard" => {
            let source = match cmd {
                "pin-file" => 2,
                "pin-clipboard" => 1,
                _ => {
                    let (c, v) = dialog(
                        json!({"title":loc::tr_tools_pin_to_screen(lang),"height":240,"fields":[{"kind":"choice","label":loc::tr_tools_source(lang),"value":"0","choices":[loc::tr_tools_region(lang),loc::tr_tools_clipboard(lang),loc::tr_tools_file(lang)]}],"buttons":[loc::tr_tools_cancel(lang),loc::tr_tools_pin(lang)]}),
                        None,
                    )?;
                    if c != 11 {
                        return Ok(());
                    }
                    v[0].as_str().and_then(|x| x.parse().ok()).unwrap_or(0)
                }
            };
            match source {
                2 => recognition::pin(&load(&pick(IMAGES)?)?, None, prefs),
                1 => recognition::pin(&clipboard_image()?, None, prefs),
                _ => workflow(grab(8)?, "capture-pin", prefs, None),
            }
        }
        "unpin" => recognition::unpin(),
        "local-ocr" | "qr-file" | "clipboard-ocr" | "screen-text" | "qr-screen" => {
            let img = match cmd {
                "clipboard-ocr" => clipboard_image()?,
                "screen-text" | "qr-screen" => capture::get("desktop", fg, prefs)?.img,
                _ => load(&pick(IMAGES)?)?,
            };
            if cmd.starts_with("qr-") {
                let s = recognition::qr(&img)?;
                report(
                    loc::tr_tools_qr(lang),
                    if s.is_empty() {
                        loc::tr_tools_no_qr(lang)
                    } else {
                        &s
                    },
                )
            } else {
                recognition::review(&img, prefs)
            }
        }
        "save-clipboard" => workflow(clipboard_image()?.into(), "capture-save", prefs, None),
        "auto" => capture::auto(prefs, fg),
        "record" | "gif" | "video" | "trim" | "gif-maker" | "video-thumbs" | "play"
        | "gif-trim" => media::run(cmd, prefs),
        "combine" | "compare" | "split" | "batch" | "thumbnails" | "watermark" | "icon"
        | "qr-make" | "palette" | "hash" | "index" | "metadata" | "clipboard-view" | "inspect"
        | "borderless" | "monitor-test" | "network" | "watch" | "analyze" | "contact-sheet"
        | "batch-effects" | "remove-meta" | "highlighter" => util::run(cmd, prefs, fg),
        "capture-settings" => app()?
            .arg("--capture-settings")
            .spawn()
            .map(|_| ())
            .map_err(|e| e.to_string()),
        "capture-edit" | "quick" | "capture-save" | "capture-pin" | "window" | "windows"
        | "monitor" | "monitors" | "last" | "custom" | "delay" | "delay3" | "area" | "desktop"
        | "annotate" | "ocr" | "qr" | "color" | "ruler" | "scroll" | "scroll-up" => {
            workflow(capture::get(cmd, fg, prefs)?, cmd, prefs, None)
        }
        _ if cmd.starts_with("workflow-") => {
            let id = cmd[9..]
                .parse::<u32>()
                .map_err(|_| loc::tr_tools_profile(lang))?;
            let f = workflow::profile(prefs, id)?;
            let src = match f["Source"].as_str().unwrap_or("Area") {
                "Area" => "area",
                "Active window" => "window",
                "Active monitor" => "monitor",
                "Full desktop" => "desktop",
                "Last region" => "last",
                "Custom region" => "custom",
                "Choose window" => "windows",
                "Choose monitor" => "monitors",
                "Delayed capture" => "delay",
                "Scrolling area" => "scroll",
                "Scrolling upwards" => "scroll-up",
                "Clipboard image" => "clipboard",
                "Image file" => "file",
                _ => return Err(loc::tr_tools_workflow_source(lang).into()),
            };
            workflow(capture::get(src, fg, prefs)?, "area", prefs, Some(f))
        }
        _ => Err(loc::tr_tools_unknown(lang, cmd)),
    }
}
fn run(args: &[String]) -> Res<()> {
    let prefs = settings()?;
    let bad = loc::tr_tools_arguments(crate::ui_lang());
    match args {
        [task, cmd, hwnd] if task == "--task" => {
            dispatch(cmd, &prefs, hwnd.parse().map_err(|_| bad)?)
        }
        [flag, path] if flag == "--edit" => {
            let path = PathBuf::from(path);
            editor::open_path(path, &prefs)
        }
        [flag, url] if flag == "--run" || flag == "--link" => {
            links::open(url, flag == "--link", &prefs)
        }
        [flag, cmd, x, y, w, h, handle] if flag == "--frame" => {
            let (w, h) = (w.parse().map_err(|_| bad)?, h.parse().map_err(|_| bad)?);
            let n = crate::rgba_len(w, h).ok_or(bad)?;
            let pixels = bridge::mapped(handle.parse().map_err(|_| bad)?, n)?;
            let frame = Frame {
                img: RgbaImage::from_raw(w, h, pixels).ok_or(bad)?,
                x: x.parse().map_err(|_| bad)?,
                y: y.parse().map_err(|_| bad)?,
                action: 0,
            };
            if let Some(card) = cmd.strip_prefix("card-") {
                let choice = card.parse().map_err(|_| bad)?;
                workflow(
                    frame,
                    "area",
                    &prefs,
                    Some(workflow::choice(choice, &prefs, &prefs["Flows"][0])?),
                )
            } else {
                workflow(frame, cmd, &prefs, None)
            }
        }
        _ => Err(bad.into()),
    }
}

// Each --native-tool process owns one root request. Pins and editors opened
// from one another remain interactive and may outlive the originating window.
static CHILD_TOOLS: std::sync::Mutex<Vec<std::thread::JoinHandle<()>>> =
    std::sync::Mutex::new(Vec::new());

fn open_child_tool(work: impl FnOnce() -> Res<()> + Send + 'static) -> Res<()> {
    let child = std::thread::Builder::new()
        .spawn(move || {
            if let Err(e) = work() {
                if !e.is_empty() {
                    let _ = report("Picarina", &e);
                }
            }
        })
        .map_err(|e| e.to_string())?;
    let mut tools = CHILD_TOOLS.lock().unwrap();
    tools.retain(|t| !t.is_finished());
    tools.push(child);
    Ok(())
}

#[no_mangle]
pub extern "C" fn pp_tool_run(send: extern "C" fn(*const u8, usize) -> i32) -> i32 {
    std::panic::catch_unwind(|| {
        let _ = bridge::SEND.set(send);
        let args: Vec<_> = std::env::args_os()
            .skip(2)
            .map(|s| s.to_string_lossy().into_owned())
            .collect();
        let result = run(&args);
        let mut status = match result {
            Ok(()) => 1,
            Err(e) if e.is_empty() => 1,
            Err(e) => {
                let _ = report("Picarina", &e);
                0
            }
        };
        loop {
            // Drop the lock before join: a child can open another window.
            let child = CHILD_TOOLS.lock().unwrap().pop();
            let Some(child) = child else { break };
            if child.join().is_err() {
                status = 0;
            }
        }
        status
    })
    .unwrap_or(0)
}
