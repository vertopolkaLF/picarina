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
    Resize(Box<Layer>, usize, f64, f64, bool),
    Draw,
    Region,
}
impl Layer {
    // Shared eight-point box. Lines have two actual endpoints, including
    // arrows running from the lower left to the upper right.
    pub(super) fn handles(&self) -> impl Iterator<Item = (usize, f64, f64)> {
        let [l, t, r, b] = self.bounds();
        let [x, y, u, v] = self.coords();
        let line = matches!(self.kind(), 3 | 4 | 20);
        (0..9).filter_map(move |i| {
            if line {
                return match i {
                    0 => Some((i, x, y)),
                    8 => Some((i, u, v)),
                    _ => None,
                };
            }
            (i != 4).then_some((
                i,
                l + (r - l) * (i % 3) as f64 / 2.,
                t + (b - t) * (i / 3) as f64 / 2.,
            ))
        })
    }

    fn handle_at(&self, x: f64, y: f64, padding: f64) -> Option<usize> {
        if self.m["Style"]["Locked"] == true || self.m["Style"]["Hidden"] == true {
            return None;
        }
        self.handles()
            .filter(|&(_, a, b)| (x - a).abs() <= padding && (y - b).abs() <= padding)
            .min_by(|&(_, a, b), &(_, c, d)| (x - a).hypot(y - b).total_cmp(&(x - c).hypot(y - d)))
            .map(|(i, _, _)| i)
    }

