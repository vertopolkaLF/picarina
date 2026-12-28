//! Editor controller. The Blood UI receives only the viewport and the current
//! inspector. Layers and undo records share immutable full-size pixel buffers.
use super::*;
pub(self) use crate::localized::*;
pub(self) use crate::ui_lang;
use std::sync::Arc;
mod actions;
mod markup;
mod project;
mod render;
mod surface;
mod ui;

#[derive(Clone, Copy)]
struct ToolSpec {
    id: &'static str,
    label: fn(UiLang) -> &'static str,
    icon: &'static str,
    key: u32,
}

const TOOLS: [ToolSpec; 25] = [
    ToolSpec { id: "Select", label: tr_editor_tool_select, icon: "cursor_2", key: 86 },
    ToolSpec { id: "Rectangle", label: tr_editor_tool_rectangle, icon: "rectangle", key: 82 },
    ToolSpec { id: "Ellipse", label: tr_editor_tool_ellipse, icon: "round", key: 69 },
    ToolSpec { id: "Line", label: tr_editor_tool_line, icon: "line", key: 76 },
    ToolSpec { id: "Arrow", label: tr_editor_tool_arrow, icon: "arrow_right_up", key: 65 },
    ToolSpec { id: "Pen", label: tr_editor_tool_freehand, icon: "pencil", key: 70 },
    ToolSpec { id: "Text", label: tr_editor_tool_text, icon: "text", key: 84 },
    ToolSpec { id: "Balloon", label: tr_editor_tool_balloon, icon: "chat_1", key: 79 },
    ToolSpec { id: "Step", label: tr_editor_tool_step, icon: "step_badge", key: 78 },
    ToolSpec { id: "Image", label: tr_editor_tool_image, icon: "pic", key: 73 },
    ToolSpec { id: "Clone", label: tr_editor_tool_clone, icon: "copy_2", key: 88 },
    ToolSpec { id: "Emoji", label: tr_editor_tool_emoji, icon: "emoji", key: 74 },
    ToolSpec { id: "Cursor", label: tr_editor_tool_cursor, icon: "cursor_3", key: 75 },
    ToolSpec { id: "Highlight", label: tr_editor_tool_highlight, icon: "mark_pen", key: 72 },
    ToolSpec { id: "Erase", label: tr_editor_tool_erase, icon: "eraser", key: 87 },
    ToolSpec { id: "Blur", label: tr_editor_tool_blur, icon: "drop", key: 66 },
    ToolSpec { id: "Pixelate", label: tr_editor_tool_pixelate, icon: "mosaic", key: 80 },
    ToolSpec { id: "Magnify", label: tr_editor_tool_magnify, icon: "zoom_in", key: 77 },
    ToolSpec { id: "Spotlight", label: tr_editor_tool_spotlight, icon: "flashlight", key: 83 },
    ToolSpec { id: "Redact", label: tr_editor_tool_redact, icon: "border_outer", key: 68 },
    ToolSpec { id: "Measure", label: tr_editor_tool_measure, icon: "ruler", key: 71 },
    ToolSpec { id: "Crop", label: tr_editor_tool_crop, icon: "screenshot", key: 67 },
    ToolSpec { id: "Cut", label: tr_editor_tool_cut, icon: "scissors", key: 85 },
    ToolSpec { id: "Pick", label: tr_editor_tool_pick, icon: "color_picker", key: 9 },
    ToolSpec { id: "Pan", label: tr_editor_tool_pan, icon: "hand", key: 32 },
];
const ORDER: [usize; 25] = [
    0, 24, 4, 3, 1, 2, 5, 13, 6, 7, 8, 12, 9, 11, 15, 16, 19, 14, 10, 17, 18, 20, 21, 22, 23,
];
fn tool_label(lang: UiLang, kind: usize) -> &'static str {
    TOOLS.get(kind).map_or("", |t| (t.label)(lang))
}
fn image_filter(lang: UiLang) -> String {
    format!(
        "{}|*.png;*.jpg;*.jpeg;*.webp;*.bmp;*.gif;*.tif;*.tiff;*.svg;*.avif;*.jxl;*.ico;*.heic;*.heif|{}|*.*",
        tr_editor_filter_images(lang),
        tr_editor_filter_all_files(lang),
    )
}
fn project_filter(lang: UiLang) -> String {
    format!("{}|*.picarina", tr_editor_filter_project(lang))
}
fn icon(name: &str) -> &'static str {
    let sprite = include_str!("../../../assets/studio.svg");
    sprite
        .split_once(&format!("id=\"{name}\""))
        .and_then(|(_, s)| s.split_once("<path d=\""))
        .and_then(|(_, s)| s.split_once('"'))
        .map_or("", |(s, _)| s)
}
fn num(v: &Value, key: &str, default: f64) -> f64 {
    v[key].as_f64().unwrap_or(default)
}
fn index_of(v: &Value) -> usize {
    v.as_str().and_then(|s| s.parse().ok()).unwrap_or(0)
}
fn editor_report(lang: UiLang, title: &str, text: &str) -> Res<()> {
    dialog(
        json!({"title":title,"body":text,"buttons":[tr_editor_action_ok(lang)],"height":360}),
        None,
    )
    .map(|_| ())
}
fn confirm(lang: UiLang, title: &str, body: &str, ok: &str) -> Res<bool> {
    Ok(dialog(
        json!({"title":title,"body":body,"height":255,"buttons":[tr_editor_action_cancel(lang),ok]}),
        None,
    )?
    .0 == 11)
}
fn action_form(lang: UiLang, title: &str, fields: Vec<Value>, ok: &str) -> Res<Value> {
    let (code, v) = dialog(
        json!({"title":title,"height":(204+fields.len()*55).min(750),"fields":fields,"buttons":[tr_editor_action_cancel(lang),ok]}),
        None,
    )?;
    if code == 11 {
        Ok(v)
    } else {
        Err(String::new())
    }
}
fn input(label: &str, s: impl ToString) -> Value {
    json!({"kind":"input","label":label,"value":s.to_string()})
}
fn switch(label: &str, b: bool) -> Value {
    json!({"kind":"switch","label":label,"value":b.to_string()})
}
fn choice(label: &str, options: &[&str], n: usize) -> Value {
    json!({"kind":"choice","label":label,"value":n.to_string(),"choices":options})
}
fn menu(lang: UiLang, title: &str, options: &[&str]) -> Res<usize> {
    let fields: Vec<_> = options
        .iter()
        .enumerate()
        .map(|(i, label)| json!({"kind":"button","value":i.to_string(),"label":label}))
        .collect();
    let (code, _) = dialog(
        json!({"title":title,"width":460,"height":(176+fields.len()*54).min(745),"buttons":[tr_editor_action_close(lang)],"fields":fields}),
        None,
    )?;
    code.checked_sub(100)
        .map(|v| v as usize)
        .ok_or_else(String::new)
}
#[derive(Clone)]
struct Layer {
    m: Value,
    asset: Option<Arc<RgbaImage>>,
    mask: Option<Arc<RgbaImage>>,
}
impl Layer {
    fn new(kind: usize, color: &str) -> Self {
        let c = match kind {
            13 => "#FFE052",
            19 => "#101218",
            _ => color,
        };
        Self {
            m: json!({"Kind":kind,"X":0,"Y":0,"EndX":0,"EndY":0,"Color":c,"Width":if kind==15||kind==16{14}else{4},"Opacity":match kind{13=>0.46,18=>0.6,_=>1.0},"Size":22,"Radius":if kind==19{0}else{6},"Text":"","Font":"Segoe UI","Style":{},"Points":[]}),
            asset: None,
            mask: None,
        }
    }
    fn kind(&self) -> usize {
        self.m["Kind"].as_u64().unwrap_or(0) as usize
    }
    fn coords(&self) -> [f64; 4] {
        ["X", "Y", "EndX", "EndY"].map(|k| num(&self.m, k, 0.))
    }
    fn bounds(&self) -> [f64; 4] {
        let [x, y, u, v] = self.coords();
        [x.min(u), y.min(v), x.max(u), y.max(v)]
    }
    fn set(&mut self, x: f64, y: f64, u: f64, v: f64) {
        for (key, value) in ["X", "Y", "EndX", "EndY"].into_iter().zip([x, y, u, v]) {
            self.m[key] = json!(value);
        }
    }
    fn transform(&mut self, f: impl Fn(f64, f64) -> (f64, f64)) {
        let [x, y, u, v] = self.coords();
        let (x, y) = f(x, y);
        let (u, v) = f(u, v);
        self.set(x, y, u, v);
        if let Some(pts) = self.m["Points"].as_array_mut() {
            for p in pts.chunks_exact_mut(2) {
                let (x, y) = f(p[0].as_f64().unwrap_or(0.), p[1].as_f64().unwrap_or(0.));
                p[0] = json!(x);
                p[1] = json!(y)
            }
        }
    }
    fn translate(&mut self, dx: f64, dy: f64) {
        self.transform(|x, y| (x + dx, y + dy))
    }
    fn set_text(&mut self, text: &str) {
        self.m["Text"] = json!(text);
        self.fit_text();
    }
    fn fit_text(&mut self) {
        let text = self.m["Text"].as_str().unwrap_or("");
        let [x, y, u, v] = self.coords();
        let size = num(&self.m, "Size", 22.);
        let width = text.lines().map(|s| s.chars().count()).max().unwrap_or(1) as f64;
        let height = size * (1.5 + text.lines().count().saturating_sub(1) as f64 * 1.22);
        if (u - x).abs() < 8. || self.m["AutoSize"] == true {
            self.m["AutoSize"] = json!(true);
            self.set(x, y, x + size * (width * 0.72 + 1.), y + height);
        } else if (v - y).abs() < 8. {
            self.set(x, y, u, y + height);
        }
    }
}
#[derive(Clone)]
struct Document {
    src: Arc<RgbaImage>,
    background: Value,
    backdrop: Option<Arc<RgbaImage>>,
    layers: Vec<Layer>,
}
impl Document {
    fn new(src: RgbaImage) -> Self {
        Self {
            src: Arc::new(src),
            background: json!({"Mode":0}),
            backdrop: None,
            layers: vec![],
        }
    }
    fn paint(&self) -> Res<RgbaImage> {
        let mut img = (*self.src).clone();
        for layer in &self.layers {
            render::draw(&mut img, layer)?
        }
        Ok(img)
    }
    fn render(&self) -> Res<RgbaImage> {
        let raw = self.paint()?;
        if self.background["Mode"].as_i64().unwrap_or(0) == 0 {
            Ok(raw)
        } else {
            appearance::editor_frame(&raw, &self.background, self.backdrop.as_deref())
        }
    }
    fn region(&self, rect: [f64; 4], lang: UiLang) -> Res<(u32, u32, u32, u32)> {
        let (w, h) = self.src.dimensions();
        let [x, y, u, v] = rect;
        let (a, b, c, d) = (
            x.min(u).floor() as u32,
            y.min(v).floor() as u32,
            (x.max(u).ceil() as u32).min(w),
            (y.max(v).ceil() as u32).min(h),
        );
        if a >= c || b >= d {
            return Err(tr_editor_error_select_area(lang).into());
        }
        Ok((a, b, c - a, d - b))
    }
}
struct Tab {
    doc: Document,
    name: String,
    dirty: bool,
    undo: Vec<Document>,
    redo: Vec<Document>,
    selected: Option<usize>,
}
impl Tab {
    fn new(doc: Document, name: String) -> Self {
        Self {
            doc,
            name,
            dirty: false,
            undo: vec![],
            redo: vec![],
            selected: None,
        }
    }
    fn checkpoint(&mut self) {
        self.undo.push(self.doc.clone());
        self.redo.clear();
        self.dirty = true;
        let mut bytes = 0usize;
        let mut prev = &self.doc.src;
        for i in (0..self.undo.len()).rev() {
            let src = &self.undo[i].src;
            if !Arc::ptr_eq(src, prev) {
                bytes += src.len();
                prev = src;
            }
            if self.undo.len() - i > 64 || bytes > 384 * 1024 * 1024 {
                self.undo.drain(..=i);
                break;
            }
        }
    }
    fn undo(&mut self, redo: bool) {
        let (from, to) = if redo {
            (&mut self.redo, &mut self.undo)
        } else {
            (&mut self.undo, &mut self.redo)
        };
        if let Some(doc) = from.pop() {
            to.push(std::mem::replace(&mut self.doc, doc));
            self.selected = None;
            self.dirty = true;
        }
    }
}
struct Editor<'a> {
    prefs: &'a Value,
    lang: UiLang,
    tabs: Vec<Tab>,
    active: usize,
    tool: usize,
    tools: Vec<usize>,
    single: bool,
    defaults: Vec<Layer>,
    drag: Option<surface::Drag>,
    selection: Option<[f64; 4]>,
    clone_at: Option<(f64, f64)>,
    clipboard: Option<(u32, Layer)>,
    status: String,
    finish: bool,
    done: bool,
    closed: bool,
    view: surface::View,
    cache: Option<render::Preview>,
    fields: Vec<ui::InspectorField>,
}
impl Editor<'_> {
    fn tab(&self) -> &Tab {
        &self.tabs[self.active]
    }
    fn tab_mut(&mut self) -> &mut Tab {
        &mut self.tabs[self.active]
    }
    fn doc(&self) -> &Document {
        &self.tab().doc
    }
    fn change(&mut self) -> &mut Document {
        self.cache = None;
        self.tab_mut().checkpoint();
        &mut self.tab_mut().doc
    }
    fn select_tool(&mut self, k: usize) {
        self.tool = k;
        self.tab_mut().selected = None;
        self.drag = None;
        self.selection = None;
        self.clone_at = None;
        self.status = tool_label(self.lang, k).into();
    }
    fn reset(&mut self) {
        self.select_tool(0);
        self.cache = None;
        self.view.fit();
    }
    fn add(&mut self, doc: Document, label: String) {
        self.tabs.push(Tab::new(doc, label));
        self.active = self.tabs.len() - 1;
        self.reset()
    }
    fn close(&mut self, i: usize) -> Res<()> {
        if self.tabs[i].dirty
            && self.prefs["ConfirmExit"] != false
            && !confirm(
                self.lang,
                tr_editor_confirm_discard_title(self.lang),
                tr_editor_confirm_discard_tab(self.lang),
                tr_editor_action_discard(self.lang),
            )?
        {
            return Ok(());
        }
        if self.tabs.len() == 1 {
            self.closed = true;
        } else {
            self.tabs.remove(i);
            if i < self.active {
                self.active -= 1;
            } else if i == self.active {
                self.active = self.active.min(self.tabs.len() - 1);
                self.reset();
            }
        }
        Ok(())
    }
}
fn open_dialog_model(lang: UiLang) -> Value {
    let fields = [
        tr_editor_open_image(lang),
        tr_editor_open_project(lang),
        tr_editor_open_paste_clipboard(lang),
        tr_editor_open_capture_area(lang),
        tr_editor_open_new_canvas(lang),
    ]
    .iter()
    .enumerate()
    .map(|(i, title)| json!({"kind":"button","label":title,"value":i.to_string()}))
    .collect::<Vec<_>>();
    json!({"title":tr_editor_title(lang),"body":tr_editor_open_body(lang),"fields":fields,"allow_drop":true,"paste":true,"buttons":[tr_editor_action_close(lang)],"height":515})
}
fn load_document(path: &Path) -> Res<Document> {
    if path
        .extension()
        .is_some_and(|e| e.eq_ignore_ascii_case("picarina"))
    {
        project::read(path)
    } else {
        Ok(Document::new(load(path)?))
    }
}
fn label(path: &Path) -> String {
    path.file_name()
        .unwrap_or_default()
        .to_string_lossy()
        .into_owned()
}
pub(super) fn open_path(path: PathBuf, prefs: &Value) -> Res<()> {
    run(load_document(&path)?, label(&path), "edit", prefs).map(|_| ())
}
pub(super) fn open(cmd: &str, prefs: &Value) -> Res<()> {
    let lang = ui_lang();
    match cmd {
        "project" => open_path(pick(&project_filter(lang))?, prefs),
        "clipboard" => edit(clipboard_image()?, None, cmd, prefs).map(|_| ()),
        "effects" | "beautify" | "remove-background" => {
            let path = pick(&image_filter(lang))?;
            edit(load(&path)?, Some(path), cmd, prefs).map(|_| ())
        }
        _ => {
            let (c, v) = dialog(open_dialog_model(lang), None)?;
            let doc = match c {
                30 => return open_path(PathBuf::from(v.as_str().unwrap_or("")), prefs),
                100 => return open_path(pick(&image_filter(lang))?, prefs),
                101 => return open("project", prefs),
                102 | 31 => clipboard_image()?,
                103 => grab(5)?.img,
                104 => actions::blank(lang)?,
                _ => return Ok(()),
            };
            edit(doc, None, "edit", prefs).map(|_| ())
        }
    }
}
pub(super) fn edit(
    img: RgbaImage,
    path: Option<PathBuf>,
    mode: &str,
    prefs: &Value,
) -> Res<Option<RgbaImage>> {
    let lang = ui_lang();
    run(
        Document::new(img),
        path.as_deref()
            .map(label)
            .unwrap_or_else(|| tr_editor_tab_image_default(lang).into()),
        mode,
        prefs,
    )
}
fn run(doc: Document, name: String, mode: &str, prefs: &Value) -> Res<Option<RgbaImage>> {
    run_document(doc, name, mode, prefs)?
        .map(|d| d.render())
        .transpose()
}

