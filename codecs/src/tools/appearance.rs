//! Automatic workflow styling, backdrop framing, color formatting, and image analysis.
use super::*;
use crate::localized::*;
use crate::ui_lang;
use resvg::{tiny_skia, usvg};
use std::{
    fmt::Write as _,
    sync::{Arc, OnceLock},
};

const MAX_SIDE: u32 = 65535;
const MAX_PAD: i32 = 6000;
const MAX_SHADOW: i32 = 160;
const MAX_RECIPE_PAD: i32 = 3000;
const MAX_RECIPE_EDGE: i32 = 16384;

#[derive(Clone, Debug)]
struct Backdrop {
    mode: i32,
    padding: i32,
    radius: i32,
    shadow: i32,
    margin: i32,
    angle: i32,
    ratio: i32,
    start: String,
    end: String,
    image_path: Option<String>,
}

impl Default for Backdrop {
    fn default() -> Self {
        Self {
            mode: 3,
            padding: 60,
            radius: 16,
            shadow: 22,
            margin: 0,
            angle: 35,
            ratio: 0,
            start: "#7FADFF".into(),
            end: "#6253C3".into(),
            image_path: None,
        }
    }
}

impl Backdrop {
    fn from_value(v: &Value) -> Self {
        let d = Self::default();
        if !v.is_object() {
            return d;
        }
        let image_path = v["Image"]
            .as_str()
            .or_else(|| v["ImagePath"].as_str())
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .map(str::to_owned);
        Self {
            mode: json_i32(&v["Mode"], d.mode),
            padding: json_i32(&v["Padding"], d.padding),
            radius: json_i32(&v["Radius"], d.radius),
            shadow: json_i32(&v["Shadow"], d.shadow),
            margin: json_i32(&v["Margin"], d.margin),
            angle: json_i32(&v["Angle"], d.angle),
            ratio: json_i32(&v["Ratio"], d.ratio),
            start: v["Start"]
                .as_str()
                .filter(|s| !s.trim().is_empty())
                .map(str::to_owned)
                .unwrap_or(d.start),
            end: v["End"]
                .as_str()
                .filter(|s| !s.trim().is_empty())
                .map(str::to_owned)
                .unwrap_or(d.end),
            image_path,
        }
    }
}

fn json_i32(v: &Value, default: i32) -> i32 {
    v.as_i64()
        .or_else(|| v.as_f64().map(|f| f.round() as i64))
        .or_else(|| v.as_str().and_then(|s| s.trim().parse::<i64>().ok()))
        .map(|n| n.clamp(i32::MIN as i64, i32::MAX as i64) as i32)
        .unwrap_or(default)
}

fn check_size(w: u32, h: u32) -> Res<usize> {
    let lang = ui_lang();
    if w < 1 || h < 1 || w > MAX_SIDE || h > MAX_SIDE {
        return Err(tr_util_appearance_error_image_size(lang).into());
    }
    crate::rgba_len(w, h).ok_or_else(|| tr_util_appearance_error_image_size(lang).into())
}

fn linear_lut() -> &'static [f64; 256] {
    static LUT: OnceLock<[f64; 256]> = OnceLock::new();
    LUT.get_or_init(|| {
        let mut table = [0.0f64; 256];
        for (i, slot) in table.iter_mut().enumerate() {
            let s = i as f64 / 255.0;
            *slot = if s <= 0.04045 {
                s / 12.92
            } else {
                ((s + 0.055) / 1.055).powf(2.4)
            };
        }
        table
    })
}

fn luminance(c: [u8; 4]) -> f64 {
    let lut = linear_lut();
    0.2126 * lut[c[0] as usize] + 0.7152 * lut[c[1] as usize] + 0.0722 * lut[c[2] as usize]
}

fn contrast_ratio(a: [u8; 4], b: [u8; 4]) -> f64 {
    let (x, y) = (luminance(a), luminance(b));
    (x.max(y) + 0.05) / (x.min(y) + 0.05)
}

fn average_color(img: &RgbaImage) -> [u8; 4] {
    let raw = img.as_raw();
    let n = (raw.len() / 4) as u64;
    if n == 0 {
        return [0, 0, 0, 0];
    }
    let (mut r, mut g, mut b, mut a) = (0u64, 0u64, 0u64, 0u64);
    for px in raw.chunks_exact(4) {
        r += u64::from(px[0]);
        g += u64::from(px[1]);
        b += u64::from(px[2]);
        a += u64::from(px[3]);
    }
    [(r / n) as u8, (g / n) as u8, (b / n) as u8, (a / n) as u8]
}

fn text_color(img: &RgbaImage) -> [u8; 4] {
    let mean = average_color(img);
    let avg = luminance(mean);
    let lut = linear_lut();
    let mut best = -1.0f64;
    let mut chosen = mean;
    for px in img.as_raw().chunks_exact(4) {
        let lum = 0.2126 * lut[px[0] as usize]
            + 0.7152 * lut[px[1] as usize]
            + 0.0722 * lut[px[2] as usize];
        let diff = (lum - avg).abs() * f64::from(px[3]);
        if diff > best {
            best = diff;
            chosen = [px[0], px[1], px[2], px[3]];
        }
    }
    chosen
}

fn format_color(c: [u8; 4], format: &str) -> String {
    let [r, g, b, a] = c;
    match format {
        "OKLCH" => {
            let lut = linear_lut();
            let (lr, lg, lb) = (lut[r as usize], lut[g as usize], lut[b as usize]);
            let l = (0.4122214708 * lr + 0.5363325363 * lg + 0.0514459929 * lb).cbrt();
            let m = (0.2119034982 * lr + 0.6806995451 * lg + 0.1073969566 * lb).cbrt();
            let s = (0.0883024619 * lr + 0.2817188376 * lg + 0.6299787005 * lb).cbrt();
            let light = (0.2104542553 * l + 0.793617785 * m - 0.0040720468 * s).max(0.0);
            let ca = 1.9779984951 * l - 2.428592205 * m + 0.4505937099 * s;
            let cb = 0.0259040371 * l + 0.7827717662 * m - 0.808675766 * s;
            let chroma = ca.hypot(cb);
            let mut hue = if chroma < 1e-6 {
                0.0
            } else {
                (cb.atan2(ca).to_degrees() + 360.0) % 360.0
            };
            if hue >= 360.0 || hue < 0.0 {
                hue = 0.0;
            }
            format!("oklch({:.2}% {:.4} {:.2})", light * 100.0, chroma, hue)
        }
        "HEXA" => format!("#{r:02X}{g:02X}{b:02X}{a:02X}"),
        "RGB" => format!("rgb({r}, {g}, {b})"),
        "RGBA" => format!("rgba({r}, {g}, {b}, {:.3})", f64::from(a) / 255.0),
        "HSL" => {
            let rf = f64::from(r) / 255.0;
            let gf = f64::from(g) / 255.0;
            let bf = f64::from(b) / 255.0;
            let max = rf.max(gf).max(bf);
            let min = rf.min(gf).min(bf);
            let delta = max - min;
            let lit = (max + min) * 0.5;
            let sat = if delta == 0.0 {
                0.0
            } else if lit <= 0.5 {
                delta / (max + min)
            } else {
                delta / (2.0 - max - min)
            };
            let mut hue = if delta == 0.0 {
                0.0
            } else if (max - rf).abs() == 0.0 {
                60.0 * ((gf - bf) / delta)
            } else if (max - gf).abs() == 0.0 {
                60.0 * (2.0 + (bf - rf) / delta)
            } else {
                60.0 * (4.0 + (rf - gf) / delta)
            };
            if hue < 0.0 {
                hue += 360.0;
            }
            let h = (hue.round() as i32).rem_euclid(360);
            format!("hsl({h}, {:.0}%, {:.0}%)", sat * 100.0, lit * 100.0)
        }
        _ => format!("#{r:02X}{g:02X}{b:02X}"),
    }
}

