#[path = "../../locales/localized.rs"]
pub mod localized;

pub fn ui_lang() -> localized::UiLang {
    match std::env::var("PICARINA_UI_LANGUAGE").as_deref() {
        Ok("ru") => localized::UiLang::Ru,
        _ => localized::UiLang::En,
    }
}

#[cfg(windows)]
mod tools;
mod filters;
mod qr;
mod raster;
mod shell;
mod svg;

#[cfg(windows)]
mod capture_config;
#[cfg(windows)]
mod ocr;
#[cfg(windows)]
mod wic;

use image::{
    codecs::{
        bmp::{BmpDecoder, BmpEncoder},
        gif::{GifDecoder, GifEncoder},
        ico::IcoDecoder,
        jpeg::{JpegDecoder, JpegEncoder},
        png::{PngDecoder, PngEncoder},
        tiff::TiffDecoder,
    },
    metadata::Orientation,
    DynamicImage, ExtendedColorType, ImageDecoder, ImageEncoder, RgbaImage,
};
use std::{cell::RefCell, io::Cursor};
use zune_core::{bit_depth::BitDepth, colorspace::ColorSpace, options::EncoderOptions};

pub(crate) const AUTO: u32 = 0;
pub(crate) const AVIF: u32 = 1;
pub(crate) const TIFF: u32 = 2;
pub(crate) const JXL: u32 = 3;
pub(crate) const WEBP: u32 = 4;
pub(crate) const SVG: u32 = 5;
pub(crate) const PNG: u32 = 6;
pub(crate) const JPEG: u32 = 7;
pub(crate) const BMP: u32 = 8;
pub(crate) const GIF: u32 = 9;
pub(crate) const ICO: u32 = 10;
pub(crate) const WIC: u32 = 11;

pub(crate) fn rgba_len(w: u32, h: u32) -> Option<usize> {
    let pixels = u64::from(w) * u64::from(h);
    (1..=64 * 1024 * 1024)
        .contains(&pixels)
        .then(|| pixels as usize * 4)
}

fn read_frame(mut decoder: impl ImageDecoder) -> Option<(u32, u32, Vec<u8>)> {
    let (w, h) = decoder.dimensions();
    rgba_len(w, h)?;
    decoder.set_limits(image::Limits::default()).ok()?;
    let orientation = decoder.orientation().ok()?;
    let mut frame = DynamicImage::from_decoder(decoder).ok()?;
    frame.apply_orientation(orientation);
    let (w, h) = (frame.width(), frame.height());
    rgba_len(w, h)?;
    Some((w, h, frame.into_rgba8().into_raw()))
}

/// Flatten straight RGBA8 pixels onto an opaque white (255, 255, 255) background into RGB8.
fn flatten_to_rgb(rgba: &[u8]) -> Vec<u8> {
    let mut rgb = Vec::with_capacity((rgba.len() / 4) * 3);
    for px in rgba.chunks_exact(4) {
        let a = u16::from(px[3]);
        if a == 255 {
            rgb.extend_from_slice(&px[..3]);
        } else if a == 0 {
            rgb.extend_from_slice(&[255, 255, 255]);
        } else {
            let inv = 255 - a;
            rgb.push(((u16::from(px[0]) * a + 255 * inv + 127) / 255) as u8);
            rgb.push(((u16::from(px[1]) * a + 255 * inv + 127) / 255) as u8);
            rgb.push(((u16::from(px[2]) * a + 255 * inv + 127) / 255) as u8);
        }
    }
    rgb
}

