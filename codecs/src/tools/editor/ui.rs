use super::*;
pub(super) const SWATCHES: [u32; 7] = [
    0xff535f, 0xff9b38, 0xffdc47, 0x3ad98b, 0x4196ff, 0xffffff, 0x101218,
];
fn slider(label: &str, v: f64, min: i32, max: i32) -> Value {
    json!({"kind":"slider","label":label,"value":format!("{v:.0}"),"min":min,"max":max})
}
fn label_field(s: &str) -> Value {
    json!({"kind":"label","label":s})
}
impl Editor<'_> {
    fn properties(&self) -> Vec<Value> {
        let selected = self.tab().selected;
        let layer = selected
            .map(|i| &self.doc().layers[i])
            .unwrap_or(&self.defaults[self.tool]);
        let m = &layer.m;
        let k = layer.kind();
        let mut fields = vec![label_field(TOOLS[k].1)];
        if k == 0 {
            fields.push(label_field(
                "Click a layer to select it. Drag it to reposition.",
            ));
        }
        if k == 24 {
            fields.push(label_field("Drag the canvas to pan. Scroll to zoom."));
        }
        if k == 23 {
            fields.push(label_field("Click a pixel to copy its color."));
        }
        if k == 10 {
            fields.push(label_field(
                "Click a source, then drag the destination. Ctrl-click to change source.",
            ));
        }
        if k == 21 || k == 22 {
            fields.push(label_field("Select a region, then press Enter."));
            fields.push(json!({"kind":"button","label":"Apply selection","value":"20"}));
        }
        if matches!(k,1..=8|11..=13|20) {
            fields.push(input("Color", m["Color"].as_str().unwrap_or("#FF535F")));
            fields
                .push(json!({"kind":"swatches","min":0,"choices":SWATCHES.map(|n|n.to_string())}));
        }
        if matches!(k,1..=5|7|8|15..=17|20) {
            fields.push(slider("Width", num(m, "Width", 4.), 1, 64));
        }
        if matches!(k, 6..=8 | 11 | 20) {
            fields.push(slider("Size", num(m, "Size", 22.), 6, 160));
        }
        if matches!(k, 6 | 7 | 11) {
            fields.push(input("Text", m["Text"].as_str().unwrap_or("")));
            fields.push(switch("Bold", m["Bold"] != false));
        }
        if matches!(k, 1 | 2 | 6 | 7) {
            fields.push(switch("Filled", m["Filled"] == true));
            if m["Filled"] == true {
                fields.push(input("Fill", m["Fill"].as_str().unwrap_or("#172239")));
            }
        }
        if matches!(k, 1 | 7 | 13) {
            fields.push(slider("Radius", num(m, "Radius", 6.), 0, 90));
        }
        if k == 4 {
            fields.push(switch("Double arrow", m["DoubleArrow"] == true))
        }
        if matches!(k, 3 | 4) {
            fields.push(slider("Bend", num(m, "Bend", 0.), -150, 150))
        }
        if k == 17 {
            fields.push(slider("Zoom", num(m, "Zoom", 2.), 1, 10));
        }
        if k > 0 && k < 21 && k != 19 {
            fields.push(slider("Opacity", num(m, "Opacity", 1.) * 100., 0, 100));
        }
        fields.push(label_field("Layers"));
        if selected.is_some() {
            fields.push(json!({"kind":"layerActions","min":10}));
        }
        if self.doc().layers.is_empty() {
            fields.push(label_field("Draw on the image to add a layer."));
        }
        for (i, l) in self.doc().layers.iter().enumerate().rev() {
            let mut title = l.m["Style"]["Name"]
                .as_str()
                .filter(|s| !s.is_empty())
                .unwrap_or(TOOLS[l.kind()].1)
                .to_owned();
            if l.m["Style"]["Hidden"] == true {
                title += " (hidden)"
            } else if l.m["Style"]["Locked"] == true {
                title += " (locked)"
            }
            let icon = self
                .tools
                .iter()
                .position(|k| *k == l.kind())
                .map_or(-1, |j| j as i32);
            fields.push(json!({"kind":"layer","label":title,"value":(100+i*2).to_string(),"min":icon,"max":if selected==Some(i){1}else{0}}));
        }
        fields
    }
    pub(super) fn inspect(&mut self, reply: &Value, swatch: Option<usize>) -> Res<()> {
        let i = self.tab().selected;
        let mut layer = i
            .map(|i| self.doc().layers[i].clone())
            .unwrap_or_else(|| self.defaults[self.tool].clone());
        if layer.m["Style"]["Locked"] == true {
            return Ok(());
        }
        let mut changed = false;
        for (f, v) in self
            .fields
            .iter()
            .zip(reply.as_array().into_iter().flatten())
        {
            if &f["value"] == v {
                continue;
            }
            let key = f["label"].as_str().unwrap_or("");
            let raw = v.as_str().unwrap_or("");
            let value = match key {
                "Color" | "Fill" => {
                    appearance::parse_color(raw)?;
                    json!(raw)
                }
                "Text" => json!(raw),
                "Bold" | "Filled" | "Double arrow" => json!(raw == "true"),
                "Width" | "Radius" | "Zoom" | "Bend" | "Size" | "Opacity" => {
                    let n = raw.parse::<i32>().map_err(|_| "Invalid number")?.clamp(
                        f["min"].as_i64().unwrap_or(0) as i32,
                        f["max"].as_i64().unwrap_or(100) as i32,
                    );
                    if key == "Opacity" {
                        json!(n as f64 / 100.)
                    } else {
                        json!(n)
                    }
                }
                _ => continue,
            };
            layer.m[key.replace(' ', "")] = value;
            changed = true;
        }
        if let Some(j) = swatch {
            layer.m["Color"] = json!(format!("#{:06X}", SWATCHES[j]));
            changed = true
        }
        if changed {
            let k = layer.kind();
            if let Some(i) = i {
                self.change().layers[i] = layer.clone();
            }
            for key in [
                "Color",
                "Width",
                "Radius",
                "Zoom",
                "Bend",
                "Opacity",
                "DoubleArrow",
                "Size",
                "Bold",
                "Filled",
                "Fill",
            ] {
                if !layer.m[key].is_null() {
                    self.defaults[k].m[key] = layer.m[key].clone()
                }
            }
            if i.is_none() {
                self.defaults[k] = layer;
            }
        }
        Ok(())
    }
    pub(super) fn snapshot(&mut self) -> Res<(Value, RgbaImage)> {
        let (img, z) = self.viewport()?;
        let fields = self.properties();
        self.fields = fields.clone();
        let titles: Vec<_> = self.tools.iter().map(|&i| TOOLS[i].1).collect();
        let icons: Vec<_> = self.tools.iter().map(|&i| icon(TOOLS[i].2)).collect();
        let tabs: Vec<_> = self
            .tabs
            .iter()
            .map(|t| {
                if t.dirty {
                    format!("{} (edited)", t.name)
                } else {
                    t.name.clone()
                }
            })
            .collect();
        let dims = self.cache.as_ref().unwrap().dimensions();
        let canvas = json!({"tools":titles,"icons":icons,"selected":self.tools.iter().position(|k|*k==self.tool).map_or(-1,|v|v as i32),"single":self.single,"tabs":tabs,"tab":self.active,"status":self.status,"dimensions":format!("{} x {} px",dims.0,dims.1),"zoom":format!("{:.0}%",z*100.),"done":self.finish,"copy_path":icon("copy"),"can_undo":!self.tab().undo.is_empty(),"can_redo":!self.tab().redo.is_empty()});
        Ok((
            json!({"kind":"dialog","title":"Image editor","width":1260,"height":840,"fields":fields,"editor":true,"canvas":canvas,"allow_drop":true}),
            img,
        ))
    }
}