pub(super) fn color(img: &RgbaImage, format: &str, text: bool) -> String {
    let px = if text {
        text_color(img)
    } else if img.width() == 1 && img.height() == 1 {
        img.get_pixel(0, 0).0
    } else {
        average_color(img)
    };
    format_color(px, format)
}

fn hex_nibble(b: u8) -> Option<u8> {
    let v = match b {
        b'0'..=b'9' => b - b'0',
        b'a'..=b'f' => b - b'a' + 10,
        b'A'..=b'F' => b - b'A' + 10,
        _ => return None,
    };
    Some((v << 4) | v)
}

fn hex_byte(pair: &[u8]) -> Option<u8> {
    let hi = match pair[0] {
        b'0'..=b'9' => pair[0] - b'0',
        b'a'..=b'f' => pair[0] - b'a' + 10,
        b'A'..=b'F' => pair[0] - b'A' + 10,
        _ => return None,
    };
    let lo = match pair[1] {
        b'0'..=b'9' => pair[1] - b'0',
        b'a'..=b'f' => pair[1] - b'a' + 10,
        b'A'..=b'F' => pair[1] - b'A' + 10,
        _ => return None,
    };
    Some((hi << 4) | lo)
}

pub(super) fn parse_color(value: &str) -> Res<[u8; 4]> {
    parse_color_lang(value, ui_lang())
}

fn parse_color_lang(value: &str, lang: UiLang) -> Res<[u8; 4]> {
    let trimmed = value.trim();
    if trimmed.is_empty() {
        return Err(tr_util_appearance_error_color_empty(lang).into());
    }
    if let Some(hex) = trimmed.strip_prefix('#') {
        let bytes = hex.as_bytes();
        let parsed = (|| match bytes.len() {
            3 => Some([
                hex_nibble(bytes[0])?,
                hex_nibble(bytes[1])?,
                hex_nibble(bytes[2])?,
                255,
            ]),
            4 => Some([
                hex_nibble(bytes[1])?,
                hex_nibble(bytes[2])?,
                hex_nibble(bytes[3])?,
                hex_nibble(bytes[0])?,
            ]),
            6 => Some([
                hex_byte(&bytes[0..2])?,
                hex_byte(&bytes[2..4])?,
                hex_byte(&bytes[4..6])?,
                255,
            ]),
            8 => Some([
                hex_byte(&bytes[2..4])?,
                hex_byte(&bytes[4..6])?,
                hex_byte(&bytes[6..8])?,
                hex_byte(&bytes[0..2])?,
            ]),
            _ => None,
        })();
        return parsed.ok_or_else(|| tr_util_appearance_error_color_invalid(lang, value));
    }
    let named = match trimmed.to_ascii_lowercase().as_str() {
        "transparent" => [0, 0, 0, 0],
        "black" => [0, 0, 0, 255],
        "white" => [255, 255, 255, 255],
        "red" => [255, 0, 0, 255],
        "green" => [0, 128, 0, 255],
        "lime" => [0, 255, 0, 255],
        "blue" => [0, 0, 255, 255],
        "yellow" => [255, 255, 0, 255],
        "cyan" | "aqua" => [0, 255, 255, 255],
        "magenta" | "fuchsia" => [255, 0, 255, 255],
        "gray" | "grey" => [128, 128, 128, 255],
        "silver" => [192, 192, 192, 255],
        "orange" => [255, 165, 0, 255],
        "coral" => [255, 127, 80, 255],
        "navy" => [0, 0, 128, 255],
        "teal" => [0, 128, 128, 255],
        "purple" => [128, 0, 128, 255],
        "maroon" => [128, 0, 0, 255],
        "olive" => [128, 128, 0, 255],
        _ => return Err(tr_util_appearance_error_color_unknown(lang, value)),
    };
    Ok(named)
}

pub(super) fn fit_image(img: &RgbaImage, edge: u32) -> Res<RgbaImage> {
    let lang = ui_lang();
    let (w, h) = img.dimensions();
    check_size(w, h)?;
    let edge = edge.clamp(1, MAX_RECIPE_EDGE as u32);
    let max_side = w.max(h);
    if max_side <= edge {
        return Ok(img.clone());
    }
    let factor = f64::from(edge) / f64::from(max_side);
    let nw = (f64::from(w) * factor).round().max(1.0) as u32;
    let nh = (f64::from(h) * factor).round().max(1.0) as u32;
    check_size(nw, nh)?;
    let scaled = crate::raster::scale(img.as_raw(), w, h, nw, nh)
        .ok_or_else(|| tr_util_appearance_error_scale(lang).to_string())?;
    RgbaImage::from_raw(nw, nh, scaled)
        .ok_or_else(|| tr_util_appearance_error_scale(lang).to_string())
}

fn rotate_image(img: &RgbaImage, degrees: i32) -> Res<RgbaImage> {
    let lang = ui_lang();
    let (w, h) = img.dimensions();
    let len = check_size(w, h)?;
    let mut dst = vec![0u8; len];
    let (ow, oh) = crate::raster::rotate(img.as_raw(), w, h, degrees, &mut dst)
        .ok_or_else(|| tr_util_appearance_error_rotate_multiple(lang).to_string())?;
    RgbaImage::from_raw(ow, oh, dst)
        .ok_or_else(|| tr_util_appearance_error_rotate_invalid(lang).to_string())
}

