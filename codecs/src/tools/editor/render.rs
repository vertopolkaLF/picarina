use super::*;
use image::{Pixel, Rgba};
use resvg::{tiny_skia, usvg};
use std::fmt::Write;

mod overlay;
pub(super) use overlay::Overlay;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
struct Rect {
    l: u32,
    t: u32,
    r: u32,
    b: u32,
}

impl Rect {
    const EMPTY: Self = Self {
        l: 0,
        t: 0,
        r: 0,
        b: 0,
    };

    fn full(w: u32, h: u32) -> Self {
        Self {
            l: 0,
            t: 0,
            r: w,
            b: h,
        }
    }

    fn from_xywh(left: i64, top: i64, sw: u32, sh: u32, w: u32, h: u32) -> Self {
        let w64 = i64::from(w);
        let h64 = i64::from(h);
        let l = left.clamp(0, w64) as u32;
        let t = top.clamp(0, h64) as u32;
        let r = left.saturating_add(i64::from(sw)).clamp(0, w64) as u32;
        let b = top.saturating_add(i64::from(sh)).clamp(0, h64) as u32;
        if l < r && t < b {
            Self { l, t, r, b }
        } else {
            Self::EMPTY
        }
    }

    fn is_empty(self) -> bool {
        self.l >= self.r || self.t >= self.b
    }

    fn width(self) -> u32 {
        self.r.saturating_sub(self.l)
    }

    fn height(self) -> u32 {
        self.b.saturating_sub(self.t)
    }

    fn overlaps(self, other: Self) -> bool {
        !self.is_empty()
            && !other.is_empty()
            && self.l < other.r
            && other.l < self.r
            && self.t < other.b
            && other.t < self.b
    }

    fn contains(self, other: Self) -> bool {
        other.is_empty()
            || (!self.is_empty()
                && self.l <= other.l
                && self.t <= other.t
                && self.r >= other.r
                && self.b >= other.b)
    }

    fn union(self, other: Self) -> Self {
        if self.is_empty() {
            other
        } else if other.is_empty() {
            self
        } else {
            Self {
                l: self.l.min(other.l),
                t: self.t.min(other.t),
                r: self.r.max(other.r),
                b: self.b.max(other.b),
            }
        }
    }