/// Scan a RIFF WebP container for an EXIF chunk and extract its EXIF orientation.
fn webp_orientation(bytes: &[u8]) -> Orientation {
    if bytes.len() < 12 || &bytes[0..4] != b"RIFF" || &bytes[8..12] != b"WEBP" {
        return Orientation::NoTransforms;
    }
    let mut pos = 12usize;
    while pos + 8 <= bytes.len() {
        let tag = &bytes[pos..pos + 4];
        let size = u32::from_le_bytes([
            bytes[pos + 4],
            bytes[pos + 5],
            bytes[pos + 6],
            bytes[pos + 7],
        ]) as usize;
        pos += 8;
        let Some(end) = pos.checked_add(size) else {
            break;
        };
        if end > bytes.len() {
            break;
        }
        if tag == b"EXIF" {
            let mut chunk = &bytes[pos..end];
            if let Some(stripped) = chunk.strip_prefix(b"Exif\0\0") {
                chunk = stripped;
            }
            if let Some(o) = Orientation::from_exif_chunk(chunk) {
                return o;
            }
        }
        pos = end + (size & 1);
    }
    Orientation::NoTransforms
}

fn is_tiff_magic(bytes: &[u8]) -> bool {
    bytes.len() >= 4
        && (bytes.starts_with(b"II\x2a\x00")
            || bytes.starts_with(b"MM\x00\x2a")
            || bytes.starts_with(b"II\x2b\x00")
            || bytes.starts_with(b"MM\x00\x2b"))
}

fn is_avif_ftyp(bytes: &[u8]) -> bool {
    if bytes.len() < 12 || &bytes[4..8] != b"ftyp" {
        return false;
    }
    let box_len = u32::from_be_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]) as usize;
    let end = box_len.min(bytes.len());
    if end < 12 {
        return false;
    }
    let major = &bytes[8..12];
    if major == b"avif" || major == b"avis" {
        return true;
    }
    // Check compatible brands after major_brand (4) + minor_version (4).
    let mut pos = 16usize;
    while pos + 4 <= end {
        let brand = &bytes[pos..pos + 4];
        if brand == b"avif" || brand == b"avis" {
            return true;
        }
        pos += 4;
    }
    false
}

fn looks_like_svg(bytes: &[u8]) -> bool {
    let head = bytes.get(..bytes.len().min(512)).unwrap_or(bytes);
    let Ok(text) = std::str::from_utf8(head) else {
        return false;
    };
    let trimmed = text.trim_start_matches('\u{feff}').trim_start();
    trimmed.starts_with("<svg")
        || (trimmed.starts_with("<?xml") && text.contains("<svg"))
        || (trimmed.starts_with("<!DOCTYPE svg"))
}

fn detect_format(bytes: &[u8]) -> Option<u32> {
    if bytes.starts_with(b"\x89PNG\r\n\x1a\n") {
        Some(PNG)
    } else if bytes.starts_with(b"\xff\xd8\xff") {
        Some(JPEG)
    } else if bytes.starts_with(b"GIF87a") || bytes.starts_with(b"GIF89a") {
        Some(GIF)
    } else if bytes.len() >= 14 && bytes.starts_with(b"BM") {
        Some(BMP)
    } else if bytes.len() >= 6
        && (bytes.starts_with(b"\x00\x00\x01\x00") || bytes.starts_with(b"\x00\x00\x02\x00"))
    {
        Some(ICO)
    } else if is_tiff_magic(bytes) {
        Some(TIFF)
    } else if bytes.len() >= 12 && &bytes[0..4] == b"RIFF" && &bytes[8..12] == b"WEBP" {
        Some(WEBP)
    } else if bytes.starts_with(b"\xff\x0a") || bytes.starts_with(b"\x00\x00\x00\x0cJXL \r\n\x87\n") {
        Some(JXL)
    } else if is_avif_ftyp(bytes) {
        Some(AVIF)
    } else if looks_like_svg(bytes) {
        Some(SVG)
    } else {
        None
    }
}