fn flip_image(img: &RgbaImage, horizontal: bool) -> Res<RgbaImage> {
    let lang = ui_lang();
    let (w, h) = img.dimensions();
    let len = check_size(w, h)?;
    let mut dst = vec![0u8; len];
    crate::raster::flip(img.as_raw(), w, h, horizontal, &mut dst)
        .ok_or_else(|| tr_util_appearance_error_flip(lang).to_string())?;
    RgbaImage::from_raw(w, h, dst)
        .ok_or_else(|| tr_util_appearance_error_flip_invalid(lang).to_string())
}

#[inline]
fn to_u8(v: f64) -> u8 {
    (v.clamp(0.0, 255.0) + 0.5) as u8
}

#[inline]
fn blend_premul_over_straight(dst: &mut [u8], sr_p: f64, sg_p: f64, sb_p: f64, sa: f64) {
    if sa <= 0.0 {
        return;
    }
    if sa >= 1.0 {
        dst[0] = to_u8(sr_p * 255.0);
        dst[1] = to_u8(sg_p * 255.0);
        dst[2] = to_u8(sb_p * 255.0);
        dst[3] = 255;
        return;
    }
    let da = f64::from(dst[3]) / 255.0;
    let inv = 1.0 - sa;
    if da <= 0.0 {
        dst[0] = to_u8((sr_p / sa) * 255.0);
        dst[1] = to_u8((sg_p / sa) * 255.0);
        dst[2] = to_u8((sb_p / sa) * 255.0);
        dst[3] = to_u8(sa * 255.0);
    } else if da >= 1.0 {
        dst[0] = to_u8(sr_p * 255.0 + f64::from(dst[0]) * inv);
        dst[1] = to_u8(sg_p * 255.0 + f64::from(dst[1]) * inv);
        dst[2] = to_u8(sb_p * 255.0 + f64::from(dst[2]) * inv);
        dst[3] = 255;
    } else {
        let out_a = sa + da * inv;
        let d_scale = da * inv;
        let out_r = (sr_p * 255.0 + f64::from(dst[0]) * d_scale) / out_a;
        let out_g = (sg_p * 255.0 + f64::from(dst[1]) * d_scale) / out_a;
        let out_b = (sb_p * 255.0 + f64::from(dst[2]) * d_scale) / out_a;
        dst[0] = to_u8(out_r);
        dst[1] = to_u8(out_g);
        dst[2] = to_u8(out_b);
        dst[3] = to_u8(out_a * 255.0);
    }
}

#[inline]
fn blend_straight_over_straight(dst: &mut [u8], src: [u8; 4], cov: f64) {
    if cov <= 0.0 || src[3] == 0 {
        return;
    }
    if cov >= 1.0 && src[3] == 255 {
        dst[..4].copy_from_slice(&src);
        return;
    }
    let sa = (f64::from(src[3]) / 255.0) * cov;
    let sr_p = (f64::from(src[0]) / 255.0) * sa;
    let sg_p = (f64::from(src[1]) / 255.0) * sa;
    let sb_p = (f64::from(src[2]) / 255.0) * sa;
    blend_premul_over_straight(dst, sr_p, sg_p, sb_p, sa);
}

#[inline]
fn blend_black_alpha(dst: &mut [u8], alpha: u8) {
    if alpha == 0 {
        return;
    }
    let da = dst[3];
    if da == 0 {
        dst[0] = 0;
        dst[1] = 0;
        dst[2] = 0;
        dst[3] = alpha;
        return;
    }
    if da == 255 {
        let inv = u16::from(255 - alpha);
        dst[0] = ((u16::from(dst[0]) * inv + 127) / 255) as u8;
        dst[1] = ((u16::from(dst[1]) * inv + 127) / 255) as u8;
        dst[2] = ((u16::from(dst[2]) * inv + 127) / 255) as u8;
        return;
    }
    let sa_f = f64::from(alpha) / 255.0;
    let da_f = f64::from(da) / 255.0;
    let inv = 1.0 - sa_f;
    let out_a = sa_f + da_f * inv;
    let scale = (da_f * inv) / out_a;
    dst[0] = to_u8(f64::from(dst[0]) * scale);
    dst[1] = to_u8(f64::from(dst[1]) * scale);
    dst[2] = to_u8(f64::from(dst[2]) * scale);
    dst[3] = to_u8(out_a * 255.0);
}

#[inline]
fn rounded_rect_coverage(x: u32, y: u32, w: u32, h: u32, rx: f64, ry: f64) -> f64 {
    if rx <= 0.001 || ry <= 0.001 {
        return 1.0;
    }
    let px = f64::from(x) + 0.5;
    let py = f64::from(y) + 0.5;
    let qx = (rx - px).max(px - (f64::from(w) - rx)).max(0.0);
    let qy = (ry - py).max(py - (f64::from(h) - ry)).max(0.0);
    if qx == 0.0 || qy == 0.0 {
        return 1.0;
    }
    let d = if (rx - ry).abs() < 1e-6 {
        qx.hypot(qy) - rx
    } else {
        let nx = qx / rx;
        let ny = qy / ry;
        let len = nx.hypot(ny);
        let grad = (nx / rx).hypot(ny / ry);
        if grad > 0.0 {
            (len - 1.0) * len / grad
        } else {
            -rx.min(ry)
        }
    };
    (0.5 - d).clamp(0.0, 1.0)
}

fn blur_alpha_1ch(data: &mut [u8], w: usize, h: usize, radius: usize) {
    if w == 0 || h == 0 || radius == 0 {
        return;
    }
    let mut scratch = vec![0u8; data.len()];
    fn pass(
        src: &[u8],
        dst: &mut [u8],
        lines: usize,
        n: usize,
        step: usize,
        line_stride: usize,
        radius: usize,
    ) {
        for line in 0..lines {
            let start = line * line_stride;
            let (mut left, mut right, mut sum) = (0usize, 0usize, 0u32);
            for x in 0..n {
                while right < n && right <= x + radius {
                    sum += u32::from(src[start + step * right]);
                    right += 1;
                }
                if left + radius < x {
                    sum -= u32::from(src[start + step * left]);
                    left += 1;
                }
                dst[start + step * x] = (sum / (right - left) as u32) as u8;
            }
        }
    }
    for _ in 0..2 {
        pass(data, &mut scratch, h, w, 1, w, radius);
        pass(&scratch, data, w, h, w, 1, radius);
    }
}

