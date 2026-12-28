//! The area selector owns the Windows DIB and UI. Keep an ordinary Studio
//! document in the codec DLL only for the lifetime of an annotated capture.
use super::*;
use std::{ffi::c_void, mem::size_of, panic::catch_unwind, ptr, slice, sync::OnceLock};

mod catalog;
#[cfg(test)]
mod tests;

// ABI shared with native/markup.h. Coordinates are physical, relative to the
// virtual desktop. The caller retains no Rust references across a message.
#[repr(C)]
pub struct Event {
    session: *mut c_void,
    pixels: *mut u8,
    text: *const u16,
    length: u32,
    width: u32,
    height: u32,
    russian: u32,
    op: u32,
    x: i32,
    y: i32,
    flags: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct Property {
    field: u32,
    kind: u32,
    value: i32,
    low: i32,
    high: i32,
    label: [u16; 48],
}

#[repr(C)]
pub struct Feedback {
    dirty: [i32; 4],
    bounds: [i32; 4],
    grips: [[i32; 2]; 8],
    grip_count: u32,
    tool: u32,
    selected: u32,
    drawing: u32,
    can_undo: u32,
    can_redo: u32,
    clone_ready: u32,
    source: [i32; 2],
    count: u32,
    props: [Property; 10],
    error: [u16; 192],
    edit: u32,
    text: [u16; 4097],
}

const RELEASE: u32 = 0;
const TOOL: u32 = 1;
const DOWN: u32 = 2;
const MOVE: u32 = 3;
const UP: u32 = 4;
const CANCEL: u32 = 5;
const KEY: u32 = 6;
const PROPERTY: u32 = 7;
const TEXT: u32 = 8;
const EDIT: u32 = 9;
const REMOVE: u32 = 10;

fn wide<const N: usize>(s: &str) -> [u16; N] {
    let mut out = [0; N];
    for (p, v) in out[..N - 1].iter_mut().zip(s.encode_utf16()) {
        *p = v;
    }
    out
}

struct Markup {
    editor: Editor<'static>,
    render: render::Overlay,
    new_text: bool,
    last: (f64, f64),
    started_with_ctrl: bool,
    redo: Vec<Document>,
}

impl Markup {
    fn new(src: &[u8], w: u32, h: u32, lang: UiLang, prefs: &Value) -> Self {
        let mut frame = RgbaImage::new(w, h);
        for (dst, px) in frame.chunks_exact_mut(4).zip(src.chunks_exact(4)) {
            dst.copy_from_slice(&[px[2], px[1], px[0], 255]);
        }
        // Capture uses the host's fixed set of shortcuts and no file/workflow
        // actions. Copy the configured brush into the shared editor defaults.
        let mut editor = make_editor_with_lang(
            Document::new(frame),
            String::new(),
            "capture",
            &Value::Null,
            lang,
        );
        if let Some(color) = prefs["Color"].as_str() {
            editor.defaults = (0..TOOLS.len()).map(|k| Layer::new(k, color)).collect();
        }
        editor.view.w = w;
        editor.view.h = h;
        editor.view.scale = 1.;
        Self {
            editor,
            render: Default::default(),
            new_text: false,
            last: (0., 0.),
            started_with_ctrl: false,
            redo: vec![],
        }
    }

    fn rollback(&mut self) {
        let tab = self.editor.tab_mut();
        if let Some(old) = tab.undo.pop() {
            tab.doc = old;
            tab.redo = std::mem::take(&mut self.redo);
        }
        tab.selected = None;
    }

    fn cancel(&mut self) {
        use surface::Drag::*;
        let ed = &mut self.editor;
        if self.new_text
            || matches!(
                ed.drag,
                Some(Draw | Move(_, _, true) | Resize(_, _, _, _, true))
            )
        {
            self.rollback();
        } else if ed.drag.is_some() {
            ed.tab_mut().redo = std::mem::take(&mut self.redo);
        }
        let ed = &mut self.editor;
        ed.drag = None;
        ed.tab_mut().selected = None;
        ed.clone_at = None;
        self.new_text = false;
    }

    fn property(&mut self, index: usize, value: i32) -> Res<()> {
        let ed = &mut self.editor;
        let Some(field) = ed.fields.get(index) else {
            return Ok(());
        };
        use ui::PropertyKey::*;
        let next = match field.key {
            Some(Color | Fill) => format!("#{:06X}", value & 0xffffff),
            Some(Bold | Filled | DoubleArrow) => (value != 0).to_string(),
            Some(Text) | None => return Ok(()),
            _ => value.to_string(),
        };
        let mut values: Vec<_> = ed.fields.iter().map(|f| f.field["value"].clone()).collect();
        values[index] = json!(next);
        ed.inspect(&Value::Array(values), None)
    }

