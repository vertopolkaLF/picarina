use super::*;
pub(super) const SWATCHES: [u32; 7] = [
    0xff535f, 0xff9b38, 0xffdc47, 0x3ad98b, 0x4196ff, 0xffffff, 0x101218,
];

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub(super) enum PropertyKey {
    Color,
    Fill,
    Text,
    Bold,
    Filled,
    DoubleArrow,
    Width,
    Radius,
    Zoom,
    Bend,
    Size,
    Opacity,
}

impl PropertyKey {
    pub(super) fn json_key(self) -> &'static str {
        match self {
            Self::Color => "Color",
            Self::Fill => "Fill",
            Self::Text => "Text",
            Self::Bold => "Bold",
            Self::Filled => "Filled",
            Self::DoubleArrow => "DoubleArrow",
            Self::Width => "Width",
            Self::Radius => "Radius",
            Self::Zoom => "Zoom",
            Self::Bend => "Bend",
            Self::Size => "Size",
            Self::Opacity => "Opacity",
        }
    }
}

#[derive(Clone)]
pub(super) struct InspectorField {
    pub(super) field: Value,
    pub(super) key: Option<PropertyKey>,
}

impl InspectorField {
    fn plain(field: Value) -> Self {
        Self { field, key: None }
    }
    fn bound(key: PropertyKey, field: Value) -> Self {
        Self {
            field,
            key: Some(key),
        }
    }
}

