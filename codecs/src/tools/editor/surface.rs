use super::*;
use image::{Pixel, Rgba};
pub(super) struct View {
    pub w: u32,
    pub h: u32,
    pub scale: f64,
    dx: f64,
    dy: f64,
}
impl View {
    pub fn new(actual: bool) -> Self {
        Self {
            w: 870,
            h: 616,
            scale: if actual { 1. } else { 0. },
            dx: 0.,
            dy: 0.,
        }
    }
    pub fn fit(&mut self) {
        self.scale = 0.;
        self.dx = 0.;
        self.dy = 0.;
    }
}
pub(super) enum Drag {
    Pan(f64, f64),
    Move(f64, f64, bool),
    Draw,
    Region,
}
impl Editor<'_> {
    fn geometry(&self) -> (f64, f64, f64) {
        let v = &self.view;
        let img = &self.doc().src;
        let (w, h) = self
            .cache
            .as_ref()
            .map(|i| i.dimensions())
            .unwrap_or(img.dimensions());
        let z = if v.scale > 0. {
            v.scale
        } else {
            ((v.w as f64 - 28.) / w as f64)
                .min((v.h as f64 - 28.) / h as f64)
                .min(1.)
                .max(0.0001)
        };
        (
            z,
            ((v.w as f64 - img.width() as f64 * z) / 2. + v.dx).round(),
            ((v.h as f64 - img.height() as f64 * z) / 2. + v.dy).round(),
        )
    }
    pub(super) fn zoom(&mut self, factor: f64) {
        self.view.scale = (self.geometry().0 * factor).clamp(0.005, 64.);
    }
    pub(super) fn viewport(&mut self) -> Res<(RgbaImage, f64)> {
        if self.cache.is_none() {
            self.cache = Some(render::Preview::new(self.doc())?);
        }
        let preview = self.cache.as_ref().unwrap();
        let img = &preview.base;
        let (z, ox, oy) = self.geometry();
        let v = &self.view;
        let left = ox - ((img.width() - self.doc().src.width()) / 2) as f64 * z;
        let top = oy - ((img.height() - self.doc().src.height()) / 2) as f64 * z;
        let mut frame = RgbaImage::from_pixel(v.w, v.h, Rgba([15, 17, 24, 255]));
        let columns = (0..v.w)
            .filter_map(|x| {
                let sx = ((x as f64 + 0.5 - left) / z).floor() as i64;
                (sx >= 0 && sx < img.width() as i64).then_some((x, sx as u32))
            })
            .collect::<Vec<_>>();
        // Source columns are monotonic even at fractional zoom.
        let patch = preview.patch.as_ref().map(|(x, y, pixels)| {
            let start = columns.partition_point(|&(_, sx)| sx < *x);
            let end = columns.partition_point(|&(_, sx)| sx < *x + pixels.width());
            (*x, *y, pixels, start, end)
        });
        for y in 0..v.h {
            let sy = ((y as f64 + 0.5 - top) / z).floor() as i64;
            if sy < 0 || sy >= img.height() as i64 {
                continue;
            }
            let sy = sy as u32;
            let mut span = |cols: &[(u32, u32)], src: &RgbaImage, dx: u32, row: u32| {
                for &(x, sx) in cols {
                    let p = src[(sx - dx, row)];
                    if p[3] == 255 {
                        frame[(x, y)] = p;
                    } else {
                        let c = if (x / 10 + y / 10) % 2 == 0 { 65 } else { 47 };
                        let mut q = Rgba([c, c, c, 255]);
                        q.blend(&p);
                        frame[(x, y)] = q;
                    }
                }
            };
            if let Some((dx, dy, pixels, start, end)) = patch {
                if sy >= dy && sy - dy < pixels.height() {
                    span(&columns[..start], img, 0, sy);
                    span(&columns[start..end], pixels, dx, sy - dy);
                    span(&columns[end..], img, 0, sy);
                    continue;
                }
            }
            span(&columns, img, 0, sy);
        }
        if let Some([x, y, u, v]) = self
            .selection
            .or_else(|| self.tab().selected.map(|i| self.doc().layers[i].bounds()))
        {
            let [l, t, r, b] = [
                ox + x.min(u) * z,
                oy + y.min(v) * z,
                ox + x.max(u) * z,
                oy + y.max(v) * z,
            ]
            .map(|v| v as i32);
            for col in l.max(0)..=r.min(frame.width() as i32 - 1) {
                for row in [t, b] {
                    if row >= 0 && row < frame.height() as i32 {
                        frame[(col as u32, row as u32)] = Rgba([115, 173, 255, 255])
                    }
                }
            }
            for row in t.max(0)..=b.min(frame.height() as i32 - 1) {
                for col in [l, r] {
                    if col >= 0 && col < frame.width() as i32 {
                        frame[(col as u32, row as u32)] = Rgba([115, 173, 255, 255])
                    }
                }
            }
        }
        Ok((frame, z))
    }
    fn hit(&self, x: f64, y: f64) -> Option<usize> {
        let pad = 5. / self.geometry().0;
        self.doc().layers.iter().rposition(|a| {
            if a.m["Style"]["Hidden"] == true || a.m["Style"]["Locked"] == true {
                return false;
            }
            let [l, t, r, b] = a.bounds();
            if x < l - pad || x > r + pad || y < t - pad || y > b + pad {
                return false;
            }
            if matches!(a.kind(), 3 | 4 | 20) {
                let [l, t, r, b] = a.coords();
                return ((x - l) * (b - t) - (y - t) * (r - l)).abs()
                    < ((r - l).hypot(b - t))
                        * (pad + num(&a.m, "Width", 4.) + num(&a.m, "Bend", 0.).abs());
            }
            true
        })
    }
    fn down(&mut self, x: f64, y: f64, flags: i32) -> Res<()> {
        let tool = self.tool;
        if tool == 0 {
            let i = self.hit(x, y);
            self.tab_mut().selected = i;
            if i.is_some() {
                self.drag = Some(Drag::Move(x, y, false))
            }
            return Ok(());
        }
        if matches!(tool, 21 | 22) {
            self.selection = Some([x, y, x, y]);
            self.drag = Some(Drag::Region);
            return Ok(());
        }
        if tool == 23 {
            let img = self.doc().paint()?;
            let r = if flags & 2 != 0 { 8 } else { 0 };
            let (l, t) = (x as u32, y as u32);
            let (a, b) = (l.saturating_sub(r), t.saturating_sub(r));
            let sample = image::imageops::crop_imm(
                &img,
                a,
                b,
                (l + r + 1).min(img.width()) - a,
                (t + r + 1).min(img.height()) - b,
            )
            .to_image();
            let value = appearance::color(
                &sample,
                self.prefs["ColorFormat"].as_str().unwrap_or("HEX"),
                r != 0,
            );
            copy_text(&value)?;
            self.status = tr_editor_status_copied_value(self.lang, &value);
            return Ok(());
        }
        if tool == 10 && (self.clone_at.is_none() || flags & 1 != 0) {
            self.clone_at = Some((x, y));
            self.status = tr_editor_status_clone_destination(self.lang).into();
            return Ok(());
        }
        let mut layer = self.defaults[tool].clone();
        layer.set(x, y, x, y);
        match tool {
            5 => layer.m["Points"] = json!([x, y]),
            8 => {
                layer.m["Number"] = json!(
                    self.doc()
                        .layers
                        .iter()
                        .filter_map(|l| l.m["Number"].as_u64())
                        .max()
                        .unwrap_or(0)
                        + 1
                );
                layer.set(x - 19., y - 19., x + 19., y + 19.);
            }
            9 => {
                let img = load(&pick(&image_filter(self.lang))?)?;
                let f = (self.doc().src.width() as f64 / img.width() as f64).min(1.);
                layer.set(
                    x,
                    y,
                    x + img.width() as f64 * f,
                    y + img.height() as f64 * f,
                );
                layer.asset = Some(Arc::new(img));
            }
            10 => {
                let (a, b) = self.clone_at.unwrap();
                layer.m["SourceX"] = json!(a);
                layer.m["SourceY"] = json!(b);
            }
            12 => layer.set(x, y, x + 32., y + 32.),
            _ => (),
        }
        self.change().layers.push(layer);
        self.tab_mut().selected = Some(self.doc().layers.len() - 1);
        if !matches!(tool, 8 | 9 | 12) {
            self.drag = Some(Drag::Draw)
        }
        Ok(())
    }
    pub(super) fn pointer(&mut self, points: &Value) -> Res<()> {
        for ev in points.as_array().into_iter().flatten() {
            let Some(p) = ev.as_array().filter(|v| v.len() == 8) else {
                continue;
            };
            let a = |i: usize| p[i].as_i64().unwrap_or(0) as i32;
            let (w, h) = (a(3).max(1) as f64, a(4).max(1) as f64);
            let ratio = (1024. / w.max(h)).min(1.);
            self.view.w = (w * ratio).round().max(100.) as u32;
            self.view.h = (h * ratio).round().max(100.) as u32;
            let (px, py) = (a(1) as f64 * ratio, a(2) as f64 * ratio);
            let (z, ox, oy) = self.geometry();
            let (mut x, mut y) = (
                ((px - ox) / z).clamp(0., self.doc().src.width() as f64 - 0.001),
                ((py - oy) / z).clamp(0., self.doc().src.height() as f64 - 0.001),
            );
            match a(0) {
                1 if a(5) == 2 => {
                    self.tab_mut().selected = self.hit(x, y);
                    self.action(49, &Value::Null)?;
                }
                1 if a(5) == 1 || self.tool == 24 || a(6) & 8 != 0 => {
                    self.drag = Some(Drag::Pan(px, py))
                }
                1 => self.down(x, y, a(6))?,
                2 | 3 => {
                    let end = a(0) == 3;
                    match self.drag.take() {
                        Some(Drag::Pan(i, j)) => {
                            self.view.dx += px - i;
                            self.view.dy += py - j;
                            if !end {
                                self.drag = Some(Drag::Pan(px, py));
                            }
                        }
                        Some(Drag::Region) => {
                            if let Some([i, j, _, _]) = self.selection {
                                self.selection = Some([i, j, x, y]);
                                let w = format!("{:.0}", (i - x).abs());
                                let h = format!("{:.0}", (j - y).abs());
                                self.status = tr_editor_status_selection_apply(self.lang, &h, &w);
                            }
                            if !end {
                                self.drag = Some(Drag::Region);
                            }
                        }
                        Some(Drag::Move(i, j, mut saved)) => {
                            if let Some(index) = self.tab().selected {
                                if x != i || y != j {
                                    if !saved {
                                        self.tab_mut().checkpoint();
                                        saved = true;
                                    }
                                    self.tab_mut().doc.layers[index].translate(x - i, y - j);
                                    self.cache = None;
                                }
                                if !end {
                                    self.drag = Some(Drag::Move(x, y, saved));
                                }
                            }
                        }
                        Some(Drag::Draw) => {
                            let lang = self.lang;
                            let k = self.tool;
                            let Some(i) = self.tab().selected else {
                                continue;
                            };
                            let layer = &mut self.tab_mut().doc.layers[i];
                            let [u, v, r, b] = layer.coords();
                            if a(6) & 2 != 0 {
                                if matches!(k, 3 | 4 | 20) {
                                    let theta = ((y - v).atan2(x - u)
                                        / std::f64::consts::FRAC_PI_4)
                                        .round()
                                        * std::f64::consts::FRAC_PI_4;
                                    let len = (x - u).hypot(y - v);
                                    x = u + theta.cos() * len;
                                    y = v + theta.sin() * len;
                                } else {
                                    y = v + (x - u).abs() * (y - v).signum()
                                }
                            }
                            if k == 5 {
                                layer.m["Points"]
                                    .as_array_mut()
                                    .unwrap()
                                    .extend([json!(x), json!(y)]);
                                layer.set(x.min(u), y.min(v), x.max(r), y.max(b))
                            } else {
                                layer.set(u, v, x, y)
                            }
                            if end && matches!(k, 6 | 7 | 11) {
                                if layer.m["Text"].as_str().unwrap_or("").is_empty() {
                                    let Ok(val) = action_form(
                                        lang,
                                        tr_editor_tool_text(lang),
                                        vec![input(tr_editor_field_text(lang), "")],
                                        tr_editor_action_insert(lang),
                                    ) else {
                                        self.tab_mut().undo(false);
                                        self.cache = None;
                                        continue;
                                    };
                                    layer.m["Text"] = val[0].clone();
                                }
                                let size = num(&layer.m, "Size", 22.);
                                if (x - u).abs() < 8. {
                                    layer.set(
                                        u,
                                        v,
                                        u + size
                                            * (layer.m["Text"]
                                                .as_str()
                                                .unwrap_or("")
                                                .chars()
                                                .count()
                                                as f64
                                                * 0.72
                                                + 1.),
                                        v + size * 1.5,
                                    )
                                }
                            }
                            if !end {
                                self.drag = Some(Drag::Draw)
                            }
                            self.cache = None;
                        }
                        None => (),
                    }
                }
                4 => {
                    self.zoom(if a(7) > 0 { 1.14 } else { 1. / 1.14 });
                    let (_, nx, ny) = self.geometry();
                    self.view.dx += px - nx - x * self.view.scale;
                    self.view.dy += py - ny - y * self.view.scale;
                }
                5 => self.drag = None,
                _ => (),
            }
        }
        Ok(())
    }
}