pub(super) fn edit_capture(
    img: RgbaImage,
    mode: &str,
    prefs: &Value,
) -> Res<Option<RgbaImage>> {
    run(
        Document::new(img),
        tr_editor_tab_capture(ui_lang()).into(),
        mode,
        prefs,
    )
}

fn opening_action(mode: &str) -> Option<u32> {
    match mode {
        "effects" => Some(50),
        "beautify" => Some(51),
        "remove-background" => Some(64),
        _ => None,
    }
}

fn run_document(doc: Document, name: String, mode: &str, prefs: &Value) -> Res<Option<Document>> {
    let mut ed = make_editor(doc, name, mode, prefs);
    let mut pending = opening_action(mode);
    let (model, img) = ed.snapshot()?;
    live(model, Some(&img), |code, val| {
        // A saved shortcut may request an operation on startup. Wait for the
        // mounted canvas to report its viewport so Cancel leaves the file open.
        let result = ed.action(code, &val).and_then(|()| {
            if code == 40 {
                if let Some(action) = pending.take() {
                    return ed.action(action, &Value::Null);
                }
            }
            Ok(())
        });
        if let Err(e) = result {
            if !e.is_empty() {
                ed.status = e;
            }
        }
        if ed.closed || ed.done {
            return Ok(None);
        }
        // A failed raster operation must not discard an unsaved document.
        let (m, p) = match ed.snapshot() {
            Ok(v) => v,
            Err(error) => {
                let tab = ed.tab_mut();
                if tab.undo.is_empty() {
                    return Err(error);
                }
                tab.undo(false);
                ed.reset();
                ed.status = error;
                ed.snapshot()?
            }
        };
        Ok(Some((m, Some(p))))
    })?;
    if ed.done {
        Ok(Some(ed.tabs.swap_remove(ed.active).doc))
    } else {
        Ok(None)
    }
}

