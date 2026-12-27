//! Physical-pixel capture and scrolling. Only the chosen viewport is retained
//! between samples, together with the output rows that have already matched.
use super::*;
use media::record::SessionBar;
use std::{
    os::windows::ffi::OsStrExt,
    time::{Duration, Instant},
};
#[repr(C)]
#[derive(Default, Copy, Clone)]
pub(super) struct Rect {
    pub x: i32,
    pub y: i32,
    pub w: u32,
    pub h: u32,
    pub window: isize,
}
extern "C" {
    fn tool_targets(
        kind: i32,
        active: isize,
        items: *mut Rect,
        labels: *mut u16,
        cap: u32,
        display: *const u16,
        primary: *const u16,
    ) -> u32;
    fn tool_grab(r: *const Rect, cursor: i32, dst: *mut u8) -> i32;
    fn tool_scroll_target(x: i32, y: i32) -> isize;
    fn tool_scroll(hwnd: isize, x: i32, y: i32, steps: i32) -> i32;
}
#[link(name = "kernel32")]
extern "system" {
    fn GetPrivateProfileStringW(
        section: *const u16,
        key: *const u16,
        default: *const u16,
        value: *mut u16,
        n: u32,
        path: *const u16,
    ) -> u32;
    fn WritePrivateProfileStringW(
        section: *const u16,
        key: *const u16,
        value: *const u16,
        path: *const u16,
    ) -> i32;
}
#[link(name = "user32")]
extern "system" {
    fn GetAsyncKeyState(key: i32) -> i16;
}
fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain([0]).collect()
}
fn last_region(save: Option<Rect>) -> Res<Rect> {
    let path: Vec<u16> = data_dir()
        .join("Capture.ini")
        .as_os_str()
        .encode_wide()
        .chain([0])
        .collect();
    let section = wide("Capture");
    let key = wide("LastRegion");
    if let Some(r) = save {
        let val = wide(&format!("{},{},{},{}", r.x, r.y, r.w, r.h));
        unsafe {
            WritePrivateProfileStringW(section.as_ptr(), key.as_ptr(), val.as_ptr(), path.as_ptr());
        }
        return Ok(r);
    }
    let mut buf = [0; 100];
    let n = unsafe {
        GetPrivateProfileStringW(
            section.as_ptr(),
            key.as_ptr(),
            std::ptr::null(),
            buf.as_mut_ptr(),
            100,
            path.as_ptr(),
        )
    };
    let text = String::from_utf16_lossy(&buf[..n as usize]);
    let v = text
        .split(',')
        .map(|s| s.parse::<i32>())
        .collect::<Result<Vec<_>, _>>()
        .map_err(|_| loc::tr_tools_area_first(crate::ui_lang()))?;
    if v.len() != 4 || v[2] <= 0 || v[3] <= 0 {
        return Err(loc::tr_tools_area_first(crate::ui_lang()).into());
    }
    Ok(Rect {
        x: v[0],
        y: v[1],
        w: v[2] as u32,
        h: v[3] as u32,
        window: 0,
    })
}
fn rect(frame: &Frame) -> Rect {
    Rect {
        x: frame.x,
        y: frame.y,
        w: frame.img.width(),
        h: frame.img.height(),
        window: 0,
    }
}
fn pixels(r: Rect, cursor: bool) -> Res<Frame> {
    let mut buf = vec![0; crate::rgba_len(r.w, r.h).ok_or(loc::tr_tools_size(crate::ui_lang()))?];
    if unsafe { tool_grab(&r, cursor as i32, buf.as_mut_ptr()) } == 0 {
        return Err(loc::tr_tools_outside(crate::ui_lang()).into());
    }
    Ok(Frame {
        x: r.x,
        y: r.y,
        img: RgbaImage::from_raw(r.w, r.h, buf).unwrap(),
        action: 0,
    })
}
fn pick_region(kind: i32, fg: isize, choose: bool) -> Res<Rect> {
    let lang = crate::ui_lang();
    select_target(
        kind,
        fg,
        choose.then(|| (loc::tr_tools_covered(lang), loc::tr_tools_capture(lang))),
    )
}

