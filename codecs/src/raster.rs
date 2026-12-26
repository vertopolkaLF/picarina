//! Straight 4-channel (RGBA or BGRA) pixel raster operations: Scale, Crop, Rotate, Flip.
//! Channel layout is preserved because alpha is always byte 3 and RGB/BGR channels are symmetric.

use image::{imageops::FilterType, RgbaImage};

use crate::rgba_len;

const MAX_SIDE: u32 = 65535;

fn checked_len(w: u32, h: u32) -> Option<usize> {
    if w == 0 || h == 0 || w > MAX_SIDE || h > MAX_SIDE {
        return None;
    }
    rgba_len(w, h)
}

/// Premultiply color channels [0..3] by alpha [3].
fn premultiply(src: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(src.len());
    for px in src.chunks_exact(4) {
        let a = u16::from(px[3]);
        if a == 255 {
            out.extend_from_slice(px);
        } else if a == 0 {
            out.extend_from_slice(&[0, 0, 0, 0]);
        } else {
            out.push(((u16::from(px[0]) * a + 127) / 255) as u8);
            out.push(((u16::from(px[1]) * a + 127) / 255) as u8);
            out.push(((u16::from(px[2]) * a + 127) / 255) as u8);
            out.push(px[3]);
        }
    }
    out
}

/// Unpremultiply color channels [0..3] back to straight alpha in place.
fn unpremultiply_in_place(pixels: &mut [u8]) {
    for px in pixels.chunks_exact_mut(4) {
        let a = u16::from(px[3]);
        if a == 0 {
            px[0] = 0;
            px[1] = 0;
            px[2] = 0;
        } else if a < 255 {
            for ch in &mut px[..3] {
                *ch = ((u16::from(*ch) * 255 + a / 2) / a).min(255) as u8;
            }
        }
    }
}

// Exactly half size is a frequent capture/export preset. Catmull-Rom at
// the half-pixel centers has eight constant taps. Filter a single row at a
// time instead of allocating the full intermediate floating-point image.
fn half_opaque(src: &[u8], width: usize, height: usize) -> Vec<u8> {
    const K: [f32; 8] = [-3., -9., 29., 111., 111., 29., -9., -3.];
    fn taps(i: usize, n: usize) -> (usize, &'static [f32], f32) {
        let center = i * 2;
        let start = center.saturating_sub(3);
        let weights = &K[3usize.saturating_sub(center)..(n - center + 3).min(8)];
        (start, weights, 1. / weights.iter().sum::<f32>())
    }
    let stride = width * 4;
    let mut out = vec![255; width * height];
    let rows = height / 2;
    let jobs = (width * height / 512_000).clamp(1, 4);
    let block = rows.div_ceil(jobs);
    let run = |base: usize, chunk: &mut [u8]| {
        let mut row = vec![0f32; stride];
        for (local, dst) in chunk.chunks_exact_mut(stride / 2).enumerate() {
            let y = base + local;
            let (start, weights, scale) = taps(y, height);
            row.fill(0.);
            for (line, &weight) in src[start * stride..].chunks_exact(stride).zip(weights) {
                let coeff = weight * scale;
                for (v, &p) in row.iter_mut().zip(line) {
                    *v += coeff * f32::from(p);
                }
            }
            for (x, px) in dst.chunks_exact_mut(4).enumerate() {
                let (left, weights, scale) = taps(x, width);
                let mut sums = [0f32; 4];
                for (sample, &weight) in row[left * 4..].chunks_exact(4).zip(weights) {
                    for c in 0..4 {
                        sums[c] += sample[c] * weight;
                    }
                }
                for c in 0..3 {
                    px[c] = (sums[c] * scale + 0.5) as u8;
                }
            }
        }
    };
    if jobs == 1 {
        run(0, &mut out)
    } else {
        std::thread::scope(|scope| {
            let mut chunks = out.chunks_mut(block * stride / 2);
            let first = chunks.next().unwrap();
            for (n, part) in chunks.enumerate() {
                scope.spawn(move || run((n + 1) * block, part));
            }
            run(0, first);
        });
    }
    out
}