    fn to_array(self) -> [u32; 4] {
        [self.l, self.t, self.r, self.b]
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct RasterPlan {
    write: Rect,
    read: Rect,
}

fn paint(value: &Value, fallback: &str) -> String {
    let [r, g, b, _] =
        appearance::parse_color(value.as_str().unwrap_or(fallback)).unwrap_or([255, 83, 95, 255]);
    format!("#{r:02x}{g:02x}{b:02x}")
}
fn escape(s: &str) -> String {
    s.replace('&', "&amp;")
        .replace('<', "&lt;")
        .replace('>', "&gt;")
        .replace('"', "&quot;")
}
fn text(x: f64, y: f64, size: f64, s: &str, color: &str, m: &Value) -> String {
    let label = escape(s);
    let weight = if m["Bold"] == false { "normal" } else { "bold" };
    let style = if m["Italic"] == true {
        "italic"
    } else {
        "normal"
    };
    let family = escape(m["Font"].as_str().unwrap_or("Segoe UI"));
    format!(
        r#"<text x="{x}" y="{y}" font-family="{family}, Segoe UI Emoji, sans-serif" font-weight="{weight}" font-style="{style}" font-size="{size}" fill="{color}" stroke="none">{label}</text>"#
    )
}
pub(super) fn vector_padding(layer: &Layer) -> f64 {
    let pen = num(&layer.m, "Width", 4.).clamp(0.4, 4096.);
    let size = num(&layer.m, "Size", 22.).clamp(1., 8192.);
    let bend = num(&layer.m, "Bend", 0.);
    let extra = (pen * 5. + size * 1.6 + bend.abs()).max(5.);
    match layer.kind() {
        7 => extra.max(24.),
        20 => extra + size * 5.,
        _ => extra,
    }
}

// Keep the original SVG viewport even when compositing into a local patch.
// Changing it can affect antialiasing, filters and mask coordinates.
fn vector_rect(layer: &Layer, w: u32, h: u32) -> (i64, i64, u32, u32) {
    if layer.kind() == 18 {
        return (0, 0, w, h);
    }
    let [l, t, r, b] = layer.bounds();
    let extra = vector_padding(layer);
    let left = (l - extra).floor().clamp(0., w as f64) as i64;
    let top = (t - extra).floor().clamp(0., h as f64) as i64;
    let sw = ((r + extra).ceil().clamp(0., w as f64) as i64 - left).max(1) as u32;
    let sh = ((b + extra).ceil().clamp(0., h as f64) as i64 - top).max(1) as u32;
    (left, top, sw, sh)
}

fn vector_in_rect(
    layer: &Layer,
    w: u32,
    h: u32,
    left: i64,
    top: i64,
    sw: u32,
    sh: u32,
) -> Res<RgbaImage> {
    let m = &layer.m;
    let [x, y, u, v] = layer.coords();
    let [l, t, r, b] = layer.bounds();
    let (width, height) = (r - l, b - t);
    let (cx, cy) = ((x + u) * 0.5, (y + v) * 0.5);
    let k = layer.kind();
    let pen = num(m, "Width", 4.).clamp(0.4, 4096.);
    let size = num(m, "Size", 22.).clamp(1., 8192.);
    let radius = num(m, "Radius", 6.).clamp(0., 6000.);
    let c = paint(&m["Color"], "#ff535f");
    let f = paint(&m["Fill"], "#172239");
    let fill = if m["Filled"] == true {
        f.as_str()
    } else {
        "none"
    };
    let (dx, dy) = (u - x, v - y);
    let length = dx.hypot(dy).max(0.001);
    let bend = num(m, "Bend", 0.);
    let mut body = String::new();
    match k {
        1 | 13 | 19 => {
            let fill = if k == 19 {
                "#111111"
            } else if k == 13 {
                &c
            } else {
                fill
            };
            write!(body,r#"<rect x="{l}" y="{t}" width="{width}" height="{height}" rx="{radius}" fill="{fill}" stroke-width="{}"/>"#,if k==1{pen}else{0.}).unwrap();
        }
        2 => write!(
            body,
            r#"<ellipse cx="{cx}" cy="{cy}" rx="{}" ry="{}" fill="{fill}"/>"#,
            width / 2.,
            height / 2.
        )
        .unwrap(),
        3 | 4 | 20 => {
            let (mx, my) = (cx - dy / length * bend, cy + dx / length * bend);
            write!(body, r#"<path d="M{x} {y} Q{mx} {my} {u} {v}"/>"#).unwrap();
            if k == 4 {
                let len = (pen * 3.8).max(9.).min(length * 0.55);
                for (a, b) in [(u, v), (x, y)] {
                    let ang = (b - my).atan2(a - mx).to_degrees();
                    write!(body,r#"<path transform="translate({a} {b}) rotate({ang})" d="M-{} -{} L0 0 L-{} {}"/>"#,len,len*0.48,len,len*0.48).unwrap();
                    if m["DoubleArrow"] != true {
                        break;
                    }
                }
            } else if k == 20 {
                body += &text(cx, cy - 6., size, &format!("{length:.1} px"), &c, m)
            }
        }
        5 if width == 0. && height == 0. => {
            write!(
                body,
                r#"<circle cx="{x}" cy="{y}" r="{}" fill="{c}" stroke="none"/>"#,
                pen / 2.
            )
            .unwrap();
        }
        5 => {
            let mut d = String::new();
            if let Some(pts) = m["Points"].as_array() {
                for p in pts.chunks_exact(2) {
                    write!(
                        d,
                        "{} {},",
                        p[0].as_f64().unwrap_or(0.),
                        p[1].as_f64().unwrap_or(0.)
                    )
                    .unwrap();
                }
            }
            body = format!(r#"<polyline points="{}"/>"#, d.trim_end_matches(','));
        }
        6 | 7 | 11 => {
            let label = m["Text"].as_str().unwrap_or("");
            if m["Filled"] == true || k == 7 {
                write!(body,r#"<rect x="{l}" y="{t}" width="{width}" height="{height}" rx="{radius}" fill="{f}"/>"#).unwrap();
            }
            if k == 7 {
                write!(
                    body,
                    r#"<path fill="{f}" d="M{} {} l-10 20 32 -20"/>"#,
                    l + width * 0.2,
                    b - pen * 0.5
                )
                .unwrap();
            }
            // In a balloon the stroke and rounded corners occupy part of the
            // text box. Inset by half an em and share spare height equally.
            // Plain labels and emoji keep their original placement.
            let (left, baseline) = if k == 7 {
                let rows = label.lines().take(512).count().saturating_sub(1) as f64;
                let block = size * (1.4 + 1.22 * rows);
                let pad = ((size + pen) * 0.5).min(width * 0.2).max(4.);
                (l + pad, t + size + (height - block).max(0.) * 0.5)
            } else {
                (l + 4., t + size)
            };
            for (i, line) in label.lines().take(512).enumerate() {
                body += &text(left, baseline + size * 1.22 * i as f64, size, line, &c, m)
            }
        }
        8 => {
            let rad = (width.max(height) / 2.).max(size * 0.8);
            let n = m["Number"].as_u64().unwrap_or(1).to_string();
            write!(body,r##"<circle cx="{cx}" cy="{cy}" r="{rad}" fill="{c}" stroke="white" stroke-width="2"/>"##).unwrap();
            body += &text(
                cx - size * 0.29 * n.len() as f64,
                cy + size * 0.34,
                size,
                &n,
                "white",
                m,
            );
        }
        12 => {
            let s = width.max(height).max(28.) / 24.;
            body = format!(
                r#"<path transform="translate({l} {t}) scale({s})" d="{}" fill="{c}" stroke="white" stroke-width="0.9"/>"#,
                icon("cursor_3")
            );
        }
        18 => {
            body = format!(
                r#"<path fill-rule="evenodd" fill="black" stroke="none" d="M0 0H{w}V{h}H0Z M{l} {t}H{r}V{b}H{l}Z"/>"#
            );
        }
        _ => return Err(tr_editor_error_unsupported_layer(ui_lang()).into()),
    }
    let svg = format!(
        r#"<svg xmlns="http://www.w3.org/2000/svg" width="{sw}" height="{sh}" viewBox="{left} {top} {sw} {sh}"><g stroke="{c}" stroke-width="{pen}" stroke-linecap="round" stroke-linejoin="round" fill="none">{body}</g></svg>"#
    );
    let mut opts = usvg::Options::default();
    if body.contains("<text") {
        opts.fontdb = appearance::watermark_fonts();
    }
    opts.image_href_resolver.resolve_string = Box::new(|_, _| None);
    let tree = usvg::Tree::from_str(&svg, &opts).map_err(|e| e.to_string())?;
    let mut pix =
        tiny_skia::Pixmap::new(sw, sh).ok_or_else(|| tr_editor_error_layer_too_large(ui_lang()))?;
    resvg::render(&tree, tiny_skia::Transform::identity(), &mut pix.as_mut());
    let mut raw = pix.take();
    for px in raw.chunks_exact_mut(4) {
        let a = u32::from(px[3]);
        if a > 0 && a < 255 {
            for c in &mut px[..3] {
                *c = ((u32::from(*c) * 255 + a / 2) / a).min(255) as u8;
            }
        }
    }
    Ok(RgbaImage::from_raw(sw, sh, raw).unwrap())
}

fn vector(layer: &Layer, w: u32, h: u32) -> Res<(RgbaImage, i64, i64)> {
    let (left, top, sw, sh) = vector_rect(layer, w, h);
    Ok((vector_in_rect(layer, w, h, left, top, sw, sh)?, left, top))
}

fn composite(dst: &mut RgbaImage, src: &RgbaImage, x: i64, y: i64, layer: &Layer) {
    let m = &layer.m;
    let opacity = num(m, "Opacity", 1.).clamp(0., 1.);
    let style = &m["Style"];
    let blend = style["Blend"].as_str().unwrap_or("Normal");
    let overlay = appearance::parse_color(style["Overlay"].as_str().unwrap_or("#FF535F"))
        .unwrap_or([255, 83, 95, 255]);
    let invert = style["InvertMask"] == true;
    let clip = style["Clip"] == true;
    let use_overlay = style["UseOverlay"] == true;
    let i_start = 0i64.saturating_sub(x).clamp(0, src.width() as i64) as u32;
    let j_start = 0i64.saturating_sub(y).clamp(0, src.height() as i64) as u32;
    let i_end = (dst.width() as i64)
        .saturating_sub(x)
        .clamp(0, src.width() as i64) as u32;
    let j_end = (dst.height() as i64)
        .saturating_sub(y)
        .clamp(0, src.height() as i64) as u32;
    if i_start >= i_end || j_start >= j_end {
        return;
    }
    for j in j_start..j_end {
        let v = (y + j as i64) as u32;
        for i in i_start..i_end {
            let p = src[(i, j)];
            if p[3] == 0 {
                continue;
            }
            let u = (x + i as i64) as u32;
            let d = &mut dst[(u, v)];
            let mut a = p[3] as f64 * opacity;
            if let Some(mask) = &layer.mask {
                let k = mask[(
                    i * mask.width() / src.width(),
                    j * mask.height() / src.height(),
                )][3];
                a *= if invert { 255 - k } else { k } as f64 / 255.;
            }
            if clip {
                a *= d[3] as f64 / 255.;
            }
            let mut out = p;
            out[3] = a.round() as u8;
            if blend == "Normal" {
                if use_overlay {
                    out.0[..3].copy_from_slice(&overlay[..3]);
                }
                d.blend(&out);
                continue;
            }
            for ch in 0..3 {
                let base = d[ch] as f32 / 255.;
                let over = if use_overlay { overlay[ch] } else { p[ch] } as f32 / 255.;
                let value = match blend {
                    "Multiply" => base * over,
                    "Screen" => 1. - (1. - base) * (1. - over),
                    "Overlay" => {
                        if base < 0.5 {
                            2. * base * over
                        } else {
                            1. - 2. * (1. - base) * (1. - over)
                        }
                    }
                    "Darken" => base.min(over),
                    "Lighten" => base.max(over),
                    "Difference" => (base - over).abs(),
                    "Add" => base + over,
                    "Subtract" => base - over,
                    "Exclusion" => base + over - 2. * base * over,
                    _ => over,
                };
                out[ch] = (value * 255.).round() as u8;
            }
            d.blend(&out);
        }
    }
}

fn image_piece(layer: &Layer) -> Res<Option<(RgbaImage, i64, i64)>> {
    let Some(img) = &layer.asset else {
        return Ok(None);
    };
    let [l, t, r, b] = layer.bounds();
    let (nw, nh) = (
        (r - l).round().max(1.) as u32,
        (b - t).round().max(1.) as u32,
    );
    let scaled = crate::raster::scale(img, img.width(), img.height(), nw, nh)
        .ok_or_else(|| tr_editor_error_layer_dimensions_too_large(ui_lang()))?;
    Ok(Some((
        RgbaImage::from_raw(nw, nh, scaled).unwrap(),
        l as i64,
        t as i64,
    )))
}

fn raster_plan(layer: &Layer, w: u32, h: u32) -> Option<RasterPlan> {
    if w == 0 || h == 0 {
        return None;
    }
    let m = &layer.m;
    let k = layer.kind();
    let [l, t, r, b] = layer.bounds();
    let x = l.floor().clamp(0., w as f64) as u32;
    let y = t.floor().clamp(0., h as f64) as u32;
    let sw = (r.ceil() as u32).min(w).saturating_sub(x);
    let sh = (b.ceil() as u32).min(h).saturating_sub(y);
    if sw == 0 || sh == 0 {
        return None;
    }
    let write = Rect {
        l: x,
        t: y,
        r: x + sw,
        b: y + sh,
    };
    let read = if k == 14 {
        Rect {
            l: x,
            t: y.saturating_sub(1),
            r: x + sw,
            b: (y + sh + 1).min(h),
        }
    } else {
        let zoom = if k == 17 {
            num(m, "Zoom", 2.).clamp(1., 20.)
        } else {
            1.
        };
        let (rw, rh) = (
            ((sw as f64 / zoom) as u32).max(1),
            ((sh as f64 / zoom) as u32).max(1),
        );
        let (sx, sy) = if k == 10 {
            (num(m, "SourceX", 0.) as u32, num(m, "SourceY", 0.) as u32)
        } else {
            (x + (sw - rw) / 2, y + (sh - rh) / 2)
        };
        let rx = sx.min(w - rw);
        let ry = sy.min(h - rh);
        Rect {
            l: rx,
            t: ry,
            r: rx + rw,
            b: ry + rh,
        }
    };
    Some(RasterPlan { write, read })
}

fn raster_piece(
    layer: &Layer,
    src: &RgbaImage,
    src_origin: (u32, u32),
    h: u32,
    plan: RasterPlan,
) -> Res<RgbaImage> {
    let m = &layer.m;
    let k = layer.kind();
    let (x, y, sw, sh) = (
        plan.write.l,
        plan.write.t,
        plan.write.width(),
        plan.write.height(),
    );
    let (ox, oy) = src_origin;
    if k == 14 {
        let top_y = y.saturating_sub(1) - oy;
        let bot_y = (y + sh).min(h - 1) - oy;
        let base_x = x - ox;
        let mut part = RgbaImage::new(sw, sh);
        for i in 0..sw {
            let a = src[(base_x + i, top_y)];
            let b = src[(base_x + i, bot_y)];
            for j in 0..sh {
                part[(i, j)] = Rgba(std::array::from_fn(|c| {
                    ((a[c] as u32 * (sh - j) + b[c] as u32 * j) / sh) as u8
                }));
            }
        }
        return Ok(part);
    }
    let (rx, ry, rw, rh) = (
        plan.read.l - ox,
        plan.read.t - oy,
        plan.read.width(),
        plan.read.height(),
    );
    let mut part = image::imageops::crop_imm(src, rx, ry, rw, rh).to_image();
    match k {
        15 | 16 => filter(
            &mut part,
            if k == 15 { "Blur" } else { "Pixelate" },
            num(m, "Width", 12.) as i32,
        )?,
        17 => part = image::imageops::resize(&part, sw, sh, image::imageops::Triangle),
        _ => (),
    }
    Ok(part)
}

// Integer-aligned spotlights cover the entire desktop except for a hole.
// Avoid creating a full-screen SVG, mask and RGBA layer just to darken it.
// Build the opaque-channel lookup with the very same blend as composite().
fn spotlight(dst: &mut RgbaImage, layer: &Layer, left: u32, top: u32) -> bool {
    let style = &layer.m["Style"];
    let bounds = layer.bounds();
    if layer.mask.is_some()
        || has_layer_effect(layer)
        || style["UseOverlay"] == true
        || style["Clip"] == true
        || style["Blend"].as_str().unwrap_or("Normal") != "Normal"
        || bounds.iter().any(|v| v.fract() != 0.)
    {
        return false;
    }
    let opacity = num(&layer.m, "Opacity", 1.).clamp(0., 1.);
    let black = Rgba([0, 0, 0, (opacity * 255.).round() as u8]);
    let mut table = [0u8; 256];
    let mut alpha = 255;
    for (i, tone) in table.iter_mut().enumerate() {
        let mut pixel = Rgba([i as u8, 0, 0, 255]);
        pixel.blend(&black);
        *tone = pixel[0];
        alpha = pixel[3];
    }
    let shade = |span: &mut [u8]| {
        for p in span.chunks_exact_mut(4) {
            if p[3] == 255 {
                p[0] = table[p[0] as usize];
                p[1] = table[p[1] as usize];
                p[2] = table[p[2] as usize];
                p[3] = alpha;
            } else {
                Rgba::from_slice_mut(p).blend(&black);
            }
        }
    };
    let [l, t, r, b] = bounds.map(|v| v as u32);
    let width = dst.width();
    let lo = l.saturating_sub(left).min(width) as usize * 4;
    let hi = r.saturating_sub(left).min(width) as usize * 4;
    for (i, row) in dst.chunks_exact_mut(width as usize * 4).enumerate() {
        if (t..b).contains(&(top + i as u32)) {
            shade(&mut row[..lo]);
            shade(&mut row[hi..]);
        } else {
            shade(row);
        }
    }
    true
}

pub(super) fn draw(dst: &mut RgbaImage, layer: &Layer) -> Res<()> {
    let m = &layer.m;
    if m["Style"]["Hidden"] == true {
        return Ok(());
    }
    let (w, h) = dst.dimensions();
    let k = layer.kind();
    let (piece, left, top) = if m["Style"]["Adjustment"] == true {
        (dst.clone(), 0, 0)
    } else if k == 18 && spotlight(dst, layer, 0, 0) {
        return Ok(());
    } else if k == 9 {
        let Some(piece) = image_piece(layer)? else {
            return Ok(());
        };
        piece
    } else if matches!(k, 10 | 14..=17) {
        let Some(plan) = raster_plan(layer, w, h) else {
            return Ok(());
        };
        let part = raster_piece(layer, dst, (0, 0), h, plan)?;
        (part, i64::from(plan.write.l), i64::from(plan.write.t))
    } else {
        vector(layer, w, h)?
    };
    finish(dst, piece, left, top, layer)
}

fn has_layer_effect(layer: &Layer) -> bool {
    layer.m["Style"]["Effect"]
        .as_str()
        .is_some_and(|e| !e.is_empty() && e != "Original")
}

fn apply_layer_effect(piece: &mut RgbaImage, layer: &Layer) -> Res<()> {
    let m = &layer.m;
    if let Some(effect) = m["Style"]["Effect"].as_str() {
        filter(piece, effect, num(&m["Style"], "Amount", 20.) as i32)?;
    }
    Ok(())
}

fn finish(
    dst: &mut RgbaImage,
    mut piece: RgbaImage,
    left: i64,
    top: i64,
    layer: &Layer,
) -> Res<()> {
    apply_layer_effect(&mut piece, layer)?;
    composite(dst, &piece, left, top, layer);
    Ok(())
}

pub(super) struct Preview {
    pub base: Arc<RgbaImage>,
    pub patch: Option<(u32, u32, RgbaImage)>,
}

impl Preview {
    pub fn full(base: Arc<RgbaImage>) -> Self {
        Self { base, patch: None }
    }

    pub fn dimensions(&self) -> (u32, u32) {
        self.base.dimensions()
    }

    pub fn new(doc: &Document) -> Res<Self> {
        if num(&doc.background, "Mode", 0.) != 0. {
            return Ok(Self::full(Arc::new(doc.render()?)));
        }
        let (w, h) = doc.src.dimensions();
        let mut result = Self::full(doc.src.clone());
        let visible = doc.layers.iter().filter(|l| l.m["Style"]["Hidden"] != true);
        let (mut x, mut y, mut right, mut bottom) = (w, h, 0, 0);
        for layer in visible.clone() {
            // Raster tools can read outside their bounds. Background frames and
            // adjustments can change every pixel, including the canvas size.
            if !matches!(layer.kind(), 1..=8 | 11..=13 | 19 | 20)
                || layer.m["Style"]["Adjustment"] == true
            {
                return Ok(Self::full(Arc::new(doc.render()?)));
            }
            let (l, t, sw, sh) = vector_rect(layer, w, h);
            x = x.min(l as u32);
            y = y.min(t as u32);
            right = right.max((l as u32 + sw).min(w));
            bottom = bottom.max((t as u32 + sh).min(h));
        }
        if visible.clone().next().is_none() {
            return Ok(result);
        }
        if x >= right || y >= bottom || (x == 0 && y == 0 && right == w && bottom == h) {
            return Ok(Self::full(Arc::new(doc.render()?)));
        }

        let mut patch = RgbaImage::new(right - x, bottom - y);
        if crate::raster::crop(
            &doc.src,
            w,
            h,
            x,
            y,
            patch.width(),
            patch.height(),
            &mut patch,
        )
        .is_none()
        {
            drop(patch);
            return Ok(Self::full(Arc::new(doc.render()?)));
        }
        for layer in visible {
            let (piece, left, top) = vector(layer, w, h)?;
            finish(&mut patch, piece, left - x as i64, top - y as i64, layer)?;
        }
        result.patch = Some((x, y, patch));
        Ok(result)
    }
}