pub(super) fn recording_window() -> Res<Rect> {
    let lang = crate::ui_lang();
    let r = select_target(
        2,
        0,
        Some((loc::tr_tools_window_hint(lang), loc::tr_dialog_choose(lang))),
    )?;
    if r.window == 0 {
        return Err(loc::tr_tools_closed(crate::ui_lang()).into());
    }
    Ok(r)
}

pub(super) fn select_target(kind: i32, fg: isize, prompt: Option<(&str, &str)>) -> Res<Rect> {
    let lang = crate::ui_lang();
    let mut rects = vec![Rect::default(); 512];
    let mut names = vec![0u16; 512 * 256];
    let display = wide(loc::tr_tools_display(lang));
    let primary = wide(loc::tr_tools_primary(lang));
    let n = unsafe {
        tool_targets(
            kind,
            fg,
            rects.as_mut_ptr(),
            names.as_mut_ptr(),
            512,
            display.as_ptr(),
            primary.as_ptr(),
        )
    } as usize;
    if n == 0 {
        return Err(loc::tr_tools_no_target(lang).into());
    }
    let Some((body, action)) = prompt else {
        return Ok(rects[0]);
    };
    let names = names
        .chunks_exact(256)
        .take(n)
        .map(|s| String::from_utf16_lossy(&s[..s.iter().position(|v| *v == 0).unwrap_or(256)]))
        .collect::<Vec<_>>();
    let title = if kind == 1 {
        loc::tr_tools_monitor(lang)
    } else {
        loc::tr_tools_window(lang)
    };
    let height = 150 + if body.is_empty() { 0 } else { 44 } + 44 * n.min(8);
    let (code, val) = dialog(
        json!({
            "title": title, "height": height, "body": body,
            "fields": [{"kind": "targets", "choices": names, "value": "0"}],
            "buttons": [loc::tr_tools_cancel(lang), action]
        }),
        None,
    )?;
    if code != 11 {
        return Err(String::new());
    }
    let i = val[0]
        .as_str()
        .and_then(|s| s.parse::<usize>().ok())
        .filter(|i| *i < n)
        .ok_or(loc::tr_tools_target(lang))?;
    Ok(rects[i])
}
fn input(key: &str, n: impl ToString) -> Value {
    json!({"kind":"input","label":key,"value":n.to_string()})
}
fn number<T: std::str::FromStr>(v: &Value) -> Res<T> {
    v.as_str()
        .unwrap_or("")
        .parse()
        .map_err(|_| loc::tr_tools_number(crate::ui_lang()).into())
}
fn countdown(s: u64) -> Res<()> {
    let start = Instant::now();
    while start.elapsed() < Duration::from_secs(s.clamp(1, 300)) {
        if unsafe { GetAsyncKeyState(27) } < 0 {
            return Err(String::new());
        }
        std::thread::sleep(Duration::from_millis(40));
    }
    Ok(())
}
pub(super) fn get(cmd: &str, foreground: isize, prefs: &Value) -> Res<Frame> {
    let lang = crate::ui_lang();
    let r = match cmd {
        "windows" | "window" => pick_region(2, foreground, cmd == "windows")?,
        "monitors" | "monitor" => pick_region(1, 0, cmd == "monitors")?,
        "desktop" | "annotate" => pick_region(0, 0, false)?,
        "last" => last_region(None)?,
        "custom" => {
            let old = last_region(None).or_else(|_| pick_region(1, 0, false))?;
            let fields = vec![
                number_field(
                    loc::tr_tools_left(lang),
                    old.x,
                    i32::MIN..=i32::MAX,
                    1,
                    loc::tr_settings_common_unit_px(lang),
                ),
                number_field(
                    loc::tr_tools_top(lang),
                    old.y,
                    i32::MIN..=i32::MAX,
                    1,
                    loc::tr_settings_common_unit_px(lang),
                ),
                number_field(
                    loc::tr_tools_width(lang),
                    old.w,
                    1..=i32::MAX,
                    1,
                    loc::tr_settings_common_unit_px(lang),
                ),
                number_field(
                    loc::tr_tools_height(lang),
                    old.h,
                    1..=i32::MAX,
                    1,
                    loc::tr_settings_common_unit_px(lang),
                ),
            ];
            let (c, v) = dialog(
                json!({"title":loc::tr_tools_custom(lang),"fields":fields,"height":412,"buttons":[loc::tr_tools_cancel(lang),loc::tr_tools_capture(lang)]}),
                None,
            )?;
            if c != 11 {
                return Err(String::new());
            }
            Rect {
                x: number(&v[0])?,
                y: number(&v[1])?,
                w: number(&v[2])?,
                h: number(&v[3])?,
                window: 0,
            }
        }
        "file" => return Ok(load(&pick(IMAGES)?)?.into()),
        "clipboard" => return Ok(clipboard_image()?.into()),
        "scroll" | "scroll-up" => {
            return scroll(prefs, cmd == "scroll-up" || prefs["ReverseScroll"] == true)
        }
        "delay3" => {
            countdown(3)?;
            return grab(0);
        }
        "delay" => {
            let (c, v) = dialog(
                json!({"title":loc::tr_tools_delayed(lang),"body":loc::tr_tools_switch(lang),"height":338,"fields":[{"kind":"choice","value":"0","label":loc::tr_tools_capture(lang),"choices":[loc::tr_tools_area(lang),loc::tr_tools_active_monitor(lang),loc::tr_tools_active_window(lang),loc::tr_tools_all(lang),loc::tr_tools_last(lang)]},number_field(loc::tr_tools_seconds(lang),3,1..=300,1,loc::tr_settings_common_unit_s(lang))],"buttons":[loc::tr_tools_cancel(lang),loc::tr_tools_start(lang)]}),
                None,
            )?;
            if c != 11 {
                return Err(String::new());
            }
            let command = ["area", "monitor", "window", "desktop", "last"]
                .get(number::<usize>(&v[0])?)
                .ok_or(loc::tr_tools_bad_source(lang))?;
            countdown(number(&v[1])?)?;
            return get(command, 0, prefs);
        }
        _ => {
            return grab(match cmd {
                "color" => 1,
                "capture-edit" => 5,
                "ocr" => 6,
                "qr" => 7,
                "capture-pin" => 8,
                _ => 0,
            })
        }
    };
    let frame = pixels(r, prefs["Cursor"] == true)?;
    if matches!(cmd, "custom" | "window" | "windows") {
        last_region(Some(r))?;
    }
    Ok(frame)
}
pub(super) fn auto(prefs: &Value, fg: isize) -> Res<()> {
    let lang = crate::ui_lang();
    let bar = SessionBar::new("auto");
    if bar.existing() {
        return Ok(());
    }
    let mut prefs = prefs.clone();
    let (code, v) = dialog(
        json!({"title":loc::tr_tools_auto(lang),"height":416,"buttons":[loc::tr_tools_cancel(lang),loc::tr_tools_start(lang)],"fields":[{"kind":"choice","label":loc::tr_tools_source(lang),"value":"0","choices":[loc::tr_tools_area(lang),loc::tr_tools_active_monitor(lang),loc::tr_tools_all(lang),loc::tr_tools_last(lang),loc::tr_tools_active_window(lang)]},number_field(loc::tr_tools_count_label(lang),prefs["AutoCount"].as_u64().unwrap_or(10),1..=10000,1,""),number_field(loc::tr_tools_interval(lang),prefs["Interval"].as_u64().unwrap_or(5),1..=86400,1,loc::tr_settings_common_unit_s(lang)),input(loc::tr_tools_folder(lang),prefs["Folder"].as_str().unwrap_or(""))]}),
        None,
    )?;
    if code != 11 {
        return Ok(());
    }
    let n = number::<usize>(&v[1])?.clamp(1, 10000);
    let interval = number::<u64>(&v[2])?.clamp(1, 86400) * 1000;
    if !Path::new(v[3].as_str().unwrap_or("")).is_absolute() {
        return Err(loc::tr_tools_full_path(lang).into());
    }
    prefs["Folder"] = v[3].clone();
    let first = get(
        ["area", "monitor", "desktop", "last", "window"]
            .get(number::<usize>(&v[0])?)
            .ok_or(loc::tr_tools_source_invalid(lang))?,
        fg,
        &prefs,
    )?;
    if first.action != 0 {
        return workflow(first, "area", &prefs, None);
    }
    let r = rect(&first);
    let pattern = prefs["Pattern"]
        .as_str()
        .unwrap_or("Screenshot {n}")
        .to_owned();
    bar.run(r, false, move |state| {
        for i in 1..=n {
            if state.is_stopped() {
                break;
            }
            let next;
            let img = if i == 1 {
                &first.img
            } else {
                next = pixels(r, prefs["Cursor"] == true)?;
                &next.img
            };
            prefs["Pattern"] = json!(pattern.replace("{n}", &format!("{i:03}")));
            save(img, &prefs)?;
            state.say(loc::tr_tools_progress(lang, &i.to_string(), &n.to_string()));
            if i < n {
                state.wait_ms(interval)
            }
        }
        Ok(())
    })?;
    Ok(())
}
// Ignore pixels that stayed fixed at zero offset. Sticky headers and footers
// otherwise outvote moving content. Score longer overlaps higher on ties.
fn overlap(old: &RgbaImage, new: &RgbaImage) -> Res<(usize, usize)> {
    let (w, h) = (old.width() as usize, old.height() as usize);
    if old.dimensions() != new.dimensions() || w < 12 || h < 24 {
        return Err(loc::tr_tools_larger(crate::ui_lang()).into());
    }
    let diff = |i: usize, j: usize| -> u32 {
        (0..3)
            .map(|c| old.as_raw()[4 * i + c].abs_diff(new.as_raw()[4 * j + c]) as u32)
            .sum()
    };
    let mut rows = vec![vec![]; h];
    let (mut first, mut last, mut count) = (h, 0, 0);
    let dx = (w / 108).max(1);
    for (y, row) in rows.iter_mut().enumerate() {
        for x in (w / 32..w - w / 32).step_by(dx) {
            let j = y * w + x;
            if diff(j, j) > 36 {
                row.push(j)
            }
        }
        if row.len() >= (w / dx / 80).max(1) {
            first = first.min(y);
            last = y;
            count += row.len()
        }
    }
    if count < (h / 32).max(12) {
        return Ok((0, 0));
    }
    let span = last - first + 1;
    let min = (span / 10).max(8);
    let dy = (span / 128).max(1);
    let mut best = None;
    let mut score = 0.;
    if span >= 2 * min {
        for offset in 1..=span - min {
            let (mut good, mut bad, mut lines) = (0, 0, 0);
            for y in (first..=last - offset).step_by(dy) {
                let before = good;
                for &i in &rows[y] {
                    if diff(i + offset * w, i) <= 24 {
                        good += 1
                    } else {
                        bad += 1
                    }
                }
                if good > before {
                    lines += 1
                }
                if bad > 120 && bad > good * 3 && y > first + min {
                    break;
                }
            }
            if lines < 5.min(min / 2) || good < (count / (dy * 35)).max(12) {
                continue;
            }
            let q = good as f64 / (good + bad) as f64;
            let rank = q * ((span - offset) as f64 / span as f64).sqrt();
            if q >= 0.81 && rank > score {
                score = rank;
                best = Some((offset, h - last - 1))
            }
        }
    }
    best.ok_or(loc::tr_tools_mismatch(crate::ui_lang()).into())
}
fn scroll(prefs: &Value, reverse: bool) -> Res<Frame> {
    let bar = SessionBar::new("scroll");
    if bar.existing() {
        return Err(String::new());
    }
    let mut first = grab(2)?;
    if first.action != 0 {
        return Ok(first);
    }
    let r = rect(&first);
    let (x, y) = (r.x + r.w as i32 / 2, r.y + r.h as i32 / 2);
    let target = unsafe { tool_scroll_target(x, y) };
    let manual = prefs["ManualScroll"] == true;
    let step = prefs["ScrollStep"].as_i64().unwrap_or(3).clamp(1, 20) as i32
        * if reverse { 1 } else { -1 };
    let delay = prefs["ScrollDelay"]
        .as_u64()
        .unwrap_or(450)
        .clamp(100, 5000);
    let max = prefs["ScrollLimit"]
        .as_u64()
        .unwrap_or(30000)
        .min(65535)
        .min(64 * 1024 * 1024 / r.w as u64) as usize;
    if max <= r.h as usize || r.w < 12 || r.h < 24 {
        return Err(loc::tr_tools_scroll_limit(crate::ui_lang()).into());
    }
    let (tx, rx) = std::sync::mpsc::channel();
    let ok = bar.run(r, false, move |state| {
        if reverse {
            image::imageops::flip_vertical_in_place(&mut first.img)
        }
        let mut old = first.img;
        let mut out = old.as_raw().clone();
        let stride = r.w as usize * 4;
        let mut still = 0;
        let mut missed = false;
        while !state.is_stopped() && out.len() / stride < max {
            state.say(format!(
                "{}   {} px",
                if manual {
                    loc::tr_tools_manual(crate::ui_lang())
                } else {
                    loc::tr_tools_scrolling(crate::ui_lang())
                },
                out.len() / stride
            ));
            if !manual && !missed && unsafe { tool_scroll(target, x, y, step) } == 0 {
                return Err(loc::tr_tools_blocked(crate::ui_lang()).into());
            }
            state.wait_ms(delay);
            if state.is_stopped() {
                break;
            }
            let mut next = pixels(r, false)?.img;
            if reverse {
                image::imageops::flip_vertical_in_place(&mut next)
            }
            match overlap(&old, &next) {
                Ok((0, _)) => {
                    still += 1;
                    if !manual && still >= 2 {
                        break;
                    }
                }
                Ok((delta, footer)) => {
                    let add = delta.min(max - out.len() / stride);
                    out.truncate(out.len() - footer * stride);
                    let start = (r.h as usize - footer - delta) * stride;
                    out.extend_from_slice(&next.as_raw()[start..start + add * stride]);
                    out.extend_from_slice(&next.as_raw()[next.len() - footer * stride..]);
                    old = next;
                    still = 0;
                    missed = false;
                }
                Err(_) if !missed => missed = true,
                Err(e) => {
                    if out.len() == r.h as usize * stride {
                        return Err(e);
                    }
                    break;
                }
            }
        }
        if out.len() == r.h as usize * stride {
            return Err(loc::tr_tools_no_scroll(crate::ui_lang()).into());
        }
        let mut img = RgbaImage::from_raw(r.w, (out.len() / stride) as u32, out).unwrap();
        if reverse {
            image::imageops::flip_vertical_in_place(&mut img)
        }
        tx.send(img).map_err(|e| e.to_string())?;
        Ok(())
    })?;
    if !ok {
        return Err(String::new());
    }
    Ok(Frame {
        x: r.x,
        y: r.y,
        img: rx.recv().map_err(|e| e.to_string())?,
        action: 0,
    })
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn scroll_matches_only_moving_rows() {
        let draw = |offset: u32| {
            RgbaImage::from_fn(200, 160, |x, y| {
                let k = if x < 35 || y < 14 || y >= 152 {
                    y
                } else {
                    y + offset
                };
                image::Rgba([(k * 71 + x) as u8, (x * k) as u8, (k * 27) as u8, 255])
            })
        };
        let a = draw(0);
        let b = draw(37);
        assert_eq!(overlap(&a, &a).unwrap(), (0, 0));
        assert_eq!(overlap(&a, &b).unwrap(), (37, 8));
        let mut up = image::imageops::flip_vertical(&b);
        let prior = image::imageops::flip_vertical(&a);
        assert_eq!(overlap(&up, &prior).unwrap(), (37, 14));
        up.fill(255);
        assert!(overlap(&a, &up).is_err());
    }
}