pub(crate) fn scale(src: &[u8], src_w: u32, src_h: u32, dst_w: u32, dst_h: u32) -> Option<Vec<u8>> {
    if src.len() != checked_len(src_w, src_h)? {
        return None;
    }
    checked_len(dst_w, dst_h)?;
    if src_w == dst_w && src_h == dst_h {
        return Some(src.to_vec());
    }
    let has_alpha = src.chunks_exact(4).any(|p| p[3] != 255);
    if !has_alpha && src_w == 2 * dst_w && src_h == 2 * dst_h {
        return Some(half_opaque(src, src_w as usize, src_h as usize));
    }
    let mut result = if has_alpha {
        let premul = premultiply(src);
        let img = RgbaImage::from_raw(src_w, src_h, premul)?;
        let mut resized =
            image::imageops::resize(&img, dst_w, dst_h, FilterType::CatmullRom).into_raw();
        unpremultiply_in_place(&mut resized);
        resized
    } else {
        let img = image::ImageBuffer::<image::Rgba<u8>, _>::from_raw(src_w, src_h, src)?;
        let mut resized =
            image::imageops::resize(&img, dst_w, dst_h, FilterType::CatmullRom).into_raw();
        for px in resized.chunks_exact_mut(4) {
            px[3] = 255;
        }
        resized
    };
    debug_assert_eq!(result.len(), checked_len(dst_w, dst_h)?);
    if result.len() != checked_len(dst_w, dst_h)? {
        result.clear();
        return None;
    }
    Some(result)
}

pub(crate) fn crop(
    src: &[u8],
    src_w: u32,
    src_h: u32,
    x: u32,
    y: u32,
    w: u32,
    h: u32,
    dst: &mut [u8],
) -> Option<()> {
    if src.len() != checked_len(src_w, src_h)? || dst.len() != checked_len(w, h)? {
        return None;
    }
    if x.checked_add(w)? > src_w || y.checked_add(h)? > src_h {
        return None;
    }
    let src_stride = src_w as usize * 4;
    let dst_stride = w as usize * 4;
    let x_off = x as usize * 4;
    for row in 0..h as usize {
        let s = (y as usize + row) * src_stride + x_off;
        let d = row * dst_stride;
        dst[d..d + dst_stride].copy_from_slice(&src[s..s + dst_stride]);
    }
    Some(())
}

/// Rotate by a multiple of 90 degrees (positive = clockwise, matching screen coordinates).
pub(crate) fn rotate(
    src: &[u8],
    src_w: u32,
    src_h: u32,
    degrees: i32,
    dst: &mut [u8],
) -> Option<(u32, u32)> {
    let expected = checked_len(src_w, src_h)?;
    if src.len() != expected || dst.len() != expected {
        return None;
    }
    let norm = degrees.rem_euclid(360);
    let (w, h) = (src_w as usize, src_h as usize);
    match norm {
        0 => {
            dst.copy_from_slice(src);
            Some((src_w, src_h))
        }
        90 => {
            // (sx, sy) -> (dx = h - 1 - sy, dy = sx)
            for sy in 0..h {
                let dx = h - 1 - sy;
                let src_row = sy * w;
                for sx in 0..w {
                    let s = (src_row + sx) * 4;
                    let d = (sx * h + dx) * 4;
                    dst[d..d + 4].copy_from_slice(&src[s..s + 4]);
                }
            }
            Some((src_h, src_w))
        }
        180 => {
            let pixels = w * h;
            for i in 0..pixels {
                let s = i * 4;
                let d = (pixels - 1 - i) * 4;
                dst[d..d + 4].copy_from_slice(&src[s..s + 4]);
            }
            Some((src_w, src_h))
        }
        270 => {
            // (sx, sy) -> (dx = sy, dy = w - 1 - sx)
            for sy in 0..h {
                let src_row = sy * w;
                for sx in 0..w {
                    let s = (src_row + sx) * 4;
                    let d = ((w - 1 - sx) * h + sy) * 4;
                    dst[d..d + 4].copy_from_slice(&src[s..s + 4]);
                }
            }
            Some((src_h, src_w))
        }
        _ => None,
    }
}

