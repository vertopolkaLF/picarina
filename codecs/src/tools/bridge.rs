//! Bounded, single-producer UI messages. See native/studio_ui.h for the wire layout.
//! The worker sleeps on a kernel event while Blood owns the shared payload.
use super::*;
use std::{
    ptr,
    sync::{
        atomic::{AtomicI32, Ordering},
        OnceLock,
    },
    time::Instant,
};
type Ipc = extern "C" fn(*const u8, usize) -> i32;
pub(super) static SEND: OnceLock<Ipc> = OnceLock::new();
const HEADER: usize = 40;
const MIB: usize = 1 << 20;
#[link(name = "kernel32")]
extern "system" {
    fn CreateFileMappingW(
        file: isize,
        attr: usize,
        protect: u32,
        high: u32,
        low: u32,
        name: *const u16,
    ) -> isize;
    fn MapViewOfFile(file: isize, access: u32, high: u32, low: u32, len: usize) -> *mut u8;
    fn UnmapViewOfFile(view: *mut u8) -> i32;
    fn CreateEventW(
        attr: *const std::ffi::c_void,
        manual: i32,
        initial: i32,
        name: *const u16,
    ) -> isize;
    fn OpenProcess(access: u32, inherit: i32, pid: u32) -> isize;
    fn CloseHandle(file: isize) -> i32;
    fn WaitForMultipleObjects(n: u32, handles: *const isize, all: i32, ms: u32) -> u32;
}
struct Handle(isize);
impl Drop for Handle {
    fn drop(&mut self) {
        if self.0 != 0 {
            unsafe {
                CloseHandle(self.0);
            }
        }
    }
}
struct View(*mut u8);
impl Drop for View {
    fn drop(&mut self) {
        unsafe {
            UnmapViewOfFile(self.0);
        }
    }
}