    fn input(&mut self, ev: &Event, text: &str, out: &mut Feedback) -> Res<bool> {
        let pos = (ev.x as f64, ev.y as f64);
        let ed = &mut self.editor;
        let flags = ev.flags as i32;
        match ev.op {
            TOOL if (0..=19).contains(&ev.x) => ed.select_tool((ev.x - 1).max(0) as usize),
            DOWN => {
                self.last = pos;
                self.started_with_ctrl = flags & 1 != 0;
                self.redo = std::mem::take(&mut ed.tab_mut().redo);
                let layers = ed.doc().layers.len();
                let result = ed.down(pos.0, pos.1, flags, true);
                if ed.drag.is_none() {
                    if ed.doc().layers.len() == layers {
                        ed.tab_mut().redo = std::mem::take(&mut self.redo);
                    } else {
                        self.redo.clear();
                    }
                }
                result?;
            }
            MOVE | UP => {
                let end = ev.op == UP;
                let drawing = matches!(ed.drag, Some(surface::Drag::Draw));
                let changed = drawing
                    || pos != self.last
                    || matches!(
                        ed.drag,
                        Some(
                            surface::Drag::Move(_, _, true)
                                | surface::Drag::Resize(_, _, _, _, true)
                        )
                    );
                if drawing && !self.started_with_ctrl && flags & 1 != 0 && ed.tool != 5 {
                    if let Some(i) = ed.tab().selected {
                        ed.tab_mut().doc.layers[i]
                            .translate(pos.0 - self.last.0, pos.1 - self.last.1);
                    }
                }
                self.last = pos;
                ed.drag_to(pos, pos, flags, end, true)?;
                if end {
                    if drawing && matches!(ed.tool, 6 | 7 | 11) {
                        self.new_text = true;
                        out.edit = 1;
                        out.text[0] = 0;
                    } else if drawing
                        && ed.tab().selected.is_some_and(|i| {
                            let [x, y, u, v] = ed.doc().layers[i].coords();
                            match ed.tool {
                                3 | 4 => x == u && y == v,
                                5 => false,
                                _ => x == u || y == v,
                            }
                        })
                    {
                        // A click with a two-dimensional effect tool must not
                        // add an invisible layer or darken the whole desktop.
                        self.rollback();
                    } else if !changed {
                        // A selection alone must not drop the redo stack.
                        ed.tab_mut().redo = std::mem::take(&mut self.redo);
                    }
                    if !self.new_text {
                        self.redo.clear();
                    }
                }
            }
            CANCEL => self.cancel(),
            KEY => {
                if !ed.annotation_shortcut(ev.flags)? {
                    return Ok(false);
                }
                if matches!(ev.flags & 255, 67 | 88) {
                    out.error = wide(&ed.status);
                }
                // External content belongs near the current pointer, not
                // the top-left of a different display. Local duplicates keep
                // the offset already chosen by the editor.
                if ev.flags & 255 == 86 && ed.clipboard.is_none() {
                    if let Some(i) = ed.tab().selected {
                        let [l, t, r, b] = ed.doc().layers[i].bounds();
                        let x = pos.0.min((ed.view.w as f64 - r + l).max(0.));
                        let y = pos.1.min((ed.view.h as f64 - b + t).max(0.));
                        ed.tab_mut().doc.layers[i].translate(x - l, y - t);
                    }
                }
                // Flattening resets the Studio view to fit. Capture always
                // remains at one physical pixel per document pixel.
                ed.view.scale = 1.;
            }
            PROPERTY => self.property(ev.x as usize, ev.y)?,
            TEXT => {
                if text.trim().is_empty() {
                    self.cancel();
                } else if let Some(i) = ed.tab().selected {
                    let text = text.replace("\r\n", "\n");
                    if self.new_text {
                        ed.tab_mut().doc.layers[i].set_text(&text);
                    } else if ed.doc().layers[i].m["Text"] != text {
                        ed.change().layers[i].set_text(&text);
                    }
                    self.new_text = false;
                    self.redo.clear();
                }
            }
            EDIT | REMOVE => {
                let Some(i) = ed.hit(pos.0, pos.1) else {
                    return Ok(false);
                };
                let layer = &ed.doc().layers[i];
                if ev.op == REMOVE {
                    ed.tab_mut().selected = Some(i);
                    ed.annotation_shortcut(46)?;
                } else if matches!(layer.kind(), 6 | 7 | 11) {
                    out.text = wide(&layer.m["Text"].as_str().unwrap_or("").replace('\n', "\r\n"));
                    out.edit = 1;
                    ed.select_tool(0);
                    ed.tab_mut().selected = Some(i);
                } else if layer.kind() == 9 {
                    let img = load(&pick(&image_filter(ed.lang))?)?;
                    ed.change().layers[i].asset = Some(Arc::new(img));
                    ed.select_tool(0);
                    ed.tab_mut().selected = Some(i);
                } else {
                    return Ok(false);
                }
            }
            _ => return Ok(false),
        }
        Ok(true)
    }

