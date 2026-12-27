use super::*;
use image::{Pixel, Rgba};
use resvg::{tiny_skia, usvg};
use std::fmt::Write;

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
// Keep the original SVG viewport even when compositing into a local patch.
// Changing it can affect antialiasing, filters and mask coordinates.
fn vector_rect(layer: &Layer, w: u32, h: u32) -> (i64, i64, u32, u32) {
    let [l, t, r, b] = layer.bounds();
    let pen = num(&layer.m, "Width", 4.).clamp(0.4, 4096.);
    let size = num(&layer.m, "Size", 22.).clamp(1., 8192.);
    let bend = num(&layer.m, "Bend", 0.);
    let mut extra = (pen * 5. + size * 1.6 + bend.abs()).max(5.);
    match layer.kind() {
        18 => extra = w.max(h) as f64,
        20 => extra += size * 5.,
        _ => (),
    }
    let left = (l - extra).floor().clamp(0., w as f64) as i64;
    let top = (t - extra).floor().clamp(0., h as f64) as i64;
    let sw = ((r + extra).ceil().clamp(0., w as f64) as i64 - left).max(1) as u32;
    let sh = ((b + extra).ceil().clamp(0., h as f64) as i64 - top).max(1) as u32;
    (left, top, sw, sh)
}

fn vector(layer: &Layer, w: u32, h: u32) -> Res<(RgbaImage, i64, i64)> {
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
            for (i, line) in label.lines().take(512).enumerate() {
                body += &text(l + 4., t + size + size * 1.22 * i as f64, size, line, &c, m)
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
    let (left, top, sw, sh) = vector_rect(layer, w, h);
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
    Ok((RgbaImage::from_raw(sw, sh, raw).unwrap(), left, top))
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
    for (i, j, p) in src.enumerate_pixels() {
        if p[3] == 0 {
            continue;
        }
        let (u, v) = (x + i as i64, y + j as i64);
        if u < 0 || v < 0 || u >= dst.width() as i64 || v >= dst.height() as i64 {
            continue;
        }
        let d = &mut dst[(u as u32, v as u32)];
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
        let mut out = *p;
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
pub(super) fn draw(dst: &mut RgbaImage, layer: &Layer) -> Res<()> {
    let m = &layer.m;
    if m["Style"]["Hidden"] == true {
        return Ok(());
    }
    let (w, h) = dst.dimensions();
    let k = layer.kind();
    let [l, t, r, b] = layer.bounds();
    let x = l.floor().clamp(0., w as f64) as u32;
    let y = t.floor().clamp(0., h as f64) as u32;
    let sw = (r.ceil() as u32).min(w).saturating_sub(x);
    let sh = (b.ceil() as u32).min(h).saturating_sub(y);
    let (piece, left, top) = if m["Style"]["Adjustment"] == true {
        (dst.clone(), 0, 0)
    } else if k == 9 {
        let Some(img) = &layer.asset else {
            return Ok(());
        };
        let (nw, nh) = (
            (r - l).round().max(1.) as u32,
            (b - t).round().max(1.) as u32,
        );
        let scaled = crate::raster::scale(img, img.width(), img.height(), nw, nh)
            .ok_or_else(|| tr_editor_error_layer_dimensions_too_large(ui_lang()))?;
        (
            RgbaImage::from_raw(nw, nh, scaled).unwrap(),
            l as i64,
            t as i64,
        )
    } else if matches!(k, 10 | 14..=17) {
        if sw == 0 || sh == 0 {
            return Ok(());
        }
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
        let mut part =
            image::imageops::crop_imm(&*dst, sx.min(w - rw), sy.min(h - rh), rw, rh).to_image();
        match k {
            14 => {
                for i in 0..sw {
                    let a = dst[(x + i, y.saturating_sub(1))];
                    let b = dst[(x + i, (y + sh).min(h - 1))];
                    for j in 0..sh {
                        part[(i, j)] = Rgba(std::array::from_fn(|c| {
                            ((a[c] as u32 * (sh - j) + b[c] as u32 * j) / sh) as u8
                        }));
                    }
                }
            }
            15 | 16 => filter(
                &mut part,
                if k == 15 { "Blur" } else { "Pixelate" },
                num(m, "Width", 12.) as i32,
            )?,
            17 => part = image::imageops::resize(&part, sw, sh, image::imageops::Triangle),
            _ => (),
        }
        (part, x as i64, y as i64)
    } else {
        vector(layer, w, h)?
    };
    finish(dst, piece, left, top, layer)
}

fn finish(
    dst: &mut RgbaImage,
    mut piece: RgbaImage,
    left: i64,
    top: i64,
    layer: &Layer,
) -> Res<()> {
    let m = &layer.m;
    if let Some(effect) = m["Style"]["Effect"].as_str() {
        filter(&mut piece, effect, num(&m["Style"], "Amount", 20.) as i32)?;
    }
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