pub(super) fn mapped(h: isize, size: usize) -> Res<Vec<u8>> {
    if h <= 0 || size == 0 {
        return Err(loc::tr_tools_frame(crate::ui_lang()).into());
    }
    unsafe {
        let p = MapViewOfFile(h, 4, 0, 0, size);
        if p.is_null() {
            return Err(loc::tr_tools_open_frame(crate::ui_lang()).into());
        }
        let _handle = Handle(h);
        let view = View(p);
        // The selector owns BGRA. Convert while detaching the read-only
        // section so no second full-frame pass is needed.
        let src = std::slice::from_raw_parts(view.0, size);
        let mut rgba = vec![0; size];
        for (dest, pixel) in rgba.chunks_exact_mut(4).zip(src.chunks_exact(4)) {
            dest.copy_from_slice(&[pixel[2], pixel[1], pixel[0], pixel[3]]);
        }
        Ok(rgba)
    }
}
fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain([0]).collect()
}
fn snapshot(model: &mut Value, img: Option<&RgbaImage>) -> Res<Vec<u8>> {
    if model["kind"] != "card" {
        model["kind"] = json!("dialog");
        for (k, v) in [
            ("body", json!("")),
            ("title", json!("Picarina")),
            ("width", json!(580)),
            ("height", json!(460)),
            ("fields", json!([])),
            ("buttons", json!([])),
        ] {
            if model[k].is_null() {
                model[k] = v;
            }
        }
        if let Some(fields) = model["fields"].as_array_mut() {
            for f in fields {
                for key in ["label", "value"] {
                    if f[key].is_null() {
                        f[key] = json!("");
                    } else if !f[key].is_string() {
                        f[key] = json!(f[key].to_string())
                    }
                }
                if f["choices"].is_null() {
                    f["choices"] = json!([]);
                }
            }
        }
    }
    if let Some(img) = img.filter(|_| {
        !model["fields"]
            .as_array()
            .is_some_and(|f| f.iter().any(|v| v["kind"] == "history"))
    }) {
        model["pw"] = json!(img.width());
        model["ph"] = json!(img.height());
    }
    let data = serde_json::to_vec(model).map_err(|e| e.to_string())?;
    if data.len() > MIB {
        return Err(loc::tr_tools_model(crate::ui_lang()).into());
    }
    Ok(data)
}
fn publish(p: *mut u8, cap: usize, data: &[u8], img: Option<&RgbaImage>) -> Res<()> {
    let pixels = img.map_or(&[][..], |im| im.as_raw().as_slice());
    if data.len() + pixels.len() > cap || pixels.len() > 64 * MIB {
        return Err(loc::tr_tools_preview(crate::ui_lang()).into());
    }
    unsafe {
        ptr::write(p.add(4).cast(), data.len() as u32);
        ptr::write(p.add(8).cast(), pixels.len() as u32);
        ptr::copy_nonoverlapping(data.as_ptr(), p.add(HEADER), data.len());
        ptr::copy_nonoverlapping(pixels.as_ptr(), p.add(HEADER + data.len()), pixels.len());
    }
    Ok(())
}
pub(super) fn live(
    mut model: Value,
    img: Option<&RgbaImage>,
    mut update: impl FnMut(u32, Value) -> Res<Option<(Value, Option<RgbaImage>)>>,
) -> Res<(u32, Value)> {
    let bytes = snapshot(&mut model, img)?;
    let cap = if model["kind"] == "card" {
        bytes.len() + img.map_or(0, |im| im.len())
    } else {
        (5 * MIB).max(bytes.len() + img.map_or(0, |im| im.len()))
    };
    let guid = unsafe { windows::Win32::System::Com::CoCreateGuid() }.map_err(|e| e.to_string())?;
    let token = format!("{:032x}", guid.to_u128());
    let name = format!("Local\\Picarina.UI.{token}");
    let file = Handle(unsafe {
        CreateFileMappingW(-1, 0, 4, 0, (HEADER + cap) as u32, wide(&name).as_ptr())
    });
    let signal = Handle(unsafe {
        CreateEventW(
            std::ptr::null(),
            0,
            0,
            wide(&format!("{name}.reply")).as_ptr(),
        )
    });
    if file.0 == 0 || signal.0 == 0 {
        return Err(loc::tr_tools_create(crate::ui_lang()).into());
    }
    let p = unsafe { MapViewOfFile(file.0, 2, 0, 0, HEADER + cap) };
    if p.is_null() {
        return Err(loc::tr_tools_map(crate::ui_lang()).into());
    }
    let _view = View(p);
    let (client, reply) = unsafe {
        ptr::write(p.cast(), 0x32554950u32);
        (
            &*p.add(12).cast::<AtomicI32>(),
            &*p.add(16).cast::<AtomicI32>(),
        )
    };
    publish(p, cap, &bytes, img)?;
    reply.store(0, Ordering::Release);
    let msg = format!("tool-ui\t{token}");
    if !SEND.get().is_some_and(|f| f(msg.as_ptr(), msg.len()) != 0) {
        // Standalone tools never start a tray or register shortcuts.
        app()?
            .args(["--tool-ui", &token])
            .spawn()
            .map_err(|e| e.to_string())?;
    }
    let start = Instant::now();
    let mut owner = Handle(0);
    loop {
        let code = reply.load(Ordering::Acquire);
        if code <= 0 {
            if owner.0 == 0 {
                let pid = client.load(Ordering::Acquire);
                if pid != 0 {
                    owner.0 = unsafe { OpenProcess(0x100000, 0, pid as u32) };
                }
                if owner.0 == 0 && start.elapsed().as_secs() > 12 {
                    return Err(String::new());
                }
            }
            let handles = [signal.0, owner.0];
            let wait = unsafe {
                WaitForMultipleObjects(
                    if owner.0 == 0 { 1 } else { 2 },
                    handles.as_ptr(),
                    0,
                    if owner.0 == 0 { 100 } else { u32::MAX },
                )
            };
            if wait != 0 && wait != 258 && reply.load(Ordering::Acquire) <= 0 {
                return Err(String::new());
            }
            continue;
        }
        let code = code as u32;
        if model["kind"] == "card" {
            return Ok((code, Value::Null));
        }
        let n = unsafe { p.add(4).cast::<u32>().read() } as usize;
        if n > MIB || n > cap {
            return Err(loc::tr_tools_reply(crate::ui_lang()).into());
        }
        let data = unsafe { std::slice::from_raw_parts(p.add(HEADER), n) };
        let value = if code == 30 {
            json!(String::from_utf8_lossy(data))
        } else {
            serde_json::from_slice(data).unwrap_or(Value::Null)
        };
        if code < 20 {
            return Ok((code, value));
        }
        let Some((mut next, preview)) = update(code, value.clone())? else {
            return Ok((code, value));
        };
        let out = snapshot(&mut next, preview.as_ref())?;
        publish(p, cap, &out, preview.as_ref())?;
        reply.store(-1, Ordering::Release);
    }
}
pub(super) fn dialog(mut model: Value, img: Option<&RgbaImage>) -> Res<(u32, Value)> {
    live(model.clone(), img, |code, values| {
        if code != 20 {
            return Ok(None);
        }
        if let Some(fields) = model["fields"].as_array_mut() {
            for (field, value) in fields
                .iter_mut()
                .zip(values.as_array().into_iter().flatten())
            {
                field["value"] = value.clone();
            }
        }
        Ok(Some((model.clone(), img.cloned())))
    })
}
pub(super) fn report(title: &str, text: &str) -> Res<()> {
    dialog(
        json!({"title":title,"body":text,"buttons":["OK"],"height":360}),
        None,
    )
    .map(|_| ())
}
