use super::*;
const EFFECTS: [&str; 28] = [
    "Original",
    "Grayscale",
    "Invert",
    "Sepia",
    "Brightness",
    "Contrast",
    "Saturation",
    "Gamma",
    "Threshold",
    "Sharpen",
    "Blur",
    "Pixelate",
    "Vignette",
    "Warmth",
    "Noise",
    "Posterize",
    "Edge detection",
    "Emboss",
    "Opacity",
    "Remove edge color",
    "Exposure",
    "Vibrance",
    "Hue",
    "Shadows",
    "Highlights",
    "Solarize",
    "Duotone",
    "Trim borders",
];
const BLENDS: [&str; 10] = [
    "Normal",
    "Multiply",
    "Screen",
    "Overlay",
    "Darken",
    "Lighten",
    "Difference",
    "Add",
    "Subtract",
    "Exclusion",
];
fn dimensions(v: &Value) -> Res<(u32, u32)> {
    let (w, h) = (index_of(&v[0]) as u32, index_of(&v[1]) as u32);
    if w.max(h) > 65535 || crate::rgba_len(w, h).is_none() {
        return Err("Choose a canvas up to 64 megapixels.".into());
    }
    Ok((w, h))
}
pub(super) fn blank() -> Res<RgbaImage> {
    let v = action_form(
        "New canvas",
        vec![
            number_field("Width", 1280, 1..=65535, 1, " px"),
            number_field("Height", 720, 1..=65535, 1, " px"),
            switch("Transparent", true),
            input("Background", "#FFFFFF"),
        ],
        "Create",
    )?;
    let (w, h) = dimensions(&v)?;
    let color = if v[2] == "true" {
        [0; 4]
    } else {
        appearance::parse_color(v[3].as_str().unwrap_or(""))?
    };
    Ok(RgbaImage::from_pixel(w, h, image::Rgba(color)))
}
impl Editor<'_> {
    fn open_tab(&mut self, path: PathBuf) -> Res<()> {
        self.add(load_document(&path)?, label(&path));
        Ok(())
    }
    fn file_menu(&mut self) -> Res<()> {
        match menu(
            "File",
            &[
                "Open image",
                "New canvas",
                "Paste from clipboard",
                "Open project",
                "Save project",
                "Save as",
                "Print",
                "Save to history",
                "Capture history",
                "Recognize text",
                "Remove background",
                "Analyze colors",
                "Close tab",
            ],
        )? {
            0 => self.open_tab(pick(IMAGES)?)?,
            1 => self.add(Document::new(blank()?), "Untitled".into()),
            2 => self.add(Document::new(clipboard_image()?), "Clipboard".into()),
            3 => self.open_tab(pick("Picarina project|*.picarina")?)?,
            4 => {
                project::write(self.doc())?;
                self.tab_mut().dirty = false;
                self.status = "Project saved".into()
            }
            5 => self.save_to(true)?,
            6 => print_image(&self.doc().render()?)?,
            7 => {
                storage::protect_project(project::pack(self.doc())?, self.prefs)?;
                self.status = "Saved to history".into()
            }
            8 => project::browse(self.prefs, false)?,
            9 => recognition::review(&self.doc().render()?, self.prefs)?,
            10 => {
                let mut img = (*self.doc().src).clone();
                segmentation::choose(&mut img, self.prefs)?;
                self.change().src = Arc::new(img);
            }
            11 => appearance::analyze(&self.doc().render()?)?,
            12 => self.close(self.active)?,
            _ => (),
        }
        Ok(())
    }
    fn save_to(&mut self, ask: bool) -> Res<()> {
        let img = self.doc().render()?;
        let path = if ask {
            save_as(&img, self.prefs)?
        } else {
            save(&img, self.prefs)?
        };
        self.status = format!("Saved {}", path.display());
        self.tab_mut().dirty = false;
        Ok(())
    }
    fn layer(&mut self, op: usize) -> Res<()> {
        if op == 6 {
            let image = self.doc().render()?;
            *self.change() = Document::new(image);
            self.reset();
            return Ok(());
        }
        if op == 7 {
            let img = load(&pick(IMAGES)?)?;
            self.paste(img);
            return Ok(());
        }
        let i = self
            .tab()
            .selected
            .or_else(|| self.doc().layers.len().checked_sub(1))
            .ok_or("Draw or insert a layer first.")?;
        if self.doc().layers[i].m["Style"]["Locked"] == true && !matches!(op, 4 | 5 | 8) {
            return Err("Unlock this layer first.".into());
        }
        match op {
            0 | 1 => {
                let j = if op == 0 {
                    (i + 1).min(self.doc().layers.len() - 1)
                } else {
                    i.saturating_sub(1)
                };
                self.change().layers.swap(i, j);
                self.tab_mut().selected = Some(j)
            }
            2 => {
                let mut l = self.doc().layers[i].clone();
                l.translate(12., 12.);
                self.change().layers.push(l);
                self.tab_mut().selected = Some(self.doc().layers.len() - 1)
            }
            3 => {
                self.change().layers.remove(i);
                self.tab_mut().selected = None
            }
            4 | 5 => {
                let key = if op == 4 { "Hidden" } else { "Locked" };
                let value = self.doc().layers[i].m["Style"][key] != true;
                self.change().layers[i].m["Style"][key] = json!(value);
            }
            8 => {
                let s = &self.doc().layers[i].m["Style"];
                let v = action_form(
                    "Layer properties",
                    vec![
                        input("Name", s["Name"].as_str().unwrap_or("")),
                        choice(
                            "Blend",
                            &BLENDS,
                            BLENDS.iter().position(|b| s["Blend"] == *b).unwrap_or(0),
                        ),
                        choice(
                            "Effect",
                            &EFFECTS,
                            EFFECTS.iter().position(|b| s["Effect"] == *b).unwrap_or(0),
                        ),
                        number_field("Strength", num(s, "Amount", 20.), -100..=100, 1, ""),
                        switch("Hidden", s["Hidden"] == true),
                        switch("Locked", s["Locked"] == true),
                    ],
                    "Apply",
                )?;
                let style = &mut self.change().layers[i].m["Style"];
                style["Name"] = v[0].clone();
                style["Blend"] = json!(BLENDS[index_of(&v[1]).min(BLENDS.len() - 1)]);
                style["Effect"] = json!(EFFECTS[index_of(&v[2]).min(EFFECTS.len() - 1)]);
                style["Amount"] = json!(v[3]
                    .as_str()
                    .unwrap_or("")
                    .parse::<i32>()
                    .unwrap_or(20)
                    .clamp(-100, 100));
                style["Hidden"] = json!(v[4] == "true");
                style["Locked"] = json!(v[5] == "true");
            }
            _ => (),
        }
        Ok(())
    }
    fn paste(&mut self, img: RgbaImage) {
        let mut layer = self.defaults[9].clone();
        let f = (self.doc().src.width() as f64 / img.width() as f64)
            .min(self.doc().src.height() as f64 / img.height() as f64)
            .min(1.);
        layer.set(0., 0., img.width() as f64 * f, img.height() as f64 * f);
        layer.asset = Some(Arc::new(img));
        self.change().layers.push(layer);
        self.select_tool(0);
        self.tab_mut().selected = Some(self.doc().layers.len() - 1);
    }
    fn transform(&mut self, cmd: u32) -> Res<()> {
        let img = &self.doc().src;
        let (w, h) = img.dimensions();
        if cmd == 48 {
            let val = action_form(
                "Resize image",
                vec![
                    number_field("Width", w, 1..=65535, 1, " px"),
                    number_field("Height", h, 1..=65535, 1, " px"),
                ],
                "Resize",
            )?;
            let (nw, nh) = dimensions(&val)?;
            let raw = crate::raster::scale(img, w, h, nw, nh).ok_or("Resize failed")?;
            let (sx, sy) = (nw as f64 / w as f64, nh as f64 / h as f64);
            let dst = self.change();
            dst.src = Arc::new(RgbaImage::from_raw(nw, nh, raw).unwrap());
            for l in &mut dst.layers {
                l.transform(|x, y| (x * sx, y * sy));
                for key in ["Width", "Radius", "Size"] {
                    if let Some(n) = l.m[key].as_f64() {
                        l.m[key] = json!(n * (sx * sy).sqrt())
                    }
                }
            }
        } else {
            let cw = cmd == 47;
            let rotate = |img: &RgbaImage| {
                if cw {
                    image::imageops::rotate90(img)
                } else {
                    image::imageops::rotate270(img)
                }
            };
            let img = rotate(img);
            let dst = self.change();
            dst.src = Arc::new(img);
            for l in &mut dst.layers {
                l.transform(|x, y| {
                    if cw {
                        (h as f64 - y, x)
                    } else {
                        (y, w as f64 - x)
                    }
                });
                for asset in [&mut l.asset, &mut l.mask].into_iter().flatten() {
                    *asset = Arc::new(rotate(asset))
                }
            }
        }
        self.reset();
        Ok(())
    }
    fn finish_or_crop(&mut self) -> Res<()> {
        if let Some(rect) = self.selection {
            let (x, y, w, h) = self.doc().region(rect)?;
            let src = &self.doc().src;
            if self.tool == 22 {
                let horizontal = w >= h;
                let (a, b) = if horizontal {
                    (src.width(), src.height() - h)
                } else {
                    (src.width() - w, src.height())
                };
                crate::rgba_len(a, b).ok_or("Select a smaller strip.")?;
                let img = RgbaImage::from_fn(a, b, |u, v| {
                    src[(
                        if !horizontal && u >= x { u + w } else { u },
                        if horizontal && v >= y { v + h } else { v },
                    )]
                });
                let dst = self.change();
                dst.src = Arc::new(img);
                for l in &mut dst.layers {
                    l.transform(|u, v| {
                        if horizontal {
                            (
                                u,
                                if v > y as f64 {
                                    (v - h as f64).max(y as f64)
                                } else {
                                    v
                                },
                            )
                        } else {
                            (
                                if u > x as f64 {
                                    (u - w as f64).max(x as f64)
                                } else {
                                    u
                                },
                                v,
                            )
                        }
                    })
                }
            } else {
                let img = image::imageops::crop_imm(&**src, x, y, w, h).to_image();
                let dst = self.change();
                dst.src = Arc::new(img);
                for l in &mut dst.layers {
                    l.translate(-(x as f64), -(y as f64));
                }
            }
            self.reset();
        } else if self.finish {
            self.done = true;
        }
        Ok(())
    }
    fn backdrop(&mut self) -> Res<()> {
        let s = &self.doc().background;
        let v = action_form(
            "Backdrop",
            vec![
                choice(
                    "Style",
                    &["None", "Transparent", "Solid", "Gradient", "Image"],
                    num(s, "Mode", 3.) as usize,
                ),
                number_field("Padding", num(s, "Padding", 60.), 0..=6000, 1, " px"),
                number_field("Radius", num(s, "Radius", 16.), 0..=6000, 1, " px"),
                number_field("Shadow", num(s, "Shadow", 22.), 0..=160, 1, " px"),
                input("Start color", s["Start"].as_str().unwrap_or("#7FADFF")),
                input("End color", s["End"].as_str().unwrap_or("#6253C3")),
                number_field("Angle", num(s, "Angle", 35.), 0..=359, 1, "°"),
                choice(
                    "Aspect ratio",
                    &["Original", "1:1", "16:9", "4:3", "9:16", "3:2"],
                    num(s, "Ratio", 0.) as usize,
                ),
            ],
            "Apply",
        )?;
        let mode = index_of(&v[0]);
        let bg = if mode == 4 {
            Some(Arc::new(load(&pick(IMAGES)?)?))
        } else {
            None
        };
        let model = json!({"Mode":mode,"Padding":index_of(&v[1]).min(6000),"Radius":index_of(&v[2]).min(6000),"Shadow":index_of(&v[3]).min(160),"Start":v[4],"End":v[5],"Angle":index_of(&v[6])%360,"Ratio":index_of(&v[7])});
        let preview = appearance::editor_frame(&self.doc().paint()?, &model, bg.as_deref())?;
        let dst = self.change();
        dst.background = model;
        dst.backdrop = bg;
        self.view.fit();
        self.cache = Some(Arc::new(preview));
        Ok(())
    }
    fn shortcut(&mut self, chord: u32) -> Res<()> {
        let key = chord & 255;
        let ctrl = chord & 256 != 0;
        let shift = chord & 512 != 0;
        if key == 27 {
            if self.tool != 0 || self.tab().selected.is_some() {
                self.select_tool(0);
                return Ok(());
            }
            return self.action(41, &Value::Null);
        }
        if key == 13 {
            return self.finish_or_crop();
        }
        if key == 46 {
            return self.layer(3);
        }
        if (37..=40).contains(&key) {
            let step = if shift { 10. } else { 1. };
            let (dx, dy) = match key {
                37 => (-step, 0.),
                38 => (0., -step),
                39 => (step, 0.),
                _ => (0., step),
            };
            if let Some(i) = self.tab().selected {
                if self.doc().layers[i].m["Style"]["Locked"] != true {
                    self.change().layers[i].translate(dx, dy)
                }
            }
            return Ok(());
        }
        if ctrl {
            let cmd = match key {
                90 => {
                    if shift {
                        45
                    } else {
                        44
                    }
                }
                89 => 45,
                83 => return self.save_to(shift),
                67 => 54,
                68 => return self.layer(2),
                79 => return self.open_tab(pick(IMAGES)?),
                78 => {
                    self.add(Document::new(blank()?), "Untitled".into());
                    return Ok(());
                }
                80 if shift => return print_image(&self.doc().render()?),
                80 => 52,
                86 => {
                    self.paste(clipboard_image()?);
                    return Ok(());
                }
                87 => return self.close(self.active),
                82 | 70 if shift => return self.layer(6),
                82 => 47,
                49 => 58,
                48 => 59,
                187 => 57,
                189 => 56,
                75 => return dispatch("capture-settings", self.prefs, 0),
                9 => {
                    self.active = (self.active + if shift { self.tabs.len() - 1 } else { 1 })
                        % self.tabs.len();
                    self.reset();
                    return Ok(());
                }
                _ => return Ok(()),
            };
            return self.action(cmd, &Value::Null);
        }
        if let Some(i) = TOOLS.iter().position(|t| {
            let configured = self.prefs["ToolKeys"][t.0].as_str();
            match configured {
                Some("None") => false,
                Some(v) if v.len() == 1 => v.as_bytes()[0] as u32 == key,
                _ => t.3 == key,
            }
        }) {
            self.select_tool(i)
        }
        Ok(())
    }
    pub(super) fn action(&mut self, code: u32, v: &Value) -> Res<()> {
        match code {
            20 => self.inspect(v, None)?,
            30 => self.open_tab(PathBuf::from(v.as_str().unwrap_or("")))?,
            31 => self.paste(clipboard_image()?),
            40 => self.pointer(v)?,
            41 => {
                if self.prefs["ConfirmExit"] == false
                    || !self.tabs.iter().any(|t| t.dirty)
                    || confirm(
                        "Discard edits?",
                        "One or more images have unsaved changes.",
                        "Discard",
                    )?
                {
                    self.closed = true
                }
            }
            42 => self.file_menu()?,
            43 => {
                let img = grab(5)?.img;
                self.add(Document::new(img), "Capture".into());
            }
            44 | 45 => {
                self.tab_mut().undo(code == 45);
                self.cache = None;
                self.selection = None;
                self.drag = None;
            }
            46..=48 => self.transform(code)?,
            49 | 62 => {
                let op = menu(
                    "Layers",
                    &[
                        "Move up",
                        "Move down",
                        "Duplicate",
                        "Delete",
                        "Toggle visibility",
                        "Toggle lock",
                        "Flatten layers",
                        "Insert image",
                        "Layer properties",
                    ],
                )?;
                self.layer(op)?;
            }
            50 => {
                let v = action_form(
                    "Image effects",
                    vec![
                        choice("Effect", &EFFECTS, 1),
                        number_field("Strength", 20, -100..=100, 1, ""),
                    ],
                    "Apply",
                )?;
                let effect = EFFECTS[index_of(&v[0]).min(EFFECTS.len() - 1)];
                let mut img = (*self.doc().src).clone();
                filter(
                    &mut img,
                    effect,
                    v[1].as_str().unwrap_or("").parse::<i32>().unwrap_or(20),
                )?;
                self.change().src = Arc::new(img);
            }
            51 => self.backdrop()?,
            52 => recognition::pin(&self.doc().render()?, None, self.prefs)?,
            53 => self.save_to(false)?,
            54 => {
                let img = self.doc().render()?;
                copy_image(&img)?;
                self.tab_mut().dirty = false;
                self.status = "Image copied".into();
                if self.prefs["CloseOnCopy"] == true {
                    self.close(self.active)?
                }
            }
            55 | 120 => self.finish_or_crop()?,
            56 => self.zoom(1. / 1.2),
            57 => self.zoom(1.2),
            58 => self.view.fit(),
            59 => {
                self.view.fit();
                self.view.scale = 1.;
            }
            60 => {
                let mut fields = vec![switch("Single column", self.single)];
                for &k in &ORDER {
                    fields.push(switch(TOOLS[k].1, self.tools.contains(&k)))
                }
                let answers = action_form("Toolbar", fields, "Apply")?;
                self.single = answers[0] == "true";
                self.tools = ORDER
                    .into_iter()
                    .enumerate()
                    .filter(|(i, k)| *k == 0 || answers[i + 1] == "true")
                    .map(|(_, k)| k)
                    .collect();
                let root = data_dir();
                std::fs::create_dir_all(&root).map_err(|e| e.to_string())?;
                let mut latest = crate::capture_config::read(&root)?;
                latest["HiddenTools"] = json!(ORDER
                    .iter()
                    .filter(|k| !self.tools.contains(k))
                    .map(|&k| TOOLS[k].0)
                    .collect::<Vec<_>>());
                latest["SingleColumn"] = json!(self.single);
                crate::capture_config::write(
                    &root,
                    "Capture.json",
                    &serde_json::to_vec(&latest).map_err(|e| e.to_string())?,
                )?;
                if !self.tools.contains(&self.tool) {
                    self.select_tool(0)
                }
            }
            61 => report("Editor shortcuts", HELP)?,
            100..=106 => self.inspect(v, Some((code - 100) as usize))?,
            110..=113 => self.layer((code - 110) as usize)?,
            200..=999999 => {
                let i = ((code - 200) / 2) as usize;
                if i < self.doc().layers.len() {
                    self.select_tool(0);
                    self.tab_mut().selected = Some(i);
                    if code % 2 == 1 {
                        self.layer(8)?
                    }
                }
            }
            1000000..=1999999 => {
                if let Some(&k) = self.tools.get((code - 1000000) as usize) {
                    self.select_tool(k)
                }
            }
            2000000..=2999999 => {
                let i = ((code - 2000000) / 2) as usize;
                if i < self.tabs.len() {
                    if code % 2 == 1 {
                        self.close(i)?
                    } else {
                        self.active = i;
                        self.reset()
                    }
                }
            }
            3000000.. => self.shortcut(code - 3000000)?,
            _ => (),
        }
        Ok(())
    }
}

const HELP:&str="V selects a layer. A draws an arrow. F draws freehand. T adds text. C crops. Press Enter to apply a selection. Use Ctrl+Z to undo and Ctrl+Shift+Z to redo. Ctrl+S saves the image. Ctrl+Shift+S opens Save as.";