    fn describe(&mut self, out: &mut Feedback, moving: bool) {
        let ed = &mut self.editor;
        out.tool = ed.tool as u32 + 1;
        out.drawing = ed.drag.is_some() as u32;
        out.can_undo = (!ed.tab().undo.is_empty()) as u32;
        out.can_redo = (!ed.tab().redo.is_empty()) as u32;
        out.clone_ready = ed.clone_at.is_some() as u32;
        if let Some((x, y)) = ed.clone_at {
            out.source = [x as i32, y as i32];
        }
        out.grip_count = 0;
        out.selected = 0;
        if let Some(i) = ed.tab().selected {
            let layer = &ed.doc().layers[i];
            out.selected = layer.kind() as u32 + 1;
            out.bounds = layer.bounds().map(|v| v.round() as i32);
            for (_, x, y) in layer.handles() {
                out.grips[out.grip_count as usize] = [x.round() as i32, y.round() as i32];
                out.grip_count += 1;
            }
        }
        if moving {
            return;
        }
        ed.fields = ed.tool_properties();
        out.count = 0;
        for (index, entry) in ed.fields.iter().enumerate() {
            use ui::PropertyKey::*;
            let Some(key) = entry.key else { continue };
            let f = &entry.field;
            let s = f["value"].as_str().unwrap_or("");
            let (kind, value) = match key {
                Text => continue,
                Color | Fill => (
                    if key == Color { 1 } else { 2 },
                    i32::from_str_radix(s.trim_start_matches('#'), 16).unwrap_or(0),
                ),
                Bold | Filled | DoubleArrow => (3, (s == "true") as i32),
                _ => (4, s.parse().unwrap_or(0)),
            };
            let Some(prop) = out.props.get_mut(out.count as usize) else {
                break;
            };
            *prop = Property {
                field: index as u32,
                kind,
                value,
                low: f["min"].as_i64().unwrap_or(0) as i32,
                high: f["max"].as_i64().unwrap_or(0) as i32,
                label: wide(f["label"].as_str().unwrap_or("")),
            };
            out.count += 1;
        }
    }
}

/// # Safety
/// The UI thread owns both records, the full top-down DIB and any optional
/// UTF-16 input for the duration of the call. Session handles originate here
/// and are released exactly once when the outermost window dispatch unwinds.
#[no_mangle]
pub unsafe extern "C" fn pp_markup_event(
    event: *mut Event,
    info: *mut Feedback,
    size: usize,
) -> i32 {
    if event.is_null() || info.is_null() || size != size_of::<Feedback>() {
        return -1;
    }
    let ev = &mut *event;
    let out = &mut *info;
    out.dirty = [0; 4];
    out.edit = 0;
    out.error[0] = 0;
    catch_unwind(std::panic::AssertUnwindSafe(|| {
        if ev.op == RELEASE {
            if !ev.session.is_null() {
                drop(Box::from_raw(ev.session.cast::<Markup>()));
                ev.session = ptr::null_mut();
            }
            return 1;
        }
        let Some(len) = crate::rgba_len(ev.width, ev.height) else {
            return -1;
        };
        if ev.pixels.is_null() || ev.length > 4096 || (ev.length != 0 && ev.text.is_null()) {
            return -1;
        }
        if ev.session.is_null() {
            let prefs = crate::capture_config::read(&data_dir()).unwrap_or(Value::Null);
            let lang = if ev.russian != 0 {
                UiLang::Ru
            } else {
                UiLang::En
            };
            let doc = Markup::new(
                slice::from_raw_parts(ev.pixels, len),
                ev.width,
                ev.height,
                lang,
                &prefs,
            );
            ev.session = Box::into_raw(Box::new(doc)).cast();
        }
        let state = &mut *ev.session.cast::<Markup>();
        if state.editor.doc().src.dimensions() != (ev.width, ev.height) {
            return -1;
        }
        let text = if ev.length == 0 {
            String::new()
        } else {
            String::from_utf16_lossy(slice::from_raw_parts(ev.text, ev.length as usize))
        };
        let result = state.input(ev, &text, out);
        state.describe(out, ev.op == MOVE);
        match result {
            Ok(false) => return 0,
            Err(msg) => {
                out.error = wide(&msg);
                return 1;
            }
            Ok(true) => {}
        }
        if ev.op != TOOL && out.edit == 0 {
            match state.render.update(
                state.editor.doc(),
                slice::from_raw_parts_mut(ev.pixels, len),
            ) {
                Ok(Some(dirty)) => out.dirty = dirty.map(|v| v as i32),
                Ok(None) => (),
                Err(msg) => {
                    out.error = wide(&msg);
                    return -1;
                }
            }
            return 2; // Only a synchronized DIB can clear a previous render failure.
        }
        1
    }))
    .unwrap_or(-1)
}