/// Decode ICO/CUR choosing the largest frame by pixel area (breaking ties by bpp),
/// supporting both PNG-compressed entries (even when directory bpp == 0) and BMP entries.
fn decode_ico(bytes: &[u8]) -> Option<(u32, u32, Vec<u8>)> {
    if bytes.len() >= 6
        && (bytes.starts_with(b"\x00\x00\x01\x00") || bytes.starts_with(b"\x00\x00\x02\x00"))
    {
        let count = u16::from_le_bytes([bytes[4], bytes[5]]) as usize;
        if count > 0 && bytes.len() >= 6 + count * 16 {
            let mut entries = Vec::with_capacity(count);
            for i in 0..count {
                let off = 6 + i * 16;
                let w = if bytes[off] == 0 { 256u32 } else { u32::from(bytes[off]) };
                let h = if bytes[off + 1] == 0 { 256u32 } else { u32::from(bytes[off + 1]) };
                let bpp = u16::from_le_bytes([bytes[off + 6], bytes[off + 7]]);
                let size = u32::from_le_bytes([
                    bytes[off + 8],
                    bytes[off + 9],
                    bytes[off + 10],
                    bytes[off + 11],
                ]) as usize;
                let data_off = u32::from_le_bytes([
                    bytes[off + 12],
                    bytes[off + 13],
                    bytes[off + 14],
                    bytes[off + 15],
                ]) as usize;
                if let Some(end) = data_off.checked_add(size) {
                    if end <= bytes.len() && size > 0 {
                        entries.push((w * h, bpp, off, data_off, size));
                    }
                }
            }
            entries.sort_by(|a, b| (b.0, b.1).cmp(&(a.0, a.1)));
            for (_, _, entry_off, data_off, size) in entries {
                let payload = &bytes[data_off..data_off + size];
                if payload.starts_with(b"\x89PNG\r\n\x1a\n") {
                    if let Some(decoded) = PngDecoder::new(Cursor::new(payload)).ok().and_then(read_frame) {
                        return Some(decoded);
                    }
                } else {
                    // Build a single-entry ICO wrapper so image's IcoDecoder decodes this exact BMP/AND frame.
                    let mut single = Vec::with_capacity(22 + size);
                    single.extend_from_slice(&bytes[0..4]);
                    single.extend_from_slice(&1u16.to_le_bytes());
                    single.extend_from_slice(&bytes[entry_off..entry_off + 12]);
                    single.extend_from_slice(&22u32.to_le_bytes());
                    single.extend_from_slice(payload);
                    if let Some(decoded) = IcoDecoder::new(Cursor::new(&single)).ok().and_then(read_frame) {
                        return Some(decoded);
                    }
                }
            }
        }
    }
    read_frame(IcoDecoder::new(Cursor::new(bytes)).ok()?)
}

fn encode_png(w: u32, h: u32, rgba: &[u8]) -> Option<Vec<u8>> {
    let mut out = Vec::new();
    // Flat UI captures compress particularly well with a real LZ window.
    // Sparse sampling avoids a second pass over the image. Photos keep the
    // faster adaptive encoder, where level 1 offers little size benefit.
    let samples = rgba.chunks_exact(64).step_by((rgba.len() / (64 * 1024)).max(1));
    let count = samples.len();
    let flat = count >= 32 && samples.filter(|s| s[4..] == s[..60]).count() * 2 > count;
    let encoder = if flat {
        use image::codecs::png::{CompressionType, FilterType};
        PngEncoder::new_with_quality(&mut out, CompressionType::Level(1), FilterType::NoFilter)
    } else {
        PngEncoder::new(&mut out)
    };
    encoder.write_image(rgba, w, h, ExtendedColorType::Rgba8)
        .ok()?;
    Some(out)
}