fn frame_bounds(w: u32, h: u32, style: &Backdrop) -> Res<(u32, u32, u32, u32)> {
    check_size(w, h)?;
    if style.mode == 0 {
        return Ok((w, h, 0, 0));
    }
    let pad = u64::from(style.padding.clamp(0, MAX_PAD) as u32)
        + u64::from(style.margin.clamp(0, MAX_PAD) as u32);
    let mut width = u64::from(w) + 2 * pad;
    let mut height = u64::from(h) + 2 * pad;
    let ratio = match style.ratio {
        1 => 1.0,
        2 => 16.0 / 9.0,
        3 => 4.0 / 3.0,
        4 => 9.0 / 16.0,
        5 => 3.0 / 2.0,
        _ => 0.0,
    };
    if ratio > 0.0 {
        if (width as f64) < (height as f64) * ratio {
            width = ((height as f64) * ratio).ceil() as u64;
        } else {
            height = ((width as f64) / ratio).ceil() as u64;
        }
    }
    if width > u64::from(MAX_SIDE) || height > u64::from(MAX_SIDE) {
        return Err(tr_util_appearance_error_image_size(ui_lang()).into());
    }
    let (ow, oh) = (width as u32, height as u32);
    check_size(ow, oh)?;
    let tx = (ow - w) / 2;
    let ty = (oh - h) / 2;
    Ok((ow, oh, tx, ty))
}

fn sample_bilinear(img: &RgbaImage, sx: f64, sy: f64) -> [u8; 4] {
    let (w, h) = img.dimensions();
    let x = sx.clamp(0.0, f64::from(w - 1));
    let y = sy.clamp(0.0, f64::from(h - 1));
    let x0 = x.floor() as u32;
    let y0 = y.floor() as u32;
    let x1 = (x0 + 1).min(w - 1);
    let y1 = (y0 + 1).min(h - 1);
    let fx = x - f64::from(x0);
    let fy = y - f64::from(y0);
    let p00 = img.get_pixel(x0, y0).0;
    let p10 = img.get_pixel(x1, y0).0;
    let p01 = img.get_pixel(x0, y1).0;
    let p11 = img.get_pixel(x1, y1).0;
    let w00 = (1.0 - fx) * (1.0 - fy);
    let w10 = fx * (1.0 - fy);
    let w01 = (1.0 - fx) * fy;
    let w11 = fx * fy;
    if p00[3] == 255 && p10[3] == 255 && p01[3] == 255 && p11[3] == 255 {
        return [
            to_u8(
                f64::from(p00[0]) * w00
                    + f64::from(p10[0]) * w10
                    + f64::from(p01[0]) * w01
                    + f64::from(p11[0]) * w11,
            ),
            to_u8(
                f64::from(p00[1]) * w00
                    + f64::from(p10[1]) * w10
                    + f64::from(p01[1]) * w01
                    + f64::from(p11[1]) * w11,
            ),
            to_u8(
                f64::from(p00[2]) * w00
                    + f64::from(p10[2]) * w10
                    + f64::from(p01[2]) * w01
                    + f64::from(p11[2]) * w11,
            ),
            255,
        ];
    }
    let a00 = f64::from(p00[3]) * w00;
    let a10 = f64::from(p10[3]) * w10;
    let a01 = f64::from(p01[3]) * w01;
    let a11 = f64::from(p11[3]) * w11;
    let a = a00 + a10 + a01 + a11;
    if a <= 1e-6 {
        return [0, 0, 0, 0];
    }
    [
        to_u8(
            (f64::from(p00[0]) * a00
                + f64::from(p10[0]) * a10
                + f64::from(p01[0]) * a01
                + f64::from(p11[0]) * a11)
                / a,
        ),
        to_u8(
            (f64::from(p00[1]) * a00
                + f64::from(p10[1]) * a10
                + f64::from(p01[1]) * a01
                + f64::from(p11[1]) * a11)
                / a,
        ),
        to_u8(
            (f64::from(p00[2]) * a00
                + f64::from(p10[2]) * a10
                + f64::from(p01[2]) * a01
                + f64::from(p11[2]) * a11)
                / a,
        ),
        to_u8(a),
    ]
}