pub(crate) fn flip(src: &[u8], w: u32, h: u32, horizontal: bool, dst: &mut [u8]) -> Option<()> {
    let expected = checked_len(w, h)?;
    if src.len() != expected || dst.len() != expected {
        return None;
    }
    let (wu, hu) = (w as usize, h as usize);
    let stride = wu * 4;
    if horizontal {
        for y in 0..hu {
            let row = y * stride;
            for x in 0..wu {
                let s = row + x * 4;
                let d = row + (wu - 1 - x) * 4;
                dst[d..d + 4].copy_from_slice(&src[s..s + 4]);
            }
        }
    } else {
        for y in 0..hu {
            let s = y * stride;
            let d = (hu - 1 - y) * stride;
            dst[d..d + stride].copy_from_slice(&src[s..s + stride]);
        }
    }
    Some(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn px(buf: &[u8], w: usize, x: usize, y: usize) -> [u8; 4] {
        let i = (y * w + x) * 4;
        [buf[i], buf[i + 1], buf[i + 2], buf[i + 3]]
    }

    #[test]
    fn half_matches_catmull_rom() {
        for (w, h) in [(2, 2), (4, 16), (8, 6), (350, 198)] {
            let src = RgbaImage::from_fn(w, h, |x, y| {
                image::Rgba([(x * 7 + y) as u8, (x * y) as u8, (x ^ y) as u8, 255])
            });
            let reference = image::imageops::resize(&src, w / 2, h / 2, FilterType::CatmullRom);
            let fast = scale(&src, w, h, w / 2, h / 2).unwrap();
            assert!(fast
                .iter()
                .zip(reference.as_raw())
                .all(|(a, b)| a.abs_diff(*b) <= 1));
        }
    }
    #[test]
    fn scale_preserves_solid_and_alpha_edges() {
        // Solid opaque coral (BGRA)
        let coral = [80u8, 127, 255, 255];
        let src = coral.repeat(48 * 32);
        let dst = scale(&src, 48, 32, 24, 16).unwrap();
        for chunk in dst.chunks_exact(4) {
            assert_eq!(chunk, coral);
        }

        // Semi-transparent edge next to transparent (0,0,0,0) must not produce dark halo.
        let mut edge = vec![0u8; 8 * 2 * 4];
        for y in 0..2 {
            for x in 0..4 {
                let i = (y * 8 + x) * 4;
                edge[i..i + 4].copy_from_slice(&[0, 0, 255, 255]); // opaque red in BGRA
            }
        }
        let scaled = scale(&edge, 8, 2, 4, 1).unwrap();
        // Opaque red side stays pure red; far transparent side stays [0,0,0,0];
        // any blended boundary pixel with alpha > 0 must keep pure red (no dark premul halo).
        assert_eq!(px(&scaled, 4, 0, 0), [0, 0, 255, 255]);
        assert_eq!(px(&scaled, 4, 3, 0), [0, 0, 0, 0]);
        for x in 0..4 {
            let p = px(&scaled, 4, x, 0);
            if p[3] > 0 {
                assert!(
                    p[2] >= 250 && p[0] == 0 && p[1] == 0,
                    "dark halo at x={x}: {p:?}"
                );
            }
        }
    }

    #[test]
    fn crop_extracts_exact_region_and_rejects_oob() {
        let mut src = Vec::with_capacity(4 * 3 * 4);
        for y in 0..3u8 {
            for x in 0..4u8 {
                src.extend_from_slice(&[x, y, x + y, 255]);
            }
        }
        let mut dst = vec![0u8; 2 * 2 * 4];
        assert!(crop(&src, 4, 3, 1, 1, 2, 2, &mut dst).is_some());
        assert_eq!(px(&dst, 2, 0, 0), [1, 1, 2, 255]);
        assert_eq!(px(&dst, 2, 1, 0), [2, 1, 3, 255]);
        assert_eq!(px(&dst, 2, 0, 1), [1, 2, 3, 255]);
        assert_eq!(px(&dst, 2, 1, 1), [2, 2, 4, 255]);

        // Out of bounds rejected
        assert!(crop(&src, 4, 3, 3, 1, 2, 2, &mut dst).is_none());
    }

    #[test]
    fn rotate_all_right_angles_and_negative() {
        // 3x2 grid:
        // [A, B, C]
        // [D, E, F]
        let a = [1, 0, 0, 255];
        let b = [2, 0, 0, 255];
        let c = [3, 0, 0, 255];
        let d = [4, 0, 0, 255];
        let e = [5, 0, 0, 255];
        let f = [6, 0, 0, 255];
        let src: Vec<u8> = [a, b, c, d, e, f].into_iter().flatten().collect();

        // 90 CW -> 2x3:
        // [D, A]
        // [E, B]
        // [F, C]
        let mut dst = vec![0u8; src.len()];
        assert_eq!(rotate(&src, 3, 2, 90, &mut dst), Some((2, 3)));
        assert_eq!(px(&dst, 2, 0, 0), d);
        assert_eq!(px(&dst, 2, 1, 0), a);
        assert_eq!(px(&dst, 2, 0, 1), e);
        assert_eq!(px(&dst, 2, 1, 1), b);
        assert_eq!(px(&dst, 2, 0, 2), f);
        assert_eq!(px(&dst, 2, 1, 2), c);

        // -90 (270 CW) -> 2x3:
        // [C, F]
        // [B, E]
        // [A, D]
        assert_eq!(rotate(&src, 3, 2, -90, &mut dst), Some((2, 3)));
        assert_eq!(px(&dst, 2, 0, 0), c);
        assert_eq!(px(&dst, 2, 1, 0), f);
        assert_eq!(px(&dst, 2, 0, 2), a);
        assert_eq!(px(&dst, 2, 1, 2), d);

        // 180 -> 3x2:
        // [F, E, D]
        // [C, B, A]
        assert_eq!(rotate(&src, 3, 2, 180, &mut dst), Some((3, 2)));
        assert_eq!(px(&dst, 3, 0, 0), f);
        assert_eq!(px(&dst, 3, 2, 1), a);

        // Non-90 rejected
        assert!(rotate(&src, 3, 2, 45, &mut dst).is_none());
    }

    #[test]
    fn flip_horizontal_and_vertical() {
        let a = [1, 0, 0, 255];
        let b = [2, 0, 0, 255];
        let c = [3, 0, 0, 255];
        let d = [4, 0, 0, 255];
        let src: Vec<u8> = [a, b, c, d].into_iter().flatten().collect();
        let mut dst = vec![0u8; src.len()];

        flip(&src, 2, 2, true, &mut dst).unwrap();
        assert_eq!(px(&dst, 2, 0, 0), b);
        assert_eq!(px(&dst, 2, 1, 0), a);
        assert_eq!(px(&dst, 2, 0, 1), d);
        assert_eq!(px(&dst, 2, 1, 1), c);

        flip(&src, 2, 2, false, &mut dst).unwrap();
        assert_eq!(px(&dst, 2, 0, 0), c);
        assert_eq!(px(&dst, 2, 1, 0), d);
        assert_eq!(px(&dst, 2, 0, 1), a);
        assert_eq!(px(&dst, 2, 1, 1), b);
    }
}