/// Encode a multi-resolution Windows ICO (16, 24, 32, 48, 64, 128, 256) with PNG frames.
fn encode_ico(w: u32, h: u32, rgba: &[u8]) -> Option<Vec<u8>> {
    const SIDES: [u32; 7] = [16, 24, 32, 48, 64, 128, 256];
    let mut frames = Vec::with_capacity(SIDES.len());
    for side in SIDES {
        let factor = f64::from(side) / f64::from(w.max(h));
        let sw = (f64::from(w) * factor).round().max(1.0) as u32;
        let sh = (f64::from(h) * factor).round().max(1.0) as u32;
        let scaled = raster::scale(rgba, w, h, sw, sh)?;
        let mut canvas = vec![0u8; (side * side * 4) as usize];
        let ox = ((side - sw) / 2) as usize;
        let oy = ((side - sh) / 2) as usize;
        let src_stride = sw as usize * 4;
        let dst_stride = side as usize * 4;
        for row in 0..sh as usize {
            let s = row * src_stride;
            let d = (oy + row) * dst_stride + ox * 4;
            canvas[d..d + src_stride].copy_from_slice(&scaled[s..s + src_stride]);
        }
        let png = encode_png(side, side, &canvas)?;
        frames.push((side, png));
    }

    let mut out = Vec::new();
    out.extend_from_slice(&0u16.to_le_bytes()); // reserved
    out.extend_from_slice(&1u16.to_le_bytes()); // type = icon
    out.extend_from_slice(&(frames.len() as u16).to_le_bytes());
    let mut offset = (6 + 16 * frames.len()) as u32;
    for (side, png) in &frames {
        let dim = *side as u8; // 256 wraps to 0 per ICO specification
        out.push(dim);
        out.push(dim);
        out.push(0); // color count
        out.push(0); // reserved
        out.extend_from_slice(&1u16.to_le_bytes()); // planes
        out.extend_from_slice(&32u16.to_le_bytes()); // bpp
        out.extend_from_slice(&(png.len() as u32).to_le_bytes());
        out.extend_from_slice(&offset.to_le_bytes());
        offset = offset.checked_add(png.len() as u32)?;
    }
    for (_, png) in frames {
        out.extend_from_slice(&png);
    }
    Some(out)
}

fn decode_wic_fallback(bytes: &[u8]) -> Option<(u32, u32, Vec<u8>)> {
    #[cfg(windows)]
    {
        wic::decode(bytes)
    }
    #[cfg(not(windows))]
    {
        let _ = bytes;
        None
    }
}

fn decode_format(format: u32, bytes: &[u8]) -> Option<(u32, u32, Vec<u8>)> {
    match format {
        AVIF => {
            let frame = libavif::decode(bytes).ok()?;
            let (w, h) = (frame.width(), frame.height());
            rgba_len(w, h)?;
            Some((w, h, libavif::RgbPixels::from(frame).to_vec()))
        }
        TIFF => {
            if let Some(img) = TiffDecoder::new(Cursor::new(bytes)).ok().and_then(read_frame) {
                Some(img)
            } else if is_tiff_magic(bytes) {
                decode_wic_fallback(bytes)
            } else {
                None
            }
        }
        JXL => read_frame(jxl_oxide::integration::JxlDecoder::new(bytes).ok()?),
        WEBP => {
            let frame = webp::Decoder::new(bytes).decode()?;
            let (w, h) = (frame.width(), frame.height());
            rgba_len(w, h)?;
            let rgba = if frame.is_alpha() {
                frame.to_vec()
            } else {
                frame
                    .chunks_exact(3)
                    .flat_map(|p| [p[0], p[1], p[2], 255])
                    .collect()
            };
            let orientation = webp_orientation(bytes);
            if orientation != Orientation::NoTransforms {
                let img = RgbaImage::from_raw(w, h, rgba)?;
                let mut dyn_img = DynamicImage::ImageRgba8(img);
                dyn_img.apply_orientation(orientation);
                let (ow, oh) = (dyn_img.width(), dyn_img.height());
                rgba_len(ow, oh)?;
                Some((ow, oh, dyn_img.into_rgba8().into_raw()))
            } else {
                Some((w, h, rgba))
            }
        }
        SVG => svg::decode(bytes),
        PNG => read_frame(PngDecoder::new(Cursor::new(bytes)).ok()?),
        JPEG => read_frame(JpegDecoder::new(Cursor::new(bytes)).ok()?),
        BMP => read_frame(BmpDecoder::new(Cursor::new(bytes)).ok()?),
        GIF => read_frame(GifDecoder::new(Cursor::new(bytes)).ok()?),
        ICO => decode_ico(bytes),
        WIC => decode_wic_fallback(bytes),
        _ => None,
    }
}