pub(super) fn editor_frame(
    src: &RgbaImage,
    model: &Value,
    asset: Option<&RgbaImage>,
) -> Res<RgbaImage> {
    let mut style = Backdrop::from_value(model);
    style.image_path = None;
    frame_inner(src, &style, asset)
}
fn frame_image(src: &RgbaImage, style: &Backdrop) -> Res<RgbaImage> {
    let asset = if style.mode == 4 {
        style
            .image_path
            .as_deref()
            .map(|s| load(Path::new(s)))
            .transpose()?
    } else {
        None
    };
    frame_inner(src, style, asset.as_ref())
}
fn frame_inner(src: &RgbaImage, style: &Backdrop, asset: Option<&RgbaImage>) -> Res<RgbaImage> {
    let (sw, sh) = src.dimensions();
    let (ow, oh, tx, ty) = frame_bounds(sw, sh, style)?;
    if style.mode == 0 {
        return Ok(src.clone());
    }
    let radius = style.radius.clamp(0, MAX_PAD);
    let rx = f64::from(radius).min(f64::from(sw) * 0.5);
    let ry = f64::from(radius).min(f64::from(sh) * 0.5);
    let shadow = style.shadow.clamp(0, MAX_SHADOW);
    let margin = style.margin.clamp(0, MAX_PAD) as u32;

    let mut out = vec![0u8; ow as usize * oh as usize * 4];
    let ow_u = ow as usize;
    let oh_u = oh as usize;

    // 1. Background fill inset by Margin on all sides.
    let bg_w = ow.saturating_sub(margin.saturating_mul(2));
    let bg_h = oh.saturating_sub(margin.saturating_mul(2));
    if bg_w > 0 && bg_h > 0 {
        let bg_x = margin as usize;
        let bg_y = margin as usize;
        let bg_wu = bg_w as usize;
        let bg_hu = bg_h as usize;
        match style.mode {
            2 => {
                let c = parse_color(&style.start)?;
                if c[3] != 0 {
                    for y in bg_y..bg_y + bg_hu {
                        let row = (y * ow_u + bg_x) * 4;
                        for px in out[row..row + bg_wu * 4].chunks_exact_mut(4) {
                            px.copy_from_slice(&c);
                        }
                    }
                }
            }
            3 => {
                let c0 = parse_color(&style.start)?;
                let c1 = parse_color(&style.end)?;
                let rad = f64::from(style.angle).to_radians();
                let (dy, dx) = rad.sin_cos();
                let span = (dx.abs() + dy.abs()).max(1e-6);
                let dt_dx = dx / (span * f64::from(bg_w));
                let dt_dy = dy / (span * f64::from(bg_h));
                let t_origin = 0.5
                    + ((0.5 / f64::from(bg_w) - 0.5) * dx + (0.5 / f64::from(bg_h) - 0.5) * dy)
                        / span;
                let opaque = c0[3] == 255 && c1[3] == 255;
                let (r0, g0, b0, a0) = (
                    f64::from(c0[0]),
                    f64::from(c0[1]),
                    f64::from(c0[2]),
                    f64::from(c0[3]),
                );
                let (r1, g1, b1, a1) = (
                    f64::from(c1[0]),
                    f64::from(c1[1]),
                    f64::from(c1[2]),
                    f64::from(c1[3]),
                );
                for by in 0..bg_hu {
                    let mut t = t_origin + by as f64 * dt_dy;
                    let row = ((bg_y + by) * ow_u + bg_x) * 4;
                    for px in out[row..row + bg_wu * 4].chunks_exact_mut(4) {
                        let u = t.clamp(0.0, 1.0);
                        if opaque {
                            px[0] = to_u8(r0 + (r1 - r0) * u);
                            px[1] = to_u8(g0 + (g1 - g0) * u);
                            px[2] = to_u8(b0 + (b1 - b0) * u);
                            px[3] = 255;
                        } else {
                            let inv = 1.0 - u;
                            let a = a0 * inv + a1 * u;
                            if a <= 1e-6 {
                                px.fill(0);
                            } else {
                                px[0] = to_u8((r0 * a0 * inv + r1 * a1 * u) / a);
                                px[1] = to_u8((g0 * a0 * inv + g1 * a1 * u) / a);
                                px[2] = to_u8((b0 * a0 * inv + b1 * a1 * u) / a);
                                px[3] = to_u8(a);
                            }
                        }
                        t += dt_dx;
                    }
                }
            }
            4 => {
                if let Some(bg_img) = asset {
                    let (iw, ih) = bg_img.dimensions();
                    if iw > 0 && ih > 0 {
                        let scale =
                            (f64::from(bg_w) / f64::from(iw)).max(f64::from(bg_h) / f64::from(ih));
                        let off_x = (f64::from(bg_w) - f64::from(iw) * scale) * 0.5;
                        let off_y = (f64::from(bg_h) - f64::from(ih) * scale) * 0.5;
                        let inv_scale = 1.0 / scale;
                        for by in 0..bg_hu {
                            let sy = (by as f64 + 0.5 - off_y) * inv_scale - 0.5;
                            let row = ((bg_y + by) * ow_u + bg_x) * 4;
                            for bx in 0..bg_wu {
                                let sx = (bx as f64 + 0.5 - off_x) * inv_scale - 0.5;
                                let c = sample_bilinear(&bg_img, sx, sy);
                                out[row + bx * 4..row + bx * 4 + 4].copy_from_slice(&c);
                            }
                        }
                    }
                }
            }
            _ => {}
        }
    }

    let src_raw = src.as_raw();
    let sw_u = sw as usize;
    let sh_u = sh as usize;
    let tx_u = tx as usize;
    let ty_u = ty as usize;
    let has_radius = rx > 0.001 && ry > 0.001;
    let crx = rx.ceil() as usize;
    let cry = ry.ceil() as usize;

    // 2. Drop shadow (single-channel alpha shifted down and blurred twice).
    if shadow > 0 {
        let dy = (f64::from(shadow) * 0.42).round() as usize;
        let blur_r = ((f64::from(shadow) * 0.65).round() as usize).clamp(1, 100);
        let mut sh_alpha = vec![0u8; ow_u * oh_u];
        for sy in 0..sh_u {
            let dst_y = ty_u + sy + dy;
            if dst_y >= oh_u {
                break;
            }
            let in_y_corner = has_radius && (sy < cry || sy + cry >= sh_u);
            let src_row = sy * sw_u * 4;
            let dst_row = dst_y * ow_u + tx_u;
            for sx in 0..sw_u {
                let sa = src_raw[src_row + sx * 4 + 3];
                if sa == 0 {
                    continue;
                }
                let clipped = if in_y_corner && (sx < crx || sx + crx >= sw_u) {
                    f64::from(sa) * rounded_rect_coverage(sx as u32, sy as u32, sw, sh, rx, ry)
                } else {
                    f64::from(sa)
                };
                sh_alpha[dst_row + sx] = (clipped * 0.48).round() as u8;
            }
        }
        blur_alpha_1ch(&mut sh_alpha, ow_u, oh_u, blur_r);
        for (px, &sa) in out.chunks_exact_mut(4).zip(&sh_alpha) {
            if sa != 0 {
                blend_black_alpha(px, sa);
            }
        }
    }

    // 3. Composite rounded-clipped source image onto the canvas.
    for sy in 0..sh_u {
        let in_y_corner = has_radius && (sy < cry || sy + cry >= sh_u);
        let src_row = sy * sw_u * 4;
        let dst_row = ((ty_u + sy) * ow_u + tx_u) * 4;
        if !in_y_corner {
            for sx in 0..sw_u {
                let s = src_row + sx * 4;
                let d = dst_row + sx * 4;
                let px = [src_raw[s], src_raw[s + 1], src_raw[s + 2], src_raw[s + 3]];
                blend_straight_over_straight(&mut out[d..d + 4], px, 1.0);
            }
        } else {
            for sx in 0..sw_u {
                let s = src_row + sx * 4;
                let d = dst_row + sx * 4;
                let px = [src_raw[s], src_raw[s + 1], src_raw[s + 2], src_raw[s + 3]];
                let cov = if sx < crx || sx + crx >= sw_u {
                    rounded_rect_coverage(sx as u32, sy as u32, sw, sh, rx, ry)
                } else {
                    1.0
                };
                blend_straight_over_straight(&mut out[d..d + 4], px, cov);
            }
        }
    }

    RgbaImage::from_raw(ow, oh, out)
        .ok_or_else(|| tr_util_appearance_error_frame_invalid(ui_lang()).to_string())
}

fn xml_escape(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    for ch in s.chars() {
        match ch {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"),
            '\'' => out.push_str("&apos;"),
            '\t' | '\n' | '\r' => out.push(ch),
            c if (c as u32) < 0x20 || c == '\u{FFFE}' || c == '\u{FFFF}' => out.push(' '),
            c => out.push(c),
        }
    }
    out
}

pub(super) fn watermark_fonts() -> Arc<usvg::fontdb::Database> {
    static FONTS: OnceLock<Arc<usvg::fontdb::Database>> = OnceLock::new();
    FONTS
        .get_or_init(|| {
            let mut db = usvg::fontdb::Database::new();
            db.load_system_fonts();
            db.set_sans_serif_family("Segoe UI");
            Arc::new(db)
        })
        .clone()
}

