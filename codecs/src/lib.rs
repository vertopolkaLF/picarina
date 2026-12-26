mod qr;
mod shell;
mod svg;
use image::{DynamicImage, ImageDecoder};
use std::{cell::RefCell, io::Cursor};
use zune_core::{bit_depth::BitDepth, colorspace::ColorSpace, options::EncoderOptions};

#[cfg(windows)]
mod ocr;
#[cfg(windows)]
mod capture_config;

const AVIF: u32 = 1;
const TIFF: u32 = 2;
const JXL: u32 = 3;
const WEBP: u32 = 4;
const SVG: u32 = 5;

fn rgba_len(w: u32, h: u32) -> Option<usize> {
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
    Some((w, h, frame.into_rgba8().into_raw()))
}

fn decode(format: u32, bytes: &[u8]) -> Option<(u32, u32, Vec<u8>)> {
    match format {
        AVIF => {
            let frame = libavif::decode(bytes).ok()?;
            let (w, h) = (frame.width(), frame.height());
            rgba_len(w, h)?;
            Some((w, h, libavif::RgbPixels::from(frame).to_vec()))
        }
        TIFF => read_frame(image::codecs::tiff::TiffDecoder::new(Cursor::new(bytes)).ok()?),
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
            Some((w, h, rgba))
        }
        SVG => svg::decode(bytes),
        _ => None,
    }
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

    #[test]
    fn round_trip_rgba() {
        for (w, h) in [(1, 1), (4, 4), (321, 67)] {
            let rgba: Vec<_> = (0..w * h)
                .flat_map(|i| [170, 45, 89, (i * 53) as u8])
                .collect();
            for format in [AVIF, TIFF, JXL] {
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
    fn rejects_invalid_buffers() {
        for format in [AVIF, TIFF, JXL] {
            assert!(decode(format, b"truncated").is_none());
            assert!(encode(format, 2, 2, 90, &[0; 15]).is_none());
            assert!(encode(format, u32::MAX, u32::MAX, 90, &[0; 4]).is_none());
        }
    }
}