fn decode(format: u32, bytes: &[u8]) -> Option<(u32, u32, Vec<u8>)> {
    if bytes.is_empty() {
        return None;
    }
    if format == AUTO {
        if let Some(detected) = detect_format(bytes) {
            if let Some(decoded) = decode_format(detected, bytes) {
                return Some(decoded);
            }
        }
        return decode_wic_fallback(bytes);
    }
    decode_format(format, bytes)
}

fn encode(format: u32, w: u32, h: u32, quality: u32, rgba: &[u8]) -> Option<Vec<u8>> {
    if rgba.len() != rgba_len(w, h)? {
        return None;
    }
    let mut out = Vec::new();
    match format {
        AVIF => {
            let pixels = libavif::RgbPixels::new(w, h, rgba).ok()?;
            let frame = pixels.to_image(libavif::YuvFormat::Yuv444);
            let mut encoder = libavif::Encoder::new();
            encoder
                .set_quality(quality.clamp(1, 100) as u8)
                .set_alpha_quality(100)
                .set_speed(7)
                .set_max_threads(4);
            out = encoder.encode(&frame).ok()?.to_vec();
        }
        WEBP => {
            out = webp::Encoder::from_rgba(rgba, w, h)
                .encode_simple(false, quality.clamp(1, 100) as f32)
                .ok()?
                .to_vec();
        }
        TIFF => {
            use tiff::encoder::{colortype::RGB8, Compression, TiffEncoder};
            let mut encoder = TiffEncoder::new(Cursor::new(&mut out))
                .ok()?
                .with_compression(Compression::Deflate(Default::default()));
            let mut frame = encoder.new_image::<RGB8>(w, h).ok()?;
            frame
                .extra_samples(&[tiff::tags::ExtraSamples::UnassociatedAlpha])
                .ok()?;
            frame.write_data(rgba).ok()?;
        }
        JXL => {
            let opts =
                EncoderOptions::new(w as usize, h as usize, ColorSpace::RGBA, BitDepth::Eight)
                    .set_num_threads(4);
            zune_jpegxl::JxlSimpleEncoder::new(rgba, opts)
                .encode(&mut out)
                .ok()?;
        }
        PNG => {
            out = encode_png(w, h, rgba)?;
        }
        JPEG => {
            let rgb = flatten_to_rgb(rgba);
            JpegEncoder::new_with_quality(&mut out, quality.clamp(1, 100) as u8)
                .encode(&rgb, w, h, ExtendedColorType::Rgb8)
                .ok()?;
        }
        BMP => {
            let rgb = flatten_to_rgb(rgba);
            BmpEncoder::new(&mut out)
                .encode(&rgb, w, h, ExtendedColorType::Rgb8)
                .ok()?;
        }
        GIF => {
            let mut encoder = GifEncoder::new_with_speed(&mut out, 10);
            encoder
                .encode(rgba, w, h, ExtendedColorType::Rgba8)
                .ok()?;
            drop(encoder);
        }
        ICO => {
            out = encode_ico(w, h, rgba)?;
        }
        _ => return None,
    }
    Some(out)
}

// The Blood caller allocates its own vector between these synchronous calls.
// Keep the result local to the calling thread so preview and export can overlap.
thread_local! { static RESULT: RefCell<Vec<u8>> = const { RefCell::new(Vec::new()) }; }