pub(super) fn apply_watermark(img: &mut RgbaImage, text: &str, opacity: f64, size: i32) -> Res<()> {
    let lang = ui_lang();
    if text.trim().is_empty() {
        return Err(tr_util_appearance_error_watermark_empty(lang).into());
    }
    let (iw, ih) = img.dimensions();
    check_size(iw, ih)?;
    let (dw, dh) = (f64::from(iw), f64::from(ih));
    let len = text.encode_utf16().count().max(1) as f64;
    let font = if size > 0 {
        f64::from(size)
    } else {
        (dh / 24.0).min(dw / (len * 0.7 + 3.0)).clamp(8.0, 64.0)
    };
    let h = dh.min((font * 1.7 + 6.0).ceil());
    let w = dw.min((font * (len * 0.71 + 1.0)).ceil());
    let x = (dw - w - font * 0.6).max(0.0);
    let y = (dh - h - font * 0.6).max(0.0);

    let x0 = x.floor().max(0.0) as u32;
    let y0 = y.floor().max(0.0) as u32;
    let x1 = (x + w).ceil().min(dw) as u32;
    let y1 = (y + h).ceil().min(dh) as u32;
    if x1 <= x0 || y1 <= y0 {
        return Ok(());
    }
    let bw = x1 - x0;
    let bh = y1 - y0;
    let dx = x - f64::from(x0);
    let dy = y - f64::from(y0);
    let rx = 6.0f64.min(w * 0.5);
    let ry = 6.0f64.min(h * 0.5);

    let lines: Vec<&str> = text.split('\n').map(|l| l.trim_end_matches('\r')).collect();
    let mut text_svg = String::new();
    if lines.len() <= 1 {
        let escaped = xml_escape(lines.first().copied().unwrap_or(""));
        let _ = write!(
            text_svg,
            "<text x=\"{:.2}\" y=\"{:.2}\" font-family=\"Segoe UI, Arial, sans-serif\" font-size=\"{:.2}\" font-weight=\"700\" fill=\"#FFFFFF\" dominant-baseline=\"central\" xml:space=\"preserve\">{}</text>",
            dx + 3.0,
            dy + h * 0.5,
            font,
            escaped
        );
    } else {
        let lh = font * 1.25;
        let total_h = lines.len() as f64 * lh;
        let top = dy + 3.0f64.max((h - total_h) * 0.5);
        let _ = write!(
            text_svg,
            "<text font-family=\"Segoe UI, Arial, sans-serif\" font-size=\"{:.2}\" font-weight=\"700\" fill=\"#FFFFFF\" xml:space=\"preserve\">",
            font
        );
        for (i, line) in lines.iter().enumerate() {
            let escaped = xml_escape(line);
            let _ = write!(
                text_svg,
                "<tspan x=\"{:.2}\" y=\"{:.2}\">{}</tspan>",
                dx + 3.0,
                top + (i as f64) * lh + font * 0.85,
                escaped
            );
        }
        text_svg.push_str("</text>");
    }

    let svg = format!(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"{bw}\" height=\"{bh}\" viewBox=\"0 0 {bw} {bh}\">\
         <defs><clipPath id=\"c\"><rect x=\"{dx:.2}\" y=\"{dy:.2}\" width=\"{w:.2}\" height=\"{h:.2}\"/></clipPath></defs>\
         <rect x=\"{dx:.2}\" y=\"{dy:.2}\" width=\"{w:.2}\" height=\"{h:.2}\" rx=\"{rx:.2}\" ry=\"{ry:.2}\" fill=\"#141821\"/>\
         <g clip-path=\"url(#c)\">{text_svg}</g>\
         </svg>"
    );

    let mut opts = usvg::Options::default();
    opts.image_href_resolver.resolve_string = Box::new(|_, _| None);
    opts.fontdb = watermark_fonts();
    let tree = usvg::Tree::from_str(&svg, &opts)
        .map_err(|e| tr_util_appearance_error_watermark_render(lang, &e.to_string()))?;
    let mut pix = tiny_skia::Pixmap::new(bw, bh)
        .ok_or_else(|| tr_util_appearance_error_watermark_bounds(lang).to_string())?;
    resvg::render(&tree, tiny_skia::Transform::identity(), &mut pix.as_mut());

    let op = opacity.clamp(0.0, 1.0);
    let src = pix.data();
    let iw_u = iw as usize;
    let bw_u = bw as usize;
    let dst: &mut [u8] = &mut *img;
    for py in 0..bh as usize {
        let dst_row = ((y0 as usize + py) * iw_u + x0 as usize) * 4;
        let src_row = py * bw_u * 4;
        for px in 0..bw_u {
            let s = src_row + px * 4;
            let sa = src[s + 3];
            if sa == 0 {
                continue;
            }
            let d = dst_row + px * 4;
            let sr_p = (f64::from(src[s]) / 255.0) * op;
            let sg_p = (f64::from(src[s + 1]) / 255.0) * op;
            let sb_p = (f64::from(src[s + 2]) / 255.0) * op;
            let eff_a = (f64::from(sa) / 255.0) * op;
            blend_premul_over_straight(&mut dst[d..d + 4], sr_p, sg_p, sb_p, eff_a);
        }
    }
    Ok(())
}

fn apply_recipe(img: &mut RgbaImage, steps: &[Value]) -> Res<()> {
    for step in steps {
        let name = step["Name"].as_str().unwrap_or("");
        let amount = json_i32(&step["Amount"], 0);
        match name {
            "Fit longest side" => {
                *img = fit_image(img, amount.clamp(1, MAX_RECIPE_EDGE) as u32)?;
            }
            "Rotate clockwise" => {
                *img = rotate_image(img, 90)?;
            }
            "Rotate counterclockwise" => {
                *img = rotate_image(img, -90)?;
            }
            "Flip horizontally" => {
                *img = flip_image(img, true)?;
            }
            "Flip vertically" => {
                *img = flip_image(img, false)?;
            }
            "White padding" => {
                let style = Backdrop {
                    mode: 2,
                    padding: amount.clamp(0, MAX_RECIPE_PAD),
                    radius: 0,
                    shadow: 0,
                    margin: 0,
                    angle: 35,
                    ratio: 0,
                    start: "#FFFFFF".into(),
                    end: "#6253C3".into(),
                    image_path: None,
                };
                *img = frame_image(img, &style)?;
            }
            "Round corners" => {
                let style = Backdrop {
                    mode: 1,
                    padding: 0,
                    radius: amount.clamp(0, MAX_RECIPE_PAD),
                    shadow: 0,
                    margin: 0,
                    angle: 35,
                    ratio: 0,
                    start: "#7FADFF".into(),
                    end: "#6253C3".into(),
                    image_path: None,
                };
                *img = frame_image(img, &style)?;
            }
            _ => filter(img, name, amount)?,
        }
    }
    Ok(())
}

