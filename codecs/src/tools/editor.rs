//! Editor controller. The Blood UI receives only the viewport and the current
//! inspector. Layers and undo records share immutable full-size pixel buffers.
use super::*;
use std::sync::Arc;
mod actions;
mod project;
mod render;
mod surface;
mod ui;

const TOOLS: [(&str, &str, &str, u32); 25] = [
    ("Select", "Select", "cursor_2", 86),
    ("Rectangle", "Rectangle", "rectangle", 82),
    ("Ellipse", "Ellipse", "round", 69),
    ("Line", "Line", "line", 76),
    ("Arrow", "Arrow", "arrow_right_up", 65),
    ("Pen", "Freehand", "pencil", 70),
    ("Text", "Text", "text", 84),
    ("Balloon", "Speech balloon", "chat_1", 79),
    ("Step", "Step", "hashtag", 78),
    ("Image", "Insert image", "pic", 73),
    ("Clone", "Clone", "copy", 88),
    ("Emoji", "Emoji annotation", "emoji", 74),
    ("Cursor", "Cursor", "cursor_3", 75),
    ("Highlight", "Highlight", "mark_pen", 72),
    ("Erase", "Smart eraser", "eraser", 87),
    ("Blur", "Blur", "drop", 66),
    ("Pixelate", "Pixelate", "mosaic", 80),
    ("Magnify", "Magnify", "zoom_in", 77),
    ("Spotlight", "Spotlight", "flashlight", 83),
    ("Redact", "Solid redaction", "border_outer", 68),
    ("Measure", "Measure", "ruler", 71),
    ("Crop", "Crop", "screenshot", 67),
    ("Cut", "Cut out", "scissors", 85),
    ("Pick", "Sample color", "color_picker", 9),
    ("Pan", "Pan", "hand", 32),
];
const ORDER: [usize; 25] = [
    0, 24, 4, 3, 1, 2, 5, 13, 6, 7, 8, 12, 9, 11, 15, 16, 19, 14, 10, 17, 18, 20, 21, 22, 23,
];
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
fn confirm(title: &str, body: &str, ok: &str) -> Res<bool> {
    Ok(dialog(
        json!({"title":title,"body":body,"height":255,"buttons":["Cancel",ok]}),
        None,
    )?
    .0 == 11)
}
fn action_form(title: &str, fields: Vec<Value>, ok: &str) -> Res<Value> {
    let (code, v) = dialog(
        json!({"title":title,"height":(204+fields.len()*55).min(750),"fields":fields,"buttons":["Cancel",ok]}),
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
fn menu(title: &str, options: &[&str]) -> Res<usize> {
    let fields: Vec<_> = options
        .iter()
        .enumerate()
        .map(|(i, label)| json!({"kind":"button","value":i.to_string(),"label":label}))
        .collect();
    let (code, _) = dialog(
        json!({"title":title,"width":460,"height":(176+fields.len()*54).min(745),"buttons":["Close"],"fields":fields}),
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
    fn region(&self, rect: [f64; 4]) -> Res<(u32, u32, u32, u32)> {
        let (w, h) = self.src.dimensions();
        let [x, y, u, v] = rect;
        let (a, b, c, d) = (
            x.min(u).floor() as u32,
            y.min(v).floor() as u32,
            (x.max(u).ceil() as u32).min(w),
            (y.max(v).ceil() as u32).min(h),
        );
        if a >= c || b >= d {
            return Err("Select an area on the image.".into());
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
    tabs: Vec<Tab>,
    active: usize,
    tool: usize,
    tools: Vec<usize>,
    single: bool,
    defaults: Vec<Layer>,
    drag: Option<surface::Drag>,
    selection: Option<[f64; 4]>,
    clone_at: Option<(f64, f64)>,
    status: String,
    finish: bool,
    done: bool,
    closed: bool,
    view: surface::View,
    cache: Option<Arc<RgbaImage>>,
    fields: Vec<Value>,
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
        self.status = TOOLS[k].1.into();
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
                "Discard edits?",
                "This image has unsaved changes.",
                "Discard",
            )?
        {
            return Ok(());
        }
        if self.tabs.len() == 1 {
            self.closed = true;
        } else {
            self.tabs.remove(i);
            self.active = self.active.min(self.tabs.len() - 1);
            self.reset()
        }
        Ok(())
    }
}
fn load_document(path: &Path) -> Res<Document> {
    if path
        .extension()
        .is_some_and(|e| e.eq_ignore_ascii_case("picarina"))
    {
        project::read(path, false)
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
    match cmd {
        "history" | "restore" => project::browse(prefs, cmd == "restore"),
        "project" => open_path(pick("Picarina project|*.picarina")?, prefs),
        _ => {
            let fields = [
                "Open a layered project",
                "Open image",
                "Paste from clipboard",
                "Capture area",
                "New canvas",
                "Capture history",
            ]
            .iter()
            .enumerate()
            .map(|(i, title)| json!({"kind":"button","label":title,"value":i.to_string()}))
            .collect::<Vec<_>>();
            let (c, v) = dialog(
                json!({"title":"Image editor","body":"Drop an image here, open a file or take a screenshot.","fields":fields,"allow_drop":true,"paste":true,"buttons":["Close"],"height":575}),
                None,
            )?;
            let doc = match c {
                30 => return open_path(PathBuf::from(v.as_str().unwrap_or("")), prefs),
                100 => return open("project", prefs),
                101 => return open_path(pick(IMAGES)?, prefs),
                102 | 31 => clipboard_image()?,
                103 => grab(5)?.img,
                104 => actions::blank()?,
                105 => return project::browse(prefs, false),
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
    run(
        Document::new(img),
        path.as_deref()
            .map(label)
            .unwrap_or_else(|| "Image 1".into()),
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
    keep_layers: bool,
) -> Res<Option<(RgbaImage, Option<Vec<u8>>)>> {
    let Some(doc) = run_document(Document::new(img), "Capture".into(), mode, prefs)? else {
        return Ok(None);
    };
    let archive = if keep_layers {
        Some(project::pack(&doc)?)
    } else {
        None
    };
    Ok(Some((doc.render()?, archive)))
}

fn run_document(doc: Document, name: String, mode: &str, prefs: &Value) -> Res<Option<Document>> {
    let mut ed = make_editor(doc, name, mode, prefs);
    if mode == "effects" || mode == "beautify" {
        ed.action(if mode == "effects" { 50 } else { 51 }, &Value::Null)?
    }
    let (model, img) = ed.snapshot()?;
    live(model, Some(&img), |code, val| {
        if let Err(e) = ed.action(code, &val) {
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
    let mut tools = vec![];
    for id in prefs["ToolOrder"].as_array().into_iter().flatten() {
        if let Some(k) = TOOLS.iter().position(|t| id == t.0) {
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
                .any(|v| v == TOOLS[k].0)
    });
    let color = prefs["Color"].as_str().unwrap_or("#FF535F");
    let initial = match mode {
        "annotate" => 4,
        "ruler" => 20,
        _ => TOOLS
            .iter()
            .position(|t| prefs["DefaultAction"] == t.0)
            .unwrap_or(0),
    };
    Editor {
        prefs,
        tabs: vec![Tab::new(doc, name)],
        active: 0,
        tool: initial,
        tools,
        single: prefs["SingleColumn"] == true,
        defaults: (0..25).map(|k| Layer::new(k, color)).collect(),
        drag: None,
        selection: None,
        clone_at: None,
        status: TOOLS[initial].1.into(),
        finish: !matches!(
            mode,
            "edit" | "editor" | "ruler" | "clipboard" | "effects" | "beautify"
        ),
        done: false,
        closed: false,
        view: surface::View::new(prefs["OpenActual"] == true),
        cache: None,
        fields: vec![],
    }
}
#[cfg(test)]
mod tests;