/// # Safety
/// input and dims point to disjoint buffers of len bytes and two u32s respectively.
#[no_mangle]
pub unsafe extern "C" fn pp_convert(
    format: u32,
    quality: u32,
    input: *const u8,
    len: usize,
    dims: *mut u32,
) -> usize {
    if input.is_null() || len == 0 || dims.is_null() {
        return 0;
    }
    std::panic::catch_unwind(|| {
        let bytes = std::slice::from_raw_parts(input, len);
        let size = std::slice::from_raw_parts_mut(dims, 2);
        RESULT.take();
        let result = if size == [0, 0] {
            let (w, h, pixels) = decode(format, bytes)?;
            size.copy_from_slice(&[w, h]);
            pixels
        } else {
            encode(format, size[0], size[1], quality, bytes)?
        };
        let len = result.len();
        RESULT.replace(result);
        Some(len)
    })
    .ok()
    .flatten()
    .unwrap_or(0)
}

/// # Safety
/// dst must be writable for len bytes.
#[no_mangle]
pub unsafe extern "C" fn pp_take(dst: *mut u8, len: usize) -> i32 {
    if dst.is_null() {
        RESULT.take();
        return 0;
    }
    let result = RESULT.take();
    if result.len() != len || len == 0 {
        return 0;
    }
    std::ptr::copy_nonoverlapping(result.as_ptr(), dst, len);
    1
}

#[cfg(test)]
mod tests {
    use super::*;

    fn inject_jpeg_exif_orientation(jpeg: &[u8], orientation: u16) -> Vec<u8> {
        assert_eq!(&jpeg[..2], b"\xff\xd8");
        // Little-endian TIFF header with a single IFD0 tag 0x0112 (Orientation, SHORT, count=1).
        let mut exif = Vec::new();
        exif.extend_from_slice(b"Exif\0\0");
        exif.extend_from_slice(b"II"); // little-endian
        exif.extend_from_slice(&42u16.to_le_bytes());
        exif.extend_from_slice(&8u32.to_le_bytes()); // IFD0 offset
        exif.extend_from_slice(&1u16.to_le_bytes()); // 1 entry
        exif.extend_from_slice(&0x0112u16.to_le_bytes()); // tag Orientation
        exif.extend_from_slice(&3u16.to_le_bytes()); // type SHORT
        exif.extend_from_slice(&1u32.to_le_bytes()); // count 1
        exif.extend_from_slice(&orientation.to_le_bytes());
        exif.extend_from_slice(&0u16.to_le_bytes()); // padding
        exif.extend_from_slice(&0u32.to_le_bytes()); // next IFD = 0

        let mut out = Vec::with_capacity(jpeg.len() + exif.len() + 4);
        out.extend_from_slice(&jpeg[..2]);
        out.extend_from_slice(&[0xff, 0xe1]);
        out.extend_from_slice(&((exif.len() + 2) as u16).to_be_bytes());
        out.extend_from_slice(&exif);
        out.extend_from_slice(&jpeg[2..]);
        out
    }

    #[test]
    fn round_trip_rgba() {
        for (w, h) in [(1, 1), (4, 4), (321, 67)] {
            let rgba: Vec<_> = (0..w * h)
                .flat_map(|i| [170, 45, 89, (i * 53) as u8])
                .collect();
            for format in [AVIF, TIFF, JXL, PNG] {
                if format == JXL && w == 1 {
                    assert!(encode(format, w, h, 91, &rgba).is_none());
                    continue;
                }
                let file = encode(format, w, h, 91, &rgba).unwrap();
                let (width, height, decoded) = decode(format, &file).unwrap();
                assert_eq!((width, height), (w, h));
                assert_eq!(decoded.len(), rgba.len());
                for (a, b) in decoded.chunks_exact(4).zip(rgba.chunks_exact(4)) {
                    assert_eq!(a[3], b[3]);
                    if format != AVIF {
                        assert_eq!(a, b);
                    }
                }
            }
        }
    }