fn slider(label: &str, v: f64, min: i32, max: i32) -> Value {
    json!({"kind":"slider","label":label,"value":format!("{v:.0}"),"min":min,"max":max})
}
fn label_field(s: &str) -> InspectorField {
    InspectorField::plain(json!({"kind":"label","label":s}))
}
impl Editor<'_> {
    pub(super) fn tool_properties(&self) -> Vec<InspectorField> {
        let lang = self.lang;
        let selected = self.tab().selected;
        let layer = selected
            .map(|i| &self.doc().layers[i])
            .unwrap_or(&self.defaults[self.tool]);
        let m = &layer.m;
        let k = layer.kind();
        let mut fields = vec![label_field(tool_label(lang, k))];
        if k == 0 {
            fields.push(label_field(tr_editor_hint_select(lang)));
        }
        if k == 24 {
            fields.push(label_field(tr_editor_hint_pan(lang)));
        }
        if k == 23 {
            fields.push(label_field(tr_editor_hint_pick(lang)));
        }
        if k == 10 {
            fields.push(label_field(tr_editor_hint_clone(lang)));
        }
        if k == 21 || k == 22 {
            fields.push(label_field(tr_editor_hint_region(lang)));
            fields.push(InspectorField::plain(
                json!({"kind":"button","label":tr_editor_action_apply_selection(lang),"value":"20"}),
            ));
        }
        if matches!(k, 1..=8 | 11..=13 | 20) {
            fields.push(InspectorField::bound(
                PropertyKey::Color,
                input(
                    tr_editor_field_color(lang),
                    m["Color"].as_str().unwrap_or("#FF535F"),
                ),
            ));
            fields.push(InspectorField::plain(
                json!({"kind":"swatches","min":0,"choices":SWATCHES.map(|n|n.to_string())}),
            ));
        }
        if matches!(k, 1..=5 | 7 | 8 | 15..=17 | 20) {
            fields.push(InspectorField::bound(
                PropertyKey::Width,
                slider(tr_editor_field_width(lang), num(m, "Width", 4.), 1, 64),
            ));
        }
        if matches!(k, 6..=8 | 11 | 20) {
            fields.push(InspectorField::bound(
                PropertyKey::Size,
                slider(tr_editor_field_size(lang), num(m, "Size", 22.), 6, 160),
            ));
        }
        if matches!(k, 6 | 7 | 11) {
            fields.push(InspectorField::bound(
                PropertyKey::Text,
                input(tr_editor_field_text(lang), m["Text"].as_str().unwrap_or("")),
            ));
            fields.push(InspectorField::bound(
                PropertyKey::Bold,
                switch(tr_editor_field_bold(lang), m["Bold"] != false),
            ));
        }
        if matches!(k, 1 | 2 | 6 | 7) {
            fields.push(InspectorField::bound(
                PropertyKey::Filled,
                switch(tr_editor_field_filled(lang), m["Filled"] == true),
            ));
            if m["Filled"] == true {
                fields.push(InspectorField::bound(
                    PropertyKey::Fill,
                    input(
                        tr_editor_field_fill(lang),
                        m["Fill"].as_str().unwrap_or("#172239"),
                    ),
                ));
            }
        }
        if matches!(k, 1 | 7 | 13) {
            fields.push(InspectorField::bound(
                PropertyKey::Radius,
                slider(tr_editor_field_radius(lang), num(m, "Radius", 6.), 0, 90),
            ));
        }
        if k == 4 {
            fields.push(InspectorField::bound(
                PropertyKey::DoubleArrow,
                switch(tr_editor_field_double_arrow(lang), m["DoubleArrow"] == true),
            ));
        }
        if matches!(k, 3 | 4) {
            fields.push(InspectorField::bound(
                PropertyKey::Bend,
                slider(tr_editor_field_bend(lang), num(m, "Bend", 0.), -150, 150),
            ));
        }
        if k == 17 {
            fields.push(InspectorField::bound(
                PropertyKey::Zoom,
                slider(tr_editor_field_zoom(lang), num(m, "Zoom", 2.), 1, 10),
            ));
        }
        if k > 0 && k < 21 && k != 19 {
            fields.push(InspectorField::bound(
                PropertyKey::Opacity,
                slider(
                    tr_editor_field_opacity(lang),
                    num(m, "Opacity", 1.) * 100.,
                    0,
                    100,
                ),
            ));
        }
        fields
    }
    fn properties(&self) -> Vec<InspectorField> {
        let mut fields = self.tool_properties();
        let lang = self.lang;
        let selected = self.tab().selected;
        fields.push(label_field(tr_editor_bar_layers(lang)));
        if selected.is_some() {
            fields.push(InspectorField::plain(
                json!({"kind":"layerActions","min":10}),
            ));
        }
        if self.doc().layers.is_empty() {
            fields.push(label_field(tr_editor_hint_layers_empty(lang)));
        }
        for (i, l) in self.doc().layers.iter().enumerate().rev() {
            let base = l.m["Style"]["Name"]
                .as_str()
                .filter(|s| !s.is_empty())
                .unwrap_or_else(|| tool_label(lang, l.kind()));
            let title = if l.m["Style"]["Hidden"] == true {
                tr_editor_layer_hidden_label(lang, base)
            } else if l.m["Style"]["Locked"] == true {
                tr_editor_layer_locked_label(lang, base)
            } else {
                base.to_owned()
            };
            let icon = self
                .tools
                .iter()
                .position(|k| *k == l.kind())
                .map_or(-1, |j| j as i32);
            fields.push(InspectorField::plain(
                json!({"kind":"layer","label":title,"value":(100+i*2).to_string(),"min":icon,"max":if selected==Some(i){1}else{0}}),
            ));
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
        for (entry, v) in self
            .fields
            .iter()
            .zip(reply.as_array().into_iter().flatten())
        {
            let Some(prop) = entry.key else {
                continue;
            };
            let f = &entry.field;
            if &f["value"] == v {
                continue;
            }
            let raw = v.as_str().unwrap_or("");
            let value = match prop {
                PropertyKey::Color | PropertyKey::Fill => {
                    appearance::parse_color(raw)?;
                    json!(raw)
                }
                PropertyKey::Text => json!(raw),
                PropertyKey::Bold | PropertyKey::Filled | PropertyKey::DoubleArrow => {
                    json!(raw == "true")
                }
                PropertyKey::Width
                | PropertyKey::Radius
                | PropertyKey::Zoom
                | PropertyKey::Bend
                | PropertyKey::Size
                | PropertyKey::Opacity => {
                    let n = raw
                        .parse::<i32>()
                        .map_err(|_| tr_editor_error_invalid_number(self.lang))?
                        .clamp(
                            f["min"].as_i64().unwrap_or(0) as i32,
                            f["max"].as_i64().unwrap_or(100) as i32,
                        );
                    if prop == PropertyKey::Opacity {
                        json!(n as f64 / 100.)
                    } else {
                        json!(n)
                    }
                }
            };
            layer.m[prop.json_key()] = value;
            changed = true;
        }
        if let Some(j) = swatch {
            layer.m["Color"] = json!(format!("#{:06X}", SWATCHES[j]));
            changed = true
        }
        if changed {
            let k = layer.kind();
            if matches!(k, 6 | 7 | 11) && layer.m["AutoSize"] == true {
                layer.fit_text();
            }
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
        let lang = self.lang;
        let (img, z) = self.viewport()?;
        let fields = self.properties();
        let json_fields: Vec<Value> = fields.iter().map(|entry| entry.field.clone()).collect();
        self.fields = fields;
        let titles: Vec<_> = self.tools.iter().map(|&i| tool_label(lang, i)).collect();
        let icons: Vec<_> = self.tools.iter().map(|&i| icon(TOOLS[i].icon)).collect();
        let tabs: Vec<_> = self
            .tabs
            .iter()
            .map(|t| {
                if t.dirty {
                    tr_editor_tab_edited(lang, &t.name)
                } else {
                    t.name.clone()
                }
            })
            .collect();
        let dims = self.cache.as_ref().unwrap().dimensions();
        let dimensions = tr_editor_dimensions_px(lang, &dims.1.to_string(), &dims.0.to_string());
        let canvas = json!({
            "tools":titles, "icons":icons,
            "selected":self.tools.iter().position(|k|*k==self.tool).map_or(-1,|v|v as i32),
            "single":self.single, "tabs":tabs, "tab":self.active, "status":self.status,
            "dimensions":dimensions, "zoom":format!("{:.0}%",z*100.), "done":self.finish,
            "copy_path":icon("copy"), "can_undo":!self.tab().undo.is_empty(),
            "can_redo":!self.tab().redo.is_empty(), "has_layer":self.tab().selected.is_some(),
            "has_region":self.selection.is_some(), "can_reset":self.tool != 0 || self.tab().selected.is_some(),
        });
        Ok((
            json!({"kind":"dialog","title":tr_editor_title(lang),"width":1260,"height":840,"fields":json_fields,"editor":true,"canvas":canvas,"allow_drop":true}),
            img,
        ))
    }
}
