//! In-place effects on native straight-alpha RGBA pixels.
use std::collections::VecDeque;

// One sliding window per row or column. Truncate at the edges on each pass.
fn box_pass(src: &[u8], dst: &mut [u8], w: usize, h: usize, radius: usize, vertical: bool) {
    let (lines, count, stride, across) = if vertical {
        (w, h, w * 4, 4)
    } else {
        (h, w, 4, w * 4)
    };
    for line in 0..lines {
        let at = |i: usize| line * across + i * stride;
        let (mut left, mut right) = (0, 0);
        let mut sum = [0u32; 4];
        for x in 0..count {
            while right < count && right <= x + radius {
                for c in 0..4 {
                    sum[c] += src[at(right) + c] as u32;
                }
                right += 1;
            }
            if left + radius < x {
                for c in 0..4 {
                    sum[c] -= src[at(left) + c] as u32;
                }
                left += 1;
            }
            for c in 0..4 {
                dst[at(x) + c] = (sum[c] / (right - left) as u32) as u8;
            }
        }
    }
}

fn mosaic(p: &mut [u8], w: usize, h: usize, side: usize) {
    for y in (0..h).step_by(side) {
        for x in (0..w).step_by(side) {
            let end_x = (x + side).min(w);
            let end_y = (y + side).min(h);
            let n = ((end_x - x) * (end_y - y)) as u32;
            let mut sum = [0u32; 4];
            for row in y..end_y {
                for pixel in p[(row * w + x) * 4..(row * w + end_x) * 4].chunks_exact(4) {
                    for c in 0..4 {
                        sum[c] += pixel[c] as u32;
                    }
                }
            }
            let color = sum.map(|v| (v / n) as u8);
            for row in y..end_y {
                for pixel in p[(row * w + x) * 4..(row * w + end_x) * 4].chunks_exact_mut(4) {
                    pixel.copy_from_slice(&color);
                }
            }
        }
    }
}

// Only clear matching regions reachable from the image border.
fn clear_edge(p: &mut [u8], w: usize, h: usize, threshold: u8) {
    let corners =
        [0, w - 1, w * (h - 1), w * h - 1].map(|i| [p[i * 4], p[i * 4 + 1], p[i * 4 + 2]]);
    let mut seen = vec![false; w * h];
    let mut queue = VecDeque::new();
    let mut push = |i: usize, queue: &mut VecDeque<usize>| {
        if seen[i] {
            return;
        }
        seen[i] = true;
        if corners
            .iter()
            .any(|rgb| (0..3).all(|c| rgb[c].abs_diff(p[4 * i + c]) <= threshold))
        {
            p[4 * i + 3] = 0;
            queue.push_back(i);
        }
    };
    for x in 0..w {
        push(x, &mut queue);
        push((h - 1) * w + x, &mut queue);
    }
    for y in 0..h {
        push(y * w, &mut queue);
        push(y * w + w - 1, &mut queue);
    }
    while let Some(i) = queue.pop_front() {
        if i % w > 0 {
            push(i - 1, &mut queue);
        }
        if i % w < w - 1 {
            push(i + 1, &mut queue);
        }
        if i >= w {
            push(i - w, &mut queue);
        }
        if i + w < w * h {
            push(i + w, &mut queue);
        }
    }
    for px in p.chunks_exact_mut(4) {
        if px[3] == 0 {
            px.fill(0);
        }
    }
}

// Preserve the seeded .NET Framework noise pattern in saved projects.
fn noise() -> impl FnMut() -> f64 {
    let mut seed = [0i32; 55];
    let mut a = 161803398 - 149;
    seed[54] = a;
    let mut b = 1;
    let sub = |x: i32, y: i32| (x - y).rem_euclid(i32::MAX);
    for i in 1..55 {
        let j = (i * 21) % 55 - 1;
        seed[j] = b;
        (a, b) = (b, sub(a, b));
    }
    for _ in 0..4 {
        for i in 0..55 {
            seed[i] = sub(seed[i], seed[(i + 31) % 55]);
        }
    }
    let mut i = 0;
    move || {
        let sample = sub(seed[i], seed[(i + 21) % 55]);
        seed[i] = sample;
        i = (i + 1) % 55;
        sample as f64 * (1.0 / i32::MAX as f64)
    }
}