    #[test]
    fn png_jpeg_bmp_gif_ico_codecs_and_alpha() {
        // 16x8 image: left half semi-transparent red, right half transparent.
        let (w, h) = (16u32, 8u32);
        let mut rgba = vec![0u8; (w * h * 4) as usize];
        for y in 0..h {
            for x in 0..w / 2 {
                let i = ((y * w + x) * 4) as usize;
                rgba[i..i + 4].copy_from_slice(&[200, 40, 20, 128]);
            }
        }

        // PNG preserves exact straight RGBA.
        let png = encode(PNG, w, h, 90, &rgba).unwrap();
        let (pw, ph, pdec) = decode(AUTO, &png).unwrap();
        assert_eq!((pw, ph), (w, h));
        assert_eq!(pdec, rgba);

        // BMP flattens onto white and starts with 14-byte file header + 40-byte DIB header (CF_DIB).
        let bmp = encode(BMP, w, h, 90, &rgba).unwrap();
        assert_eq!(&bmp[..2], b"BM");
        assert_eq!(u32::from_le_bytes(bmp[14..18].try_into().unwrap()), 40);
        assert_eq!(i32::from_le_bytes(bmp[18..22].try_into().unwrap()), w as i32);
        assert_eq!(i32::from_le_bytes(bmp[22..26].try_into().unwrap()), h as i32);
        let (bw, bh, bdec) = decode(AUTO, &bmp).unwrap();
        assert_eq!((bw, bh), (w, h));
        // Transparent right half flattened onto white
        let right = ((0 * w + w - 1) * 4) as usize;
        assert_eq!(&bdec[right..right + 4], &[255, 255, 255, 255]);
        // Semi-transparent left half blended onto white: (200*128 + 255*127 + 127)/255 = 227
        assert_eq!(&bdec[0..4], &[227, 147, 137, 255]);

        // JPEG respects quality and flattens onto white.
        let mut gradient = Vec::with_capacity(64 * 64 * 4);
        for y in 0..64u8 {
            for x in 0..64u8 {
                gradient.extend_from_slice(&[x.wrapping_mul(4), y.wrapping_mul(4), (x ^ y).wrapping_mul(4), 255]);
            }
        }
        let jpg_low = encode(JPEG, 64, 64, 20, &gradient).unwrap();
        let jpg_high = encode(JPEG, 64, 64, 96, &gradient).unwrap();
        assert!(jpg_low.len() < jpg_high.len());
        let (jw, jh, _) = decode(AUTO, &jpg_high).unwrap();
        assert_eq!((jw, jh), (64, 64));

        // GIF preserves transparency and dimensions.
        let gif = encode(GIF, w, h, 90, &rgba).unwrap();
        let (gw, gh, gdec) = decode(AUTO, &gif).unwrap();
        assert_eq!((gw, gh), (w, h));
        assert_eq!(gdec[right + 3], 0);
        assert_eq!(gdec[3], 255);

        // ICO encodes multi-size frames and decodes the largest (256x256).
        let ico = encode(ICO, w, h, 90, &rgba).unwrap();
        assert_eq!(&ico[..6], &[0, 0, 1, 0, 7, 0]);
        let (iw, ih, idec) = decode(AUTO, &ico).unwrap();
        assert_eq!((iw, ih), (256, 256));
        // Top padding row of letterboxed 16x8 in 256x256 stays transparent.
        assert_eq!(idec[3], 0);
        // Center-left pixel has alpha.
        let mid_left = ((128 * 256 + 64) * 4) as usize;
        assert!(idec[mid_left + 3] > 100);
    }

