use super::*;
mod annotation;

pub(super) const EFFECTS: [&str; 28] = [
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

pub(super) const BLENDS: [&str; 10] = [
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

pub(super) fn effect_labels(lang: UiLang) -> [&'static str; 28] {
    [
        tr_editor_effect_original(lang),
        tr_editor_effect_grayscale(lang),
        tr_editor_effect_invert(lang),
        tr_editor_effect_sepia(lang),
        tr_editor_effect_brightness(lang),
        tr_editor_effect_contrast(lang),
        tr_editor_effect_saturation(lang),
        tr_editor_effect_gamma(lang),
        tr_editor_effect_threshold(lang),
        tr_editor_effect_sharpen(lang),
        tr_editor_effect_blur(lang),
        tr_editor_effect_pixelate(lang),
        tr_editor_effect_vignette(lang),
        tr_editor_effect_warmth(lang),
        tr_editor_effect_noise(lang),
        tr_editor_effect_posterize(lang),
        tr_editor_effect_edge_detection(lang),
        tr_editor_effect_emboss(lang),
        tr_editor_effect_opacity(lang),
        tr_editor_effect_remove_edge_color(lang),
        tr_editor_effect_exposure(lang),
        tr_editor_effect_vibrance(lang),
        tr_editor_effect_hue(lang),
        tr_editor_effect_shadows(lang),
        tr_editor_effect_highlights(lang),
        tr_editor_effect_solarize(lang),
        tr_editor_effect_duotone(lang),
        tr_editor_effect_trim_borders(lang),
    ]
}

pub(super) fn blend_labels(lang: UiLang) -> [&'static str; 10] {
    [
        tr_editor_blend_normal(lang),
        tr_editor_blend_multiply(lang),
        tr_editor_blend_screen(lang),
        tr_editor_blend_overlay(lang),
        tr_editor_blend_darken(lang),
        tr_editor_blend_lighten(lang),
        tr_editor_blend_difference(lang),
        tr_editor_blend_add(lang),
        tr_editor_blend_subtract(lang),
        tr_editor_blend_exclusion(lang),
    ]
}

pub(super) fn backdrop_style_labels(lang: UiLang) -> [&'static str; 5] {
    [
        tr_editor_backdrop_style_none(lang),
        tr_editor_backdrop_style_transparent(lang),
        tr_editor_backdrop_style_solid(lang),
        tr_editor_backdrop_style_gradient(lang),
        tr_editor_backdrop_style_image(lang),
    ]
}

pub(super) fn backdrop_ratio_labels(lang: UiLang) -> [&'static str; 6] {
    [
        tr_editor_backdrop_ratio_original(lang),
        "1:1",
        "16:9",
        "4:3",
        "9:16",
        "3:2",
    ]
}

pub(super) fn file_menu_options(lang: UiLang) -> [&'static str; 12] {
    [
        tr_editor_open_image(lang),
        tr_editor_file_open_project(lang),
        tr_editor_open_paste_clipboard(lang),
        tr_editor_open_new_canvas(lang),
        tr_editor_bar_save(lang),
        tr_editor_file_save_as(lang),
        tr_editor_file_save_project(lang),
        tr_editor_file_print(lang),
        tr_editor_file_close_tab(lang),
        tr_editor_file_capture_settings(lang),
        tr_editor_file_previous_tab(lang),
        tr_editor_file_next_tab(lang),
    ]
}

pub(super) fn image_menu_options(lang: UiLang) -> [(u32, &'static str); 8] {
    [
        (48, tr_editor_bar_resize(lang)),
        (46, tr_editor_bar_rotate_left(lang)),
        (47, tr_editor_bar_rotate_right(lang)),
        (50, tr_editor_bar_effects(lang)),
        (51, tr_editor_bar_backdrop(lang)),
        (64, tr_editor_file_remove_background(lang)),
        (65, tr_editor_file_analyze_colors(lang)),
        (52, tr_editor_bar_pin(lang)),
    ]
}

pub(super) fn layer_menu_options(lang: UiLang) -> [&'static str; 13] {
    [
        tr_editor_layer_move_up(lang),
        tr_editor_layer_move_down(lang),
        tr_editor_layer_duplicate(lang),
        tr_editor_layer_delete(lang),
        tr_editor_layer_toggle_visibility(lang),
        tr_editor_layer_toggle_lock(lang),
        tr_editor_layer_flatten(lang),
        tr_editor_tool_image(lang),
        tr_editor_layer_properties_title(lang),
        tr_editor_layer_front(lang),
        tr_editor_layer_back(lang),
        tr_editor_layer_nudge(lang),
        tr_editor_layer_paste(lang),
    ]
}

pub(super) fn layer_properties_fields(lang: UiLang, s: &Value) -> Vec<Value> {
    let blends = blend_labels(lang);
    let effects = effect_labels(lang);
    vec![
        input(tr_editor_field_name(lang), s["Name"].as_str().unwrap_or("")),
        choice(
            tr_editor_field_blend(lang),
            &blends,
            BLENDS.iter().position(|b| s["Blend"] == *b).unwrap_or(0),
        ),
        choice(
            tr_editor_field_effect(lang),
            &effects,
            EFFECTS.iter().position(|b| s["Effect"] == *b).unwrap_or(0),
        ),
        number_field(
            tr_editor_field_strength(lang),
            num(s, "Amount", 20.),
            -100..=100,
            1,
            "",
        ),
        switch(tr_editor_field_hidden(lang), s["Hidden"] == true),
        switch(tr_editor_field_locked(lang), s["Locked"] == true),
    ]
}

pub(super) fn apply_layer_properties(style: &mut Value, v: &Value) {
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

pub(super) fn backdrop_fields(lang: UiLang, s: &Value) -> Vec<Value> {
    let styles = backdrop_style_labels(lang);
    let ratios = backdrop_ratio_labels(lang);
    vec![
        choice(
            tr_editor_field_style(lang),
            &styles,
            match num(s, "Mode", 0.) as usize {
                0 => 3, // Suggest a visible frame when the image has no background.
                mode => mode,
            },
        ),
        number_field(
            tr_editor_field_padding(lang),
            num(s, "Padding", 60.),
            0..=6000,
            1,
            loc::tr_settings_common_unit_px(lang),
        ),
        number_field(
            tr_editor_field_radius(lang),
            num(s, "Radius", 16.),
            0..=6000,
            1,
            loc::tr_settings_common_unit_px(lang),
        ),
        number_field(
            tr_editor_field_shadow(lang),
            num(s, "Shadow", 22.),
            0..=160,
            1,
            loc::tr_settings_common_unit_px(lang),
        ),
        input(
            tr_editor_field_start_color(lang),
            s["Start"].as_str().unwrap_or("#7FADFF"),
        ),
        input(
            tr_editor_field_end_color(lang),
            s["End"].as_str().unwrap_or("#6253C3"),
        ),
        number_field(
            tr_editor_field_angle(lang),
            num(s, "Angle", 35.),
            0..=359,
            1,
            "°",
        ),
        choice(
            tr_editor_field_aspect_ratio(lang),
            &ratios,
            num(s, "Ratio", 0.) as usize,
        ),
    ]
}

pub(super) fn toolbar_fields(lang: UiLang, single: bool, tools: &[usize]) -> Vec<Value> {
    let mut fields = vec![switch(tr_editor_field_single_column(lang), single)];
    for &k in &ORDER {
        fields.push(switch(tool_label(lang, k), tools.contains(&k)));
    }
    fields
}

pub(super) fn apply_toolbar_answers(answers: &Value) -> (bool, Vec<usize>, Vec<&'static str>) {
    let single = answers[0] == "true";
    let tools: Vec<usize> = ORDER
        .into_iter()
        .enumerate()
        .filter(|(i, k)| *k == 0 || answers[i + 1] == "true")
        .map(|(_, k)| k)
        .collect();
    let hidden: Vec<&'static str> = ORDER
        .iter()
        .filter(|k| !tools.contains(k))
        .map(|&k| TOOLS[k].id)
        .collect();
    (single, tools, hidden)
}

pub(super) fn dimensions(v: &Value, lang: UiLang) -> Res<(u32, u32)> {
    let (w, h) = (index_of(&v[0]) as u32, index_of(&v[1]) as u32);
    if w.max(h) > 65535 || crate::rgba_len(w, h).is_none() {
        return Err(tr_editor_error_canvas_limit(lang).into());
    }
    Ok((w, h))
}
pub(super) fn blank(lang: UiLang) -> Res<RgbaImage> {
    let v = action_form(
        lang,
        tr_editor_open_new_canvas(lang),
        vec![
            number_field(
                tr_editor_field_width(lang),
                1280,
                1..=65535,
                1,
                loc::tr_settings_common_unit_px(lang),
            ),
            number_field(
                tr_editor_field_height(lang),
                720,
                1..=65535,
                1,
                loc::tr_settings_common_unit_px(lang),
            ),
            switch(tr_editor_field_transparent(lang), true),
            input(tr_editor_field_background(lang), "#FFFFFF"),
        ],
        tr_editor_action_create(lang),
    )?;
    let (w, h) = dimensions(&v, lang)?;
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
        let lang = self.lang;
        let options = file_menu_options(lang);
        let count = if self.tabs.len() > 1 {
            options.len()
        } else {
            options.len() - 2
        };
        match menu(lang, tr_editor_bar_file(lang), &options[..count])? {
            0 => self.open_tab(pick(&image_filter(lang))?)?,
            1 => self.open_tab(pick(&project_filter(lang))?)?,
            2 => self.add(
                Document::new(clipboard_image()?),
                tr_editor_tab_clipboard(lang).into(),
            ),
            3 => self.add(
                Document::new(blank(lang)?),
                tr_editor_tab_untitled(lang).into(),
            ),
            4 => self.save_to(false)?,
            5 => self.save_to(true)?,
            6 => {
                project::write(self.doc(), lang)?;
                self.tab_mut().dirty = false;
                self.status = tr_editor_status_project_saved(lang).into()
            }
            7 => print_image(&self.doc().render()?)?,
            8 => self.close(self.active)?,
            9 => self.shortcut(256 + 75)?,
            10 => self.shortcut(256 + 512 + 9)?,
            11 => self.shortcut(256 + 9)?,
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
        self.status = tr_editor_status_saved_path(self.lang, &path.display().to_string());
        self.tab_mut().dirty = false;
        Ok(())
    }
    pub(super) fn offset_layer(&mut self, i: usize, dx: i32, dy: i32) {
        if (dx != 0 || dy != 0) && self.doc().layers[i].m["Style"]["Locked"] != true {
            self.change().layers[i].translate(f64::from(dx), f64::from(dy));
        }
    }
    fn layer(&mut self, op: usize) -> Res<()> {
        let lang = self.lang;
        if op == 12 {
            return self.shortcut(256 + 86);
        }
        if op == 6 {
            let image = self.doc().render()?;
            *self.change() = Document::new(image);
            self.reset();
            return Ok(());
        }
        if op == 7 {
            let img = load(&pick(&image_filter(lang))?)?;
            self.paste(img);
            return Ok(());
        }
        let i = self
            .tab()
            .selected
            .or_else(|| self.doc().layers.len().checked_sub(1))
            .ok_or_else(|| tr_editor_error_no_layer(lang))?;
        if self.doc().layers[i].m["Style"]["Locked"] == true && !matches!(op, 4 | 5 | 8) {
            return Err(tr_editor_error_layer_locked(lang).into());
        }
        match op {
            0 | 1 | 9 | 10 => {
                let last = self.doc().layers.len() - 1;
                let j = match op {
                    0 => (i + 1).min(last),
                    1 => i.saturating_sub(1),
                    9 => last,
                    _ => 0,
                };
                if i != j {
                    let layers = &mut self.change().layers;
                    let layer = layers.remove(i);
                    layers.insert(j, layer);
                    self.tab_mut().selected = Some(j);
                }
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
                    lang,
                    tr_editor_layer_properties_title(lang),
                    layer_properties_fields(lang, s),
                    tr_editor_action_apply(lang),
                )?;
                let style = &mut self.change().layers[i].m["Style"];
                apply_layer_properties(style, &v);
            }
            11 => {
                let v = action_form(
                    lang,
                    tr_editor_layer_nudge(lang),
                    vec![
                        number_field(tr_editor_layer_dx(lang), 0, -65535..=65535, 1, ""),
                        number_field(tr_editor_layer_dy(lang), 0, -65535..=65535, 1, ""),
                    ],
                    tr_editor_action_apply(lang),
                )?;
                let delta = |j: usize| {
                    v[j].as_str()
                        .unwrap_or("")
                        .parse::<i32>()
                        .unwrap_or(0)
                        .clamp(-65535, 65535)
                };
                self.offset_layer(i, delta(0), delta(1));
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
        let lang = self.lang;
        let img = &self.doc().src;
        let (w, h) = img.dimensions();
        if cmd == 48 {
            let val = action_form(
                lang,
                tr_editor_resize_title(lang),
                vec![
                    number_field(
                        tr_editor_field_width(lang),
                        w,
                        1..=65535,
                        1,
                        loc::tr_settings_common_unit_px(lang),
                    ),
                    number_field(
                        tr_editor_field_height(lang),
                        h,
                        1..=65535,
                        1,
                        loc::tr_settings_common_unit_px(lang),
                    ),
                ],
                tr_editor_action_resize(lang),
            )?;
            let (nw, nh) = dimensions(&val, lang)?;
            let raw = crate::raster::scale(img, w, h, nw, nh)
                .ok_or_else(|| tr_editor_error_resize_failed(lang))?;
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
        let lang = self.lang;
        if let Some(rect) = self.selection {
            let (x, y, w, h) = self.doc().region(rect, lang)?;
            let src = &self.doc().src;
            if self.tool == 22 {
                let horizontal = w >= h;
                let (a, b) = if horizontal {
                    (src.width(), src.height() - h)
                } else {
                    (src.width() - w, src.height())
                };
                crate::rgba_len(a, b).ok_or_else(|| tr_editor_error_smaller_strip(lang))?;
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
        let lang = self.lang;
        let s = &self.doc().background;
        let v = action_form(
            lang,
            tr_editor_bar_backdrop(lang),
            backdrop_fields(lang, s),
            tr_editor_action_apply(lang),
        )?;
        self.apply_backdrop(&v)
    }
    pub(super) fn apply_backdrop(&mut self, v: &Value) -> Res<()> {
        let mode = index_of(&v[0]);
        if mode == 0 && self.doc().background["Mode"] == 0 {
            return Ok(());
        }
        let bg = if mode == 4 {
            Some(Arc::new(load(&pick(&image_filter(self.lang))?)?))
        } else {
            None
        };
        let model = json!({"Mode":mode,"Padding":index_of(&v[1]).min(6000),"Radius":index_of(&v[2]).min(6000),"Shadow":index_of(&v[3]).min(160),"Start":v[4],"End":v[5],"Angle":index_of(&v[6])%360,"Ratio":index_of(&v[7])});
        let preview = appearance::editor_frame(&self.doc().paint()?, &model, bg.as_deref())?;
        let dst = self.change();
        dst.background = model;
        dst.backdrop = bg;
        self.view.fit();
        self.cache = Some(render::Preview::full(Arc::new(preview)));
        Ok(())
    }
    fn undo_redo(&mut self, redo: bool) {
        self.tab_mut().undo(redo);
        self.cache = None;
        self.selection = None;
        self.drag = None;
    }
    pub(super) fn annotation_shortcut(&mut self, chord: u32) -> Res<bool> {
        annotation::shortcut(self, chord)
    }
    fn shortcut(&mut self, chord: u32) -> Res<()> {
        let lang = self.lang;
        let key = chord & 255;
        let ctrl = chord & 256 != 0;
        let shift = chord & 512 != 0;
        if self.annotation_shortcut(chord)? {
            return Ok(());
        }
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
        if key == 46 && !ctrl && !shift {
            return self.layer(3);
        }
        if ctrl {
            let cmd = match key {
                67 if !shift => 54, // Copy the image, including the selected layer.
                83 => return self.save_to(shift),
                68 => return self.layer(2),
                79 => return self.open_tab(pick(&image_filter(lang))?),
                78 => {
                    self.add(
                        Document::new(blank(lang)?),
                        tr_editor_tab_untitled(lang).into(),
                    );
                    return Ok(());
                }
                80 if shift => return print_image(&self.doc().render()?),
                80 => 52,
                86 if shift => 31,
                87 => return self.close(self.active),
                82 if shift => return self.layer(6),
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
            let configured = self.prefs["ToolKeys"][t.id].as_str();
            match configured {
                Some("None") => false,
                Some(v) if v.len() == 1 => v.as_bytes()[0] as u32 == key,
                _ => t.key == key,
            }
        }) {
            self.select_tool(i)
        }
        Ok(())
    }
    pub(super) fn action(&mut self, code: u32, v: &Value) -> Res<()> {
        let lang = self.lang;
        match code {
            20 => self.inspect(v, None)?,
            30 => self.open_tab(PathBuf::from(v.as_str().unwrap_or("")))?,
            31 => self.paste(clipboard_image()?),
            40 => self.pointer(v)?,
            41 => {
                if self.prefs["ConfirmExit"] == false
                    || !self.tabs.iter().any(|t| t.dirty)
                    || confirm(
                        lang,
                        tr_editor_confirm_discard_title(lang),
                        tr_editor_confirm_discard_all(lang),
                        tr_editor_action_discard(lang),
                    )?
                {
                    self.closed = true
                }
            }
            42 => self.file_menu()?,
            43 => {
                let img = grab(5)?.img;
                self.add(Document::new(img), tr_editor_tab_capture(lang).into());
            }
            44 | 45 => self.undo_redo(code == 45),
            46..=48 => self.transform(code)?,
            49 | 62 => {
                let options = layer_menu_options(lang);
                let op = menu(lang, tr_editor_bar_layers(lang), &options)?;
                self.layer(op)?;
            }
            50 => {
                let effects = effect_labels(lang);
                let v = action_form(
                    lang,
                    tr_editor_effects_title(lang),
                    vec![
                        choice(tr_editor_field_effect(lang), &effects, 1),
                        number_field(tr_editor_field_strength(lang), 20, -100..=100, 1, ""),
                    ],
                    tr_editor_action_apply(lang),
                )?;
                let effect = EFFECTS[index_of(&v[0]).min(EFFECTS.len() - 1)];
                if effect == "Original" {
                    return Ok(());
                }
                let mut img = (*self.doc().src).clone();
                filter(
                    &mut img,
                    effect,
                    v[1].as_str().unwrap_or("").parse::<i32>().unwrap_or(20),
                )?;
                self.change().src = Arc::new(img);
            }
            51 => self.backdrop()?,
            52 => {
                let img = self.doc().render()?;
                let prefs = self.prefs.clone();
                open_child_tool(move || recognition::pin(&img, None, &prefs))?;
            }
            53 => self.save_to(false)?,
            54 => {
                let img = self.doc().render()?;
                copy_image(&img)?;
                self.tab_mut().dirty = false;
                self.status = tr_editor_status_copied(lang).into();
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
                let fields = toolbar_fields(lang, self.single, &self.tools);
                let answers = action_form(
                    lang,
                    tr_editor_toolbar_title(lang),
                    fields,
                    tr_editor_action_apply(lang),
                )?;
                let (single, tools, hidden) = apply_toolbar_answers(&answers);
                self.single = single;
                self.tools = tools;
                let root = data_dir();
                std::fs::create_dir_all(&root).map_err(|e| e.to_string())?;
                let mut latest = crate::capture_config::read(&root)?;
                latest["HiddenTools"] = json!(hidden);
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
            61 => editor_report(lang, tr_editor_help_title(lang), tr_editor_help_body(lang))?,
            63 => {
                let options = image_menu_options(lang);
                let labels = options.map(|(_, label)| label);
                let index = menu(lang, tr_editor_bar_image(lang), &labels)?;
                if let Some(&(cmd, _)) = options.get(index) {
                    self.action(cmd, &Value::Null)?;
                }
            }
            64 => {
                let mut img = (*self.doc().src).clone();
                segmentation::choose(&mut img, self.prefs)?;
                self.change().src = Arc::new(img);
            }
            65 => appearance::analyze(&self.doc().render()?)?,
            66 => self.layer(11)?,
            67 => self.layer(8)?,
            68 => self.select_tool(0),
            69 => {
                // Configurable shortcuts can still reach tools hidden on the rail.
                let labels = TOOLS.each_ref().map(|tool| (tool.label)(lang));
                let tool = menu(lang, tr_editor_menu_all_tools(lang), &labels)?;
                if tool < TOOLS.len() {
                    self.select_tool(tool);
                }
            }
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