pub(super) fn prepare(img: &mut RgbaImage, flow: &Value, prefs: &Value) -> Res<()> {
    if let Some(recipe_name) = flow["Recipe"].as_str().filter(|s| !s.is_empty()) {
        if let Some(preset) = prefs["Recipes"]
            .as_array()
            .into_iter()
            .flatten()
            .find(|r| r["Name"].as_str() == Some(recipe_name))
        {
            if let Some(steps) = preset["Steps"].as_array() {
                apply_recipe(img, steps)?;
            }
        }
    }

    if let Some(effect) = flow["Effect"].as_str() {
        if !effect.is_empty() && effect != "Original" {
            let strength = json_i32(&flow["Strength"], 20);
            filter(img, effect, strength)?;
        }
    }

    // Watermark sits on source-image coordinates before backdrop framing (matches Workflow.Prepare + Renderer.Render).
    if flow["ApplyWatermark"] == true {
        let text = flow["Watermark"].as_str().unwrap_or("");
        apply_watermark(img, text, 0.8, 0)?;
    }

    if flow["Beautify"] == true {
        let style = Backdrop::from_value(&flow["Frame"]);
        if style.mode != 0 {
            *img = frame_image(img, &style)?;
        }
    }

    Ok(())
}

struct Analysis {
    text: String,
    frequent: Vec<(u32, u32)>,
}

fn build_analysis_lang(img: &RgbaImage, lang: UiLang) -> Res<Analysis> {
    let (w, h) = img.dimensions();
    check_size(w, h)?;
    let thumb = fit_image(img, 1024)?;
    let raw = thumb.as_raw();
    let total = raw.len() / 4;
    if total == 0 {
        return Err(tr_util_appearance_analysis_empty(lang).into());
    }

    let mut bins = vec![0u32; 32 * 32 * 32];
    let mut transparent = 0u64;
    for px in raw.chunks_exact(4) {
        if px[3] < 255 {
            transparent += 1;
        }
        let idx = ((usize::from(px[0] >> 3)) << 10)
            | ((usize::from(px[1] >> 3)) << 5)
            | usize::from(px[2] >> 3);
        bins[idx] += 1;
    }

    let mut entries: Vec<(u32, u32)> = bins
        .iter()
        .enumerate()
        .filter_map(|(idx, &count)| {
            if count == 0 {
                return None;
            }
            let r = ((idx >> 10) & 31) << 3;
            let g = ((idx >> 5) & 31) << 3;
            let b = (idx & 31) << 3;
            let rgb = ((r as u32) << 16) | ((g as u32) << 8) | (b as u32);
            Some((rgb, count))
        })
        .collect();
    entries.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.cmp(&b.0)));
    entries.truncate(12);

    let avg = average_color(&thumb);
    let avg_hex = format!("#{:02X}{:02X}{:02X}", avg[0], avg[1], avg[2]);
    let trans_pct = (transparent as f64) * 100.0 / (total as f64);

    let mut out = String::new();
    let _ = writeln!(
        out,
        "{}",
        tr_util_appearance_analysis_dimensions(lang, &h.to_string(), &w.to_string())
    );
    let _ = writeln!(
        out,
        "{}",
        tr_util_appearance_analysis_summary(lang, &avg_hex, &format!("{trans_pct:.1}"))
    );
    let _ = writeln!(out, "\n{}", tr_util_appearance_analysis_frequent(lang));
    for &(rgb, count) in &entries {
        let r = ((rgb >> 16) & 0xFF) as u8;
        let g = ((rgb >> 8) & 0xFF) as u8;
        let b = (rgb & 0xFF) as u8;
        let c = [r, g, b, 255];
        let white = contrast_ratio(c, [255, 255, 255, 255]);
        let black = contrast_ratio(c, [0, 0, 0, 255]);
        let pct = f64::from(count) * 100.0 / (total as f64);
        let _ = writeln!(
            out,
            "{}",
            tr_util_appearance_analysis_entry(
                lang,
                &format!("{black:5.2}"),
                &format!("{rgb:06X}"),
                &format!("{pct:5.1}"),
                &format!("{white:5.2}"),
            )
        );
    }
    out.push('\n');
    out.push_str(tr_util_appearance_analysis_footnote(lang));

    Ok(Analysis {
        text: out,
        frequent: entries,
    })
}

fn render_palette_strip(frequent: &[(u32, u32)]) -> Option<RgbaImage> {
    if frequent.is_empty() {
        return None;
    }
    let n = frequent.len() as u32;
    let gap = 6u32;
    let chip = 34u32;
    let width = (n * chip + (n - 1) * gap).max(chip);
    let height = chip;
    let mut img = RgbaImage::new(width, height);
    let border = [0x38u8, 0x3E, 0x4B, 255];
    let raw: &mut [u8] = &mut *img;
    for (i, &(rgb, _)) in frequent.iter().enumerate() {
        let ox = i as u32 * (chip + gap);
        let fill = [
            ((rgb >> 16) & 0xFF) as u8,
            ((rgb >> 8) & 0xFF) as u8,
            (rgb & 0xFF) as u8,
            255,
        ];
        for y in 0..chip {
            for x in 0..chip {
                let outer = rounded_rect_coverage(x, y, chip, chip, 7.0, 7.0);
                if outer <= 0.0 {
                    continue;
                }
                let inner = if x >= 1 && x + 1 < chip && y >= 1 && y + 1 < chip {
                    rounded_rect_coverage(x - 1, y - 1, chip - 2, chip - 2, 6.0, 6.0)
                } else {
                    0.0
                };
                let idx = ((y * width + ox + x) * 4) as usize;
                blend_straight_over_straight(&mut raw[idx..idx + 4], border, outer);
                if inner > 0.0 {
                    blend_straight_over_straight(&mut raw[idx..idx + 4], fill, inner);
                }
            }
        }
    }
    Some(img)
}

