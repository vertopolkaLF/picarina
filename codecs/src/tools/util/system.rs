use super::*;
use std::{
    collections::{HashMap, HashSet},
    os::windows::ffi::OsStrExt,
    time::Instant,
};
#[repr(C)]
#[derive(Default)]
struct Saved {
    rect: [i32; 4],
    pid: u32,
    thread: u32,
    style: isize,
}
#[repr(C)]
struct WindowInfo {
    title: [u16; 512],
    class_name: [u16; 256],
    x: i32,
    y: i32,
    width: i32,
    height: i32,
    handle: usize,
    pid: u32,
    thread: u32,
    style: u32,
    ex_style: u32,
}
impl Default for WindowInfo {
    fn default() -> Self {
        Self {
            title: [0; 512],
            class_name: [0; 256],
            x: 0,
            y: 0,
            width: 0,
            height: 0,
            handle: 0,
            pid: 0,
            thread: 0,
            style: 0,
            ex_style: 0,
        }
    }
}
extern "C" {
    fn tool_describe(w: isize, out: *mut WindowInfo) -> i32;
    fn tool_border(w: isize, mode: i32, saved: *mut Saved) -> i32;
    fn tool_network(values: *mut u64, labels: *mut u16, n: u32) -> u32;
    fn tool_metadata(path: *const u16, out: *mut u16, n: usize);
}
fn text(buf: &[u16]) -> String {
    String::from_utf16_lossy(&buf[..buf.iter().position(|n| *n == 0).unwrap_or(buf.len())])
}
fn format_window_info(info: &WindowInfo, lang: UiLang) -> String {
    let title = text(&info.title);
    let class_name = text(&info.class_name);
    let x = info.x.to_string();
    let y = info.y.to_string();
    let width = info.width.to_string();
    let height = info.height.to_string();
    let handle = format!("{:0width$X}", info.handle, width = std::mem::size_of::<usize>() * 2);
    let pid = info.pid.to_string();
    let thread = info.thread.to_string();
    let style = format!("{:08X}", info.style);
    let ex_style = format!("{:08X}", info.ex_style);
    tr_util_inspect_report(
        lang,
        &class_name,
        &ex_style,
        &handle,
        &height,
        &pid,
        &style,
        &thread,
        &title,
        &width,
        &x,
        &y,
    )
}
struct Restore(isize, Saved);
impl Drop for Restore {
    fn drop(&mut self) {
        unsafe {
            tool_border(self.0, 0, &mut self.1);
        }
    }
}
fn borderless(w: isize) -> Res<()> {
    let lang = ui_lang();
    let v = ask(
        tr_util_borderless_title(lang),
        vec![json!({"kind":"switch","label":tr_util_borderless_fill_monitor(lang),"value":"false"})],
        tr_util_action_apply(lang),
    )?;
    let mut state = Saved::default();
    if unsafe { tool_border(w, if v[0] == "true" { 2 } else { 1 }, &mut state) } == 0 {
        return Err(tr_util_borderless_error_cannot_change(lang).into());
    }
    let _guard = Restore(w, state);
    dialog(
        json!({
            "title": tr_util_borderless_title(lang),
            "body": tr_util_borderless_restore_hint(lang),
            "buttons": [tr_util_action_restore(lang)],
            "height": 250
        }),
        None,
    )?;
    Ok(())
}
fn network() -> Res<()> {
    let lang = ui_lang();
    let mut prev = HashMap::new();
    let mut stamp = Instant::now();
    let mut update = || {
        let mut stats = [0u64; 256];
        let mut names = vec![0; 256 * 128];
        let n = unsafe { tool_network(stats.as_mut_ptr(), names.as_mut_ptr(), 128) } as usize;
        let elapsed = stamp.elapsed().as_secs_f64().max(0.05);
        stamp = Instant::now();
        let mut rows = vec![];
        for i in 0..n {
            let name = text(&names[i * 256..(i + 1) * 256]);
            let pair = (stats[2 * i], stats[2 * i + 1]);
            let (a, b) = prev.insert(name.clone(), pair).unwrap_or(pair);
            let rate = |v: u64| v as f64 / elapsed / 1024.;
            let received = format!("{:.1}", rate(pair.0.saturating_sub(a)));
            let sent = format!("{:.1}", rate(pair.1.saturating_sub(b)));
            rows.push(tr_util_network_rates(lang, &name, &received, &sent));
        }
        json!({
            "title": tr_util_network_title(lang),
            "body": if rows.is_empty() {
                tr_util_network_unavailable(lang).to_string()
            } else {
                rows.join("\n\n")
            },
            "interval": 1000,
            "width": 630,
            "height": 440,
            "buttons": [tr_util_action_close(lang)]
        })
    };
    live(update(), None, |_, _| Ok(Some((update(), None))))?;
    Ok(())
}
fn watch(prefs: &Value) -> Res<()> {
    let lang = ui_lang();
    let src = pick_folder()?;
    let values = ask(
        tr_util_watch_title(lang),
        vec![
            entry(tr_util_watch_output_folder(lang), src.join("Processed").display()),
            choose(tr_util_batch_format(lang), FORMATS, 0),
        ],
        tr_util_action_start(lang),
    )?;
    let dir = PathBuf::from(values[0].as_str().unwrap_or(""));
    if !dir.is_absolute() {
        return Err(tr_util_watch_error_absolute_path(lang).into());
    }
    fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    if src.canonicalize().ok() == dir.canonicalize().ok() {
        return Err(tr_util_watch_error_separate_folder(lang).into());
    }
    let ext = item(&values[1], FORMATS)?;
    let list = || -> Res<HashSet<PathBuf>> {
        Ok(fs::read_dir(&src)
            .map_err(|e| e.to_string())?
            .flatten()
            .map(|e| e.path())
            .filter(|p| {
                p.is_file()
                    && p.extension().and_then(|s| s.to_str()).is_some_and(|s| {
                        FORMATS.contains(&s.to_ascii_lowercase().as_str())
                            || matches!(
                                s.to_ascii_lowercase().as_str(),
                                "jpeg" | "tif" | "svg" | "heic" | "heif"
                            )
                    })
            })
            .collect())
    };
    let mut known = list()?;
    let mut pending = HashMap::new();
    let mut status = tr_util_watch_waiting(lang).to_string();
    let model = |msg: &str| {
        json!({
            "title": tr_util_watch_title(lang),
            "body": format!("{}\n\n{msg}", src.display()),
            "interval": 800,
            "buttons": [tr_util_action_stop(lang)],
            "height": 360
        })
    };
    live(model(&status), None, |_, _| {
        let current = list()?;
        for path in current.difference(&known) {
            pending.insert(path.clone(), (0u64, 0u32));
        }
        known = current;
        pending.retain(|path, (prev, attempts)| {
            let Ok(meta) = path.metadata() else {
                return false;
            };
            *attempts += 1;
            if *prev != meta.len() {
                *prev = meta.len();
                return true;
            }
            let process = || -> Res<PathBuf> {
                use std::os::windows::fs::OpenOptionsExt;
                let guard = fs::OpenOptions::new()
                    .read(true)
                    .share_mode(1)
                    .open(path)
                    .map_err(|e| e.to_string())?;
                let img = load(path)?;
                drop(guard);
                let bytes =
                    storage::encode(&img, ext, prefs["Quality"].as_i64().unwrap_or(92) as i32)?;
                unique(
                    &dir,
                    &path.file_stem().unwrap_or_default().to_string_lossy(),
                    ext,
                    &bytes,
                )
            };
            match process() {
                Ok(out) => status = tr_util_status_saved_path(lang, &out.display().to_string()),
                Err(_) if *attempts < 10 => return true,
                Err(e) => status = format!("{}   {e}", path.display()),
            }
            false
        });
        Ok(Some((model(&status), None)))
    })?;
    Ok(())
}
pub(super) fn run(cmd: &str, prefs: &Value, fg: isize) -> Res<()> {
    let lang = ui_lang();
    match cmd {
        "metadata" => {
            let path = pick(&all_files_filter(lang))?;
            let wide = path
                .as_os_str()
                .encode_wide()
                .chain([0])
                .collect::<Vec<_>>();
            let mut buf = vec![0; 65536];
            unsafe {
                tool_metadata(wide.as_ptr(), buf.as_mut_ptr(), buf.len());
            }
            let properties = text(&buf);
            let body = if properties.is_empty() {
                tr_util_metadata_unavailable(lang)
            } else {
                &properties
            };
            output(
                tr_util_metadata_title(lang),
                &format!("{}\n\n{body}", path.display()),
            )
        }
        "inspect" | "borderless" => {
            let action = if cmd == "inspect" {
                tr_util_inspect_action(lang)
            } else {
                tr_util_borderless_title(lang)
            };
            let target = capture::select_target(2, fg, Some(("", action)))?;
            if cmd == "borderless" {
                return borderless(target.window);
            }
            let mut info = WindowInfo::default();
            if unsafe { tool_describe(target.window, &mut info) } <= 0 {
                return Err(tr_util_inspect_error_unavailable(lang).into());
            }
            output(tr_util_inspect_title(lang), &format_window_info(&info, lang))
        }
        "monitor-test" => {
            let r = capture::select_target(1, fg, Some(("", tr_util_action_start(lang))))?;
            dialog(
                json!({"panel":3,"title":tr_util_monitor_test_title(lang),"px":r.x,"py":r.y,"rw":r.w,"rh":r.h,"overlay":{}}),
                None,
            )?;
            Ok(())
        }
        "network" => network(),
        "watch" => watch(prefs),
        _ => Err(tr_util_error_unknown_tool(lang).into()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn put_wide<const N: usize>(dst: &mut [u16; N], s: &str) {
        for (slot, unit) in dst.iter_mut().zip(s.encode_utf16()) {
            *slot = unit;
        }
    }

    #[test]
    fn window_info_report_en_ru_unicode_and_negative_coords() {
        let mut info = WindowInfo {
            x: -1920,
            y: -48,
            width: 2560,
            height: 1440,
            handle: 0x0000_0000_0012_34AB,
            pid: 4242,
            thread: 8484,
            style: 0x14CF_0000,
            ex_style: 0x0000_0100,
            ..WindowInfo::default()
        };
        put_wide(&mut info.title, "Документ — Привет 🚀");
        put_wide(&mut info.class_name, "PicarinaTestClass_Ω");

        let en = format_window_info(&info, UiLang::En);
        assert_eq!(
            en,
            "Документ — Привет 🚀\n\nClass   PicarinaTestClass_Ω\nPosition   -1920, -48\nSize   2560 x 1440 px\nWindow   00000000001234AB\nProcess   4242\nThread   8484\nStyle   0x14CF0000\nExtended style   0x00000100"
        );

        let ru = format_window_info(&info, UiLang::Ru);
        assert_eq!(
            ru,
            "Документ — Привет 🚀\n\nКласс   PicarinaTestClass_Ω\nПозиция   -1920, -48\nРазмер   2560 x 1440 пикс.\nОкно   00000000001234AB\nПроцесс   4242\nПоток   8484\nСтиль   0x14CF0000\nРасширенный стиль   0x00000100"
        );

        // Null/invalid HWND must fail safely without inspecting any real user window.
        let mut empty = WindowInfo::default();
        assert_eq!(unsafe { tool_describe(0, &mut empty) }, 0);
    }
}
