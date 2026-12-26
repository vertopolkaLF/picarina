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
extern "C" {
    fn tool_describe(w: isize, out: *mut u16, n: usize) -> i32;
    fn tool_border(w: isize, mode: i32, saved: *mut Saved) -> i32;
    fn tool_network(values: *mut u64, labels: *mut u16, n: u32) -> u32;
    fn tool_metadata(path: *const u16, out: *mut u16, n: usize);
}
fn text(buf: &[u16]) -> String {
    String::from_utf16_lossy(&buf[..buf.iter().position(|n| *n == 0).unwrap_or(buf.len())])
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
    let v = ask(
        "Borderless window",
        vec![json!({"kind":"switch","label":"Fill the current monitor","value":"false"})],
        "Apply",
    )?;
    let mut state = Saved::default();
    if unsafe { tool_border(w, if v[0] == "true" { 2 } else { 1 }, &mut state) } == 0 {
        return Err("Cannot change this window.".into());
    }
    let _guard = Restore(w, state);
    dialog(
        json!({"title":"Borderless window","body":"Close this panel to restore the window.","buttons":["Restore"],"height":250}),
        None,
    )?;
    Ok(())
}
fn network() -> Res<()> {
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
            rows.push(format!(
                "{name}\nReceived   {:.1} KiB/s      Sent   {:.1} KiB/s",
                rate(pair.0.saturating_sub(a)),
                rate(pair.1.saturating_sub(b))
            ));
        }
        json!({"title":"Network monitor","body":rows.join("\n\n"),"interval":1000,"width":630,"height":440,"buttons":["Close"]})
    };
    live(update(), None, |_, _| Ok(Some((update(), None))))?;
    Ok(())
}
fn watch(prefs: &Value) -> Res<()> {
    let src = pick_folder()?;
    let values = ask(
        "Watch folder",
        vec![
            entry("Output folder", src.join("Processed").display()),
            choose("Format", FORMATS, 0),
        ],
        "Start",
    )?;
    let dir = PathBuf::from(values[0].as_str().unwrap_or(""));
    if !dir.is_absolute() {
        return Err("Choose an absolute output path.".into());
    }
    fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    if src.canonicalize().ok() == dir.canonicalize().ok() {
        return Err("Use a separate output folder.".into());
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
    let mut status = "Waiting for new images".to_string();
    let model = |msg: &str| json!({"title":"Watch folder","body":format!("{}\n\n{msg}",src.display()),"interval":800,"buttons":["Stop"],"height":360});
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
                Ok(out) => status = format!("Saved {}", out.display()),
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
    match cmd {
        "metadata" => {
            let path = pick(ALL)?;
            let wide = path
                .as_os_str()
                .encode_wide()
                .chain([0])
                .collect::<Vec<_>>();
            let mut buf = vec![0; 65536];
            unsafe {
                tool_metadata(wide.as_ptr(), buf.as_mut_ptr(), buf.len());
            }
            output(
                "File metadata",
                &format!("{}\n\n{}", path.display(), text(&buf)),
            )
        }
        "inspect" | "borderless" => {
            let target = capture::pick_region(2, fg, true)?;
            if cmd == "borderless" {
                return borderless(target.window);
            }
            let mut buf = vec![0; 2048];
            if unsafe { tool_describe(target.window, buf.as_mut_ptr(), buf.len()) } <= 0 {
                return Err("This window is no longer available.".into());
            }
            output("Window information", &text(&buf))
        }
        "monitor-test" => {
            let r = capture::pick_region(1, fg, true)?;
            dialog(
                json!({"panel":3,"title":"Monitor test","px":r.x,"py":r.y,"rw":r.w,"rh":r.h,"overlay":{}}),
                None,
            )?;
            Ok(())
        }
        "network" => network(),
        "watch" => watch(prefs),
        _ => Err("Unknown tool".into()),
    }
}