    fn resized(&self, handle: usize, dx: f64, dy: f64) -> Self {
        let mut out = self.clone();
        if matches!(self.kind(), 3 | 4 | 20) {
            let [x, y, u, v] = self.coords();
            if handle == 0 {
                out.set(x + dx, y + dy, u, v)
            } else {
                out.set(x, y, u + dx, v + dy)
            }
            return out;
        }
        let [l, t, r, b] = self.bounds();
        let axis = |which: usize, a: f64, b: f64, delta: f64, p: f64| {
            let (lo, hi) = match which {
                0 => ((a + delta).min(b - 1.), b),
                2 => (a, (b + delta).max(a + 1.)),
                _ => (a, b),
            };
            if a == b {
                a
            } else {
                lo + (p - a) * (hi - lo) / (b - a)
            }
        };
        out.transform(|x, y| (axis(handle % 3, l, r, dx, x), axis(handle / 3, t, b, dy, y)));
        if matches!(self.kind(), 6 | 7 | 11) {
            out.m["AutoSize"] = json!(false);
        }
        out
    }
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
        if self.tool == 0 {
            if let Some(i) = self.tab().selected {
                for (_, x, y) in self.doc().layers[i].handles() {
                    let (cx, cy) = ((ox + x * z).round() as i32, (oy + y * z).round() as i32);
                    for row in (cy - 3).max(0)..=(cy + 3).min(frame.height() as i32 - 1) {
                        for col in (cx - 3).max(0)..=(cx + 3).min(frame.width() as i32 - 1) {
                            frame[(col as u32, row as u32)] = Rgba([181, 210, 255, 255]);
                        }
                    }
                }
            }
        }
        Ok((frame, z))
    }
    pub(super) fn hit(&self, x: f64, y: f64) -> Option<usize> {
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
    pub(super) fn down(&mut self, x: f64, y: f64, flags: i32, capture: bool) -> Res<()> {
        let tool = self.tool;
        // Pen strokes often cross each other (handwriting in particular).
        // Clone must also be able to sample an existing clone. Studio only
        // displays resize handles with Select, so keep its drawing mode pure.
        if tool == 0 || (capture && flags & 1 == 0 && !matches!(tool, 5 | 10)) {
            if let Some(i) = self.tab().selected {
                let layer = &self.doc().layers[i];
                if let Some(handle) = layer.handle_at(x, y, 6. / self.geometry().0) {
                    self.drag = Some(Drag::Resize(Box::new(layer.clone()), handle, x, y, false));
                    return Ok(());
                }
            }
            let hit = self.hit(x, y).filter(|&i| {
                if tool == 0 {
                    return true;
                }
                let layer = &self.doc().layers[i];
                if layer.kind() != tool {
                    return false;
                }
                // Leave the inside of an outline available for nested marks.
                if !matches!(tool, 1 | 2) || layer.m["Filled"] == true {
                    return true;
                }
                let [l, t, r, b] = layer.bounds();
                let pad = num(&layer.m, "Width", 4.) / 2. + 4.;
                if tool == 1 {
                    return x - l <= pad || r - x <= pad || y - t <= pad || b - y <= pad;
                }
                let rx = ((r - l) / 2.).max(1.);
                let ry = ((b - t) / 2.).max(1.);
                let d = ((x - l - rx) / rx).hypot((y - t - ry) / ry);
                (d - 1.).abs() * rx.min(ry) <= pad
            });
            if hit.is_some() || tool == 0 {
                self.tab_mut().selected = hit;
                self.drag = hit.map(|_| Drag::Move(x, y, false));
                return Ok(());
            }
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
    // Both the zoomable Studio canvas and the 1:1 capture surface feed the
    // same document-space gestures. Only Studio asks for text in a dialog.
    pub(super) fn drag_to(
        &mut self,
        (mut x, mut y): (f64, f64),
        (px, py): (f64, f64),
        flags: i32,
        end: bool,
        inline_text: bool,
    ) -> Res<()> {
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
            Some(Drag::Resize(initial, handle, ax, ay, mut saved)) => {
                if let Some(i) = self.tab().selected {
                    if !saved && (x != ax || y != ay) {
                        self.tab_mut().checkpoint();
                        saved = true;
                    }
                    if saved {
                        self.tab_mut().doc.layers[i] = initial.resized(handle, x - ax, y - ay);
                        self.cache = None;
                    }
                    if !end {
                        self.drag = Some(Drag::Resize(initial, handle, ax, ay, saved));
                    }
                }
            }
            Some(Drag::Draw) => {
                let lang = self.lang;
                let k = self.tool;
                let Some(i) = self.tab().selected else {
                    return Ok(());
                };
                let layer = &mut self.tab_mut().doc.layers[i];
                let [u, v, r, b] = layer.coords();
                if flags & 2 != 0 && k != 5 {
                    if matches!(k, 3 | 4 | 20) {
                        let theta = ((y - v).atan2(x - u) / std::f64::consts::FRAC_PI_4).round()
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
                if end && !inline_text && matches!(k, 6 | 7 | 11) {
                    let text = layer.m["Text"].as_str().unwrap_or("");
                    let text = if text.is_empty() {
                        let Ok(val) = action_form(
                            lang,
                            tr_editor_tool_text(lang),
                            vec![input(tr_editor_field_text(lang), "")],
                            tr_editor_action_insert(lang),
                        ) else {
                            self.tab_mut().undo(false);
                            self.cache = None;
                            return Ok(());
                        };
                        val[0].as_str().unwrap_or("").to_owned()
                    } else {
                        text.to_owned()
                    };
                    layer.set_text(&text);
                }
                if !end {
                    self.drag = Some(Drag::Draw)
                }
                self.cache = None;
            }
            None => (),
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
            let (x, y) = (
                ((px - ox) / z).clamp(0., self.doc().src.width() as f64 - 0.001),
                ((py - oy) / z).clamp(0., self.doc().src.height() as f64 - 0.001),
            );
            match a(0) {
                1 if a(5) == 2 => {
                    // The frontend opens its menu once this hit test is reflected
                    // in the inspector. A click in the margin targets no layer.
                    let inside = px >= ox
                        && py >= oy
                        && px < ox + z * f64::from(self.doc().src.width())
                        && py < oy + z * f64::from(self.doc().src.height());
                    self.tab_mut().selected = if inside { self.hit(x, y) } else { None };
                }
                1 if a(5) == 1 || self.tool == 24 || a(6) & 8 != 0 => {
                    self.drag = Some(Drag::Pan(px, py))
                }
                1 => self.down(x, y, a(6), false)?,
                2 | 3 => self.drag_to((x, y), (px, py), a(6), a(0) == 3, false)?,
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