pub(super) fn analyze(img: &RgbaImage) -> Res<()> {
    let lang = ui_lang();
    if img.width() == 0 || img.height() == 0 {
        return report(
            tr_util_appearance_analysis_title(lang),
            tr_util_appearance_analysis_empty(lang),
        );
    }
    let analysis = build_analysis_lang(img, lang)?;
    let strip = render_palette_strip(&analysis.frequent);
    let fields = strip
        .as_ref()
        .map(|s| {
            json!([{
                "kind": "image",
                "label": "",
                "value": s.height().to_string(),
                "min": s.width(),
                "max": s.height()
            }])
        })
        .unwrap_or_else(|| json!([]));
    dialog(
        json!({
            "title": tr_util_appearance_analysis_title(lang),
            "body": analysis.text,
            "fields": fields,
            "buttons": [tr_util_action_close(lang)],
            "width": 584,
            "height": 586
        }),
        strip.as_ref(),
    )?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn solid(w: u32, h: u32, px: [u8; 4]) -> RgbaImage {
        RgbaImage::from_raw(w, h, px.repeat((w * h) as usize)).unwrap()
    }

    #[test]
    fn color_formats_and_text_contrast_selection() {
        let single = solid(1, 1, [255, 128, 0, 128]);
        assert_eq!(color(&single, "HEX", false), "#FF8000");
        assert_eq!(color(&single, "HEXA", false), "#FF800080");
        assert_eq!(color(&single, "RGB", false), "rgb(255, 128, 0)");
        assert_eq!(color(&single, "RGBA", false), "rgba(255, 128, 0, 0.502)");
        assert_eq!(color(&single, "HSL", false), "hsl(30, 100%, 50%)");
        assert!(color(&single, "OKLCH", false).starts_with("oklch("));

        let black = solid(1, 1, [0, 0, 0, 255]);
        assert_eq!(color(&black, "OKLCH", false), "oklch(0.00% 0.0000 0.00)");
        assert_eq!(color(&black, "HSL", false), "hsl(0, 0%, 0%)");

        // White background with a single dark navy text pixel.
        let mut patch = solid(16, 16, [255, 255, 255, 255]);
        patch.put_pixel(7, 7, image::Rgba([20, 40, 80, 255]));
        assert_eq!(color(&patch, "HEX", true), "#142850");
        assert_eq!(color(&patch, "HEX", false), "#FEFEFE");
    }

    #[test]
    fn prepare_recipe_effect_watermark_and_frame_order() {
        let mut img = solid(120, 80, [40, 120, 200, 255]);
        let prefs = json!({
            "Recipes": [{
                "Name": "Polish",
                "Steps": [
                    {"Name": "Rotate clockwise", "Amount": 0},
                    {"Name": "White padding", "Amount": 10},
                    {"Name": "Round corners", "Amount": 8},
                    {"Name": "Fit longest side", "Amount": 100}
                ]
            }]
        });
        let flow = json!({
            "Recipe": "Polish",
            "Effect": "Original",
            "Strength": 20,
            "ApplyWatermark": true,
            "Watermark": "Picarina",
            "Beautify": true,
            "Frame": {
                "Mode": 2,
                "Padding": 20,
                "Margin": 5,
                "Radius": 12,
                "Shadow": 16,
                "Ratio": 0,
                "Start": "#112233"
            }
        });
        prepare(&mut img, &flow, &prefs).unwrap();
        // After rotate (80x120) -> pad 10 (100x140) -> fit 100 (71x100) -> frame pad+margin 25 (121x150).
        assert_eq!(img.dimensions(), (121, 150));
        // Outer margin pixel is transparent.
        assert_eq!(img.get_pixel(0, 0).0[3], 0);
        // Inside margin, solid backdrop color #112233.
        assert_eq!(img.get_pixel(6, 6).0, [0x11, 0x22, 0x33, 255]);
        // Blank watermark fails.
        let mut small = solid(40, 40, [255, 255, 255, 255]);
        let bad = json!({"ApplyWatermark": true, "Watermark": "   "});
        assert!(prepare(&mut small, &bad, &json!({})).is_err());
    }

    #[test]
    fn frame_bounds_ratios_and_limits() {
        let mut style = Backdrop {
            mode: 3,
            padding: 10,
            margin: 0,
            ratio: 2, // 16:9
            ..Backdrop::default()
        };
        let (ow, oh, tx, ty) = frame_bounds(100, 100, &style).unwrap();
        assert_eq!(oh, 120);
        assert_eq!(ow, 214);
        assert_eq!((tx, ty), (57, 10));

        style.mode = 0;
        assert_eq!(frame_bounds(100, 50, &style).unwrap(), (100, 50, 0, 0));

        let huge = Backdrop {
            mode: 2,
            padding: 6000,
            margin: 6000,
            ..Backdrop::default()
        };
        assert!(frame_bounds(60000, 60000, &huge).is_err());
    }

    #[test]
    fn analysis_quantizes_colors_and_counts_transparency() {
        let mut img = solid(10, 10, [240, 16, 8, 255]);
        for y in 0..5 {
            for x in 0..10 {
                img.put_pixel(x, y, image::Rgba([0, 0, 0, 128]));
            }
        }
        let analysis_en = build_analysis_lang(&img, UiLang::En).unwrap();
        assert!(analysis_en.text.contains("10 × 10 px"));
        assert!(analysis_en.text.contains("Transparent pixels   50.0%"));
        assert!(analysis_en.text.contains("#F01008"));
        assert!(analysis_en.text.contains("#000000"));
        assert!(analysis_en.text.contains("White "));
        assert!(analysis_en.text.contains("Black "));
        assert_eq!(analysis_en.frequent.len(), 2);

        let analysis_ru = build_analysis_lang(&img, UiLang::Ru).unwrap();
        assert!(analysis_ru.text.contains("10 × 10 пикс."));
        assert!(analysis_ru.text.contains("Прозрачные пиксели   50.0%"));
        assert!(analysis_ru.text.contains("Частые цвета"));
        assert!(analysis_ru.text.contains("Белый "));
        assert!(analysis_ru.text.contains("Чёрный "));
        assert!(analysis_ru.text.contains("#F01008"));

        // Color parsing errors respect locale while CSS names stay canonical.
        assert_eq!(parse_color_lang("coral", UiLang::Ru).unwrap(), [255, 127, 80, 255]);
        assert_eq!(
            parse_color_lang("", UiLang::Ru).unwrap_err(),
            "Значение цвета не может быть пустым."
        );
        assert_eq!(
            parse_color_lang("#12345", UiLang::Ru).unwrap_err(),
            "Недопустимый цвет «#12345»."
        );
        assert_eq!(
            parse_color_lang("nope", UiLang::En).unwrap_err(),
            "Unknown color 'nope'."
        );
        assert_eq!(
            parse_color_lang("nope", UiLang::Ru).unwrap_err(),
            "Неизвестный цвет «nope»."
        );

        let strip = render_palette_strip(&analysis_en.frequent).unwrap();
        assert_eq!(strip.dimensions(), (74, 34));
    }
}