    #[test]
    fn jpeg_exif_orientation_all_rotations() {
        // 16x8 image: top-left quadrant red, rest blue.
        let (w, h) = (16u32, 8u32);
        let mut rgba = vec![0u8; (w * h * 4) as usize];
        for y in 0..h {
            for x in 0..w {
                let i = ((y * w + x) * 4) as usize;
                if x < w / 2 && y < h / 2 {
                    rgba[i..i + 4].copy_from_slice(&[240, 20, 20, 255]);
                } else {
                    rgba[i..i + 4].copy_from_slice(&[20, 20, 240, 255]);
                }
            }
        }
        let base_jpg = encode(JPEG, w, h, 98, &rgba).unwrap();

        let is_red = |px: &[u8]| px[0] > 180 && px[2] < 80;
        fn sample(buf: &[u8], bw: u32, x: u32, y: u32) -> &[u8] {
            let i = ((y * bw + x) * 4) as usize;
            &buf[i..i + 4]
        }

        // Orientation 6 = Rotate 90 CW -> 8x16, red moves to top-right.
        let rot90 = inject_jpeg_exif_orientation(&base_jpg, 6);
        let (dw, dh, dec) = decode(JPEG, &rot90).unwrap();
        assert_eq!((dw, dh), (8, 16));
        assert!(is_red(sample(&dec, dw, 6, 2)));
        assert!(!is_red(sample(&dec, dw, 1, 2)));

        // Orientation 8 = Rotate 270 CW (-90) -> 8x16, red moves to bottom-left.
        let rot270 = inject_jpeg_exif_orientation(&base_jpg, 8);
        let (dw, dh, dec) = decode(AUTO, &rot270).unwrap();
        assert_eq!((dw, dh), (8, 16));
        assert!(is_red(sample(&dec, dw, 1, 13)));
        assert!(!is_red(sample(&dec, dw, 6, 2)));

        // Orientation 3 = Rotate 180 -> 16x8, red moves to bottom-right.
        let rot180 = inject_jpeg_exif_orientation(&base_jpg, 3);
        let (dw, dh, dec) = decode(JPEG, &rot180).unwrap();
        assert_eq!((dw, dh), (16, 8));
        assert!(is_red(sample(&dec, dw, 13, 6)));
        assert!(!is_red(sample(&dec, dw, 2, 1)));

        // Orientation 2 = Flip horizontal -> 16x8, red moves to top-right.
        let fliph = inject_jpeg_exif_orientation(&base_jpg, 2);
        let (dw, dh, dec) = decode(JPEG, &fliph).unwrap();
        assert_eq!((dw, dh), (16, 8));
        assert!(is_red(sample(&dec, dw, 13, 1)));
        assert!(!is_red(sample(&dec, dw, 2, 1)));
    }

    #[test]
    fn ffi_convert_and_take_round_trip() {
        let rgba = [10u8, 20, 30, 255, 40, 50, 60, 128, 70, 80, 90, 64, 100, 110, 120, 0];
        let mut dims = [2u32, 2u32];
        let n = unsafe { pp_convert(PNG, 90, rgba.as_ptr(), rgba.len(), dims.as_mut_ptr()) };
        assert!(n > 0);
        let mut encoded = vec![0u8; n];
        assert_eq!(unsafe { pp_take(encoded.as_mut_ptr(), n) }, 1);

        let mut dec_dims = [0u32, 0u32];
        let m = unsafe { pp_convert(AUTO, 0, encoded.as_ptr(), encoded.len(), dec_dims.as_mut_ptr()) };
        assert_eq!(m, rgba.len());
        assert_eq!(dec_dims, [2, 2]);
        let mut decoded = vec![0u8; m];
        assert_eq!(unsafe { pp_take(decoded.as_mut_ptr(), m) }, 1);
        assert_eq!(decoded, rgba);

        // Null pointers return 0 safely.
        assert_eq!(unsafe { pp_convert(PNG, 90, std::ptr::null(), 4, dims.as_mut_ptr()) }, 0);
        assert_eq!(unsafe { pp_take(std::ptr::null_mut(), 4) }, 0);
    }

    #[test]
    fn rejects_invalid_buffers() {
        for format in [AUTO, AVIF, TIFF, JXL, WEBP, PNG, JPEG, BMP, GIF, ICO] {
            assert!(decode(format, b"truncated").is_none());
            assert!(encode(format, 2, 2, 90, &[0; 15]).is_none());
            assert!(encode(format, u32::MAX, u32::MAX, 90, &[0; 4]).is_none());
        }
    }
}