fn byte(x: f64) -> u8 {
    (x + 0.5) as u8
}

// Dispatch once per image so constant channel operations can be inlined.
fn map_rgb(p: &mut [u8], mut f: impl FnMut(f64, f64, f64, f64, usize) -> [f64; 3]) {
    for (i, pixel) in p.chunks_exact_mut(4).enumerate() {
        let [r, g, b] = [pixel[0] as f64, pixel[1] as f64, pixel[2] as f64];
        let l = 0.299 * r + 0.587 * g + 0.114 * b;
        let [r, g, b] = f(r, g, b, l, i);
        pixel[..3].copy_from_slice(&[byte(r), byte(g), byte(b)]);
    }
}

pub(crate) fn apply(p: &mut [u8], w: usize, h: usize, name: &str, amount: i32) -> bool {
    let amount = amount.clamp(-100, 100);
    let k = amount as f64 / 100.0;
    let radius = amount.unsigned_abs() as usize;
    match name {
        "Blur" => {
            let mut scratch = vec![0; p.len()];
            for _ in 0..2 {
                box_pass(p, &mut scratch, w, h, radius.max(1), false);
                box_pass(&scratch, p, w, h, radius.max(1), true);
            }
        }
        "Pixelate" => mosaic(p, w, h, radius.max(2)),
        "Remove edge color" => clear_edge(p, w, h, radius as u8),
        "Sharpen" | "Edge detection" | "Emboss" => {
            let src = p.to_vec();
            let stride = w * 4;
            for y in 1..h - 1 {
                for x in 1..w - 1 {
                    for c in 0..3 {
                        let i = (y * w + x) * 4 + c;
                        let edge = 4 * src[i] as i32
                            - src[i - 4] as i32
                            - src[i + 4] as i32
                            - src[i - stride] as i32
                            - src[i + stride] as i32;
                        p[i] = byte(match name {
                            "Emboss" => {
                                128.0 + src[i + stride + 4] as f64 - src[i - stride - 4] as f64
                            }
                            "Sharpen" => src[i] as f64 + edge as f64 * k,
                            _ => edge.abs() as f64,
                        });
                    }
                }
            }
        }
        _ => {
            let mut random = noise();
            let factor = (1.0 + k) / (1.01 - k);
            let exposure = (k * 3.0).exp2();
            let (sin, cos) = (std::f64::consts::PI * k).sin_cos();
            let step = (256 / radius.clamp(2, 64)) as f64;
            let mut gamma = [0.0; 256];
            if name == "Gamma" {
                for (i, g) in gamma.iter_mut().enumerate() {
                    *g = 255.0 * (i as f64 / 255.0).powf((-k).exp2());
                }
            }
            match name {
                "Grayscale" => map_rgb(p, |_, _, _, l, _| [l; 3]),
                "Invert" => map_rgb(p, |r, g, b, _, _| [255.0 - r, 255.0 - g, 255.0 - b]),
                "Sepia" => map_rgb(p, |r, g, b, _, _| {
                    [
                        0.393 * r + 0.769 * g + 0.189 * b,
                        0.349 * r + 0.686 * g + 0.168 * b,
                        0.272 * r + 0.534 * g + 0.131 * b,
                    ]
                }),
                "Brightness" => map_rgb(p, |r, g, b, _, _| [r, g, b].map(|v| v + 255.0 * k)),
                "Contrast" => map_rgb(p, |r, g, b, _, _| {
                    [r, g, b].map(|v| (v - 128.0) * factor + 128.0)
                }),
                "Saturation" => map_rgb(p, |r, g, b, l, _| [r, g, b].map(|v| v + (v - l) * k)),
                "Gamma" => map_rgb(p, |r, g, b, _, _| [r, g, b].map(|v| gamma[v as usize])),
                "Threshold" => map_rgb(p, |_, _, _, l, _| {
                    [if l >= 255.0 * k.abs() { 255.0 } else { 0.0 }; 3]
                }),
                "Warmth" => map_rgb(p, |r, g, b, _, _| [r + 100.0 * k, g, b - 100.0 * k]),
                "Exposure" => map_rgb(p, |r, g, b, _, _| [r, g, b].map(|v| v * exposure)),
                "Vibrance" => map_rgb(p, |r, g, b, l, _| {
                    let sat = k * (1.0 - (r.max(g).max(b) - r.min(g).min(b)) / 255.0);
                    [r, g, b].map(|v| v + (v - l) * sat)
                }),
                "Hue" => map_rgb(p, |r, _, b, l, _| {
                    let u = (b - l) * 0.565;
                    let v = (r - l) * 0.713;
                    let a = u * cos - v * sin;
                    let d = u * sin + v * cos;
                    [l + 1.403 * d, l - 0.344 * a - 0.714 * d, l + 1.77 * a]
                }),
                "Shadows" | "Highlights" => map_rgb(p, |r, g, b, l, _| {
                    let q = if name == "Shadows" {
                        1.0 - l / 255.0
                    } else {
                        l / 255.0
                    };
                    [r, g, b].map(|v| v + q * (q * k * 127.0))
                }),
                "Solarize" => map_rgb(p, |r, g, b, _, _| {
                    [r, g, b].map(|v| if v > 255.0 * k.abs() { 255.0 - v } else { v })
                }),
                "Duotone" => map_rgb(p, |_, _, _, l, _| {
                    [25.0 + l * 0.49, 24.0 + l * 0.70, 55.0 + l * 0.76]
                }),
                "Noise" => map_rgb(p, |r, g, b, _, _| {
                    let delta = (random() - 0.5) * amount as f64;
                    [r + delta, g + delta, b + delta]
                }),
                "Posterize" => map_rgb(p, |r, g, b, _, _| {
                    [r, g, b].map(|v| (v / step).round_ties_even() * step)
                }),
                "Opacity" => {
                    for pixel in p.chunks_exact_mut(4) {
                        pixel[3] = byte(pixel[3] as f64 * k.abs());
                    }
                }
                "Vignette" => map_rgb(p, |r, g, b, _, i| {
                    let x = ((i % w) as f64 + 0.5) / w as f64 - 0.5;
                    let y = ((i / w) as f64 + 0.5) / h as f64 - 0.5;
                    let v = 1.0 - 2.0 * k * (x * x + y * y);
                    [r * v, g * v, b * v]
                }),
                _ => return false,
            }
        }
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn rgba_luminance_and_alpha() {
        let mut data = [255, 0, 0, 119, 0, 0, 255, 240];
        assert!(apply(&mut data, 2, 1, "Grayscale", 100));
        assert_eq!(data, [76, 76, 76, 119, 29, 29, 29, 240]);
    }
    #[test]
    fn edge_fill_preserves_an_enclosed_island() {
        let mut data = vec![255; 5 * 5 * 4];
        for i in [6, 7, 8, 11, 13, 16, 17, 18] {
            data[i * 4] = 0;
        }
        assert!(apply(&mut data, 5, 5, "Remove edge color", 0));
        assert_eq!(&data[0..4], &[0; 4]);
        assert_eq!(&data[48..52], &[255; 4]);
    }
    #[test]
    fn one_pixel_and_partial_tiles() {
        let mut p = [1, 3, 5, 7, 3, 5, 7, 9, 5, 7, 9, 11];
        assert!(apply(&mut p, 3, 1, "Pixelate", 2));
        assert_eq!(p, [2, 4, 6, 8, 2, 4, 6, 8, 5, 7, 9, 11]);
        assert!(apply(&mut p[..4], 1, 1, "Blur", 100));
        assert_eq!(&p[..4], &[2, 4, 6, 8]);
    }
}