fn make_editor<'a>(doc: Document, name: String, mode: &str, prefs: &'a Value) -> Editor<'a> {
    make_editor_with_lang(doc, name, mode, prefs, ui_lang())
}

fn make_editor_with_lang<'a>(
    doc: Document,
    name: String,
    mode: &str,
    prefs: &'a Value,
    lang: UiLang,
) -> Editor<'a> {
    let mut tools = vec![];
    for id in prefs["ToolOrder"].as_array().into_iter().flatten() {
        if let Some(k) = TOOLS.iter().position(|t| id == t.id) {
            if !tools.contains(&k) {
                tools.push(k)
            }
        }
    }
    for k in ORDER {
        if !tools.contains(&k) {
            tools.push(k)
        }
    }
    tools.retain(|&k| {
        k == 0
            || !prefs["HiddenTools"]
                .as_array()
                .into_iter()
                .flatten()
                .any(|v| v == TOOLS[k].id)
    });
    let color = prefs["Color"].as_str().unwrap_or("#FF535F");
    let initial = match mode {
        "annotate" => 4,
        _ => TOOLS
            .iter()
            .position(|t| prefs["DefaultAction"] == t.id)
            .unwrap_or(0),
    };
    Editor {
        prefs,
        lang,
        tabs: vec![Tab::new(doc, name)],
        active: 0,
        tool: initial,
        tools,
        single: prefs["SingleColumn"] == true,
        defaults: (0..25).map(|k| Layer::new(k, color)).collect(),
        drag: None,
        selection: None,
        clone_at: None,
        clipboard: None,
        status: tool_label(lang, initial).into(),
        finish: opening_action(mode).is_none()
            && !matches!(mode, "edit" | "editor" | "clipboard"),
        done: false,
        closed: false,
        view: surface::View::new(prefs["OpenActual"] == true),
        cache: None,
        fields: vec![],
    }
}
#[cfg(test)]
mod tests;
