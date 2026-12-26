//! Win32 WIC fallback decoder (HEIC/HEIF/JXR/RAW and any OS-installed WIC codec).
//! Selects the largest frame, converts to straight RGBA8, and applies EXIF orientation.

use image::{metadata::Orientation, DynamicImage, RgbaImage};
use windows::{
    core::{w, PCWSTR},
    Win32::{
        Foundation::{RPC_E_CHANGED_MODE, S_FALSE, S_OK},
        Graphics::Imaging::{
            CLSID_WICImagingFactory, GUID_WICPixelFormat32bppRGBA, IWICBitmapFrameDecode,
            IWICImagingFactory, WICBitmapDitherTypeNone, WICBitmapPaletteTypeCustom,
            WICDecodeMetadataCacheOnDemand,
        },
        System::Com::{
            CoCreateInstance, CoInitializeEx, CoUninitialize,
            StructuredStorage::{PropVariantClear, PropVariantToUInt16, PROPVARIANT},
            CLSCTX_INPROC_SERVER, COINIT_MULTITHREADED,
        },
    },
};

struct ComGuard(bool);

impl ComGuard {
    fn enter() -> Option<Self> {
        let hr = unsafe { CoInitializeEx(None, COINIT_MULTITHREADED) };
        if hr == S_OK || hr == S_FALSE {
            Some(Self(true))
        } else if hr == RPC_E_CHANGED_MODE {
            // COM is already initialized on this thread (e.g. STA); reuse it.
            Some(Self(false))
        } else {
            None
        }
    }
}

impl Drop for ComGuard {
    fn drop(&mut self) {
        if self.0 {
            unsafe { CoUninitialize() };
        }
    }
}

fn read_orientation(frame: &IWICBitmapFrameDecode) -> Orientation {
    let Ok(reader) = (unsafe { frame.GetMetadataQueryReader() }) else {
        return Orientation::NoTransforms;
    };
    const QUERIES: [PCWSTR; 3] = [
        w!("System.Photo.Orientation"),
        w!("/app1/ifd/{ushort=274}"),
        w!("/ifd/{ushort=274}"),
    ];
    for query in QUERIES {
        let mut value = PROPVARIANT::default();
        if unsafe { reader.GetMetadataByName(query, &mut value) }.is_ok() {
            let tag = unsafe { PropVariantToUInt16(&value) }.ok();
            let _ = unsafe { PropVariantClear(&mut value) };
            if let Some(tag) = tag {
                if let Some(orientation) = Orientation::from_exif(tag.min(255) as u8) {
                    return orientation;
                }
            }
        }
    }
    Orientation::NoTransforms
}

pub(crate) fn decode(bytes: &[u8]) -> Option<(u32, u32, Vec<u8>)> {
    if bytes.is_empty() || bytes.len() > u32::MAX as usize {
        return None;
    }
    let _com = ComGuard::enter()?;
    unsafe {
        let factory: IWICImagingFactory =
            CoCreateInstance(&CLSID_WICImagingFactory, None, CLSCTX_INPROC_SERVER).ok()?;
        let stream = factory.CreateStream().ok()?;
        stream.InitializeFromMemory(bytes).ok()?;
        let decoder = factory
            .CreateDecoderFromStream(&stream, std::ptr::null(), WICDecodeMetadataCacheOnDemand)
            .ok()?;
        let count = decoder.GetFrameCount().ok()?;
        if count == 0 {
            return None;
        }
        let mut best_frame: Option<IWICBitmapFrameDecode> = None;
        let mut best_area = 0u64;
        let mut best_dims = (0u32, 0u32);
        for idx in 0..count {
            let Ok(frame) = decoder.GetFrame(idx) else {
                continue;
            };
            let (mut fw, mut fh) = (0u32, 0u32);
            if frame.GetSize(&mut fw, &mut fh).is_err() {
                continue;
            }
            let area = u64::from(fw) * u64::from(fh);
            if area > best_area {
                best_area = area;
                best_dims = (fw, fh);
                best_frame = Some(frame);
            }
        }
        let frame = best_frame?;
        let (w, h) = best_dims;
        let byte_len = crate::rgba_len(w, h)?;
        let orientation = read_orientation(&frame);
        let converter = factory.CreateFormatConverter().ok()?;
        converter
            .Initialize(
                &frame,
                &GUID_WICPixelFormat32bppRGBA,
                WICBitmapDitherTypeNone,
                None,
                0.0,
                WICBitmapPaletteTypeCustom,
            )
            .ok()?;
        let mut pixels = vec![0u8; byte_len];
        let stride = w.checked_mul(4)?;
        converter
            .CopyPixels(std::ptr::null(), stride, &mut pixels)
            .ok()?;
        if orientation != Orientation::NoTransforms {
            let img = RgbaImage::from_raw(w, h, pixels)?;
            let mut dyn_img = DynamicImage::ImageRgba8(img);
            dyn_img.apply_orientation(orientation);
            let (ow, oh) = (dyn_img.width(), dyn_img.height());
            crate::rgba_len(ow, oh)?;
            Some((ow, oh, dyn_img.into_rgba8().into_raw()))
        } else {
            Some((w, h, pixels))
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wic_decodes_png_and_rejects_garbage() {
        let rgba = [10u8, 20, 30, 128, 200, 150, 50, 255, 0, 0, 0, 0, 255, 255, 255, 255];
        let png = crate::encode(crate::PNG, 2, 2, 90, &rgba).unwrap();
        let (w, h, decoded) = decode(&png).unwrap();
        assert_eq!((w, h), (2, 2));
        assert_eq!(decoded, rgba);
        assert!(decode(b"not an image").is_none());
        assert!(decode(b"").is_none());
    }

    #[test]
    fn wic_applies_exif_orientation() {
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
        let jpg = crate::encode(crate::JPEG, w, h, 98, &rgba).unwrap();
        // Inject APP1 EXIF Orientation = 6 (90 CW).
        let mut exif = Vec::new();
        exif.extend_from_slice(b"Exif\0\0II");
        exif.extend_from_slice(&42u16.to_le_bytes());
        exif.extend_from_slice(&8u32.to_le_bytes());
        exif.extend_from_slice(&1u16.to_le_bytes());
        exif.extend_from_slice(&0x0112u16.to_le_bytes());
        exif.extend_from_slice(&3u16.to_le_bytes());
        exif.extend_from_slice(&1u32.to_le_bytes());
        exif.extend_from_slice(&6u16.to_le_bytes());
        exif.extend_from_slice(&0u16.to_le_bytes());
        exif.extend_from_slice(&0u32.to_le_bytes());
        let mut rotated_jpg = Vec::with_capacity(jpg.len() + exif.len() + 4);
        rotated_jpg.extend_from_slice(&jpg[..2]);
        rotated_jpg.extend_from_slice(&[0xff, 0xe1]);
        rotated_jpg.extend_from_slice(&((exif.len() + 2) as u16).to_be_bytes());
        rotated_jpg.extend_from_slice(&exif);
        rotated_jpg.extend_from_slice(&jpg[2..]);

        let (dw, dh, dec) = decode(&rotated_jpg).unwrap();
        assert_eq!((dw, dh), (8, 16));
        let top_right = ((2 * dw + 6) * 4) as usize;
        let top_left = ((2 * dw + 1) * 4) as usize;
        assert!(dec[top_right] > 180 && dec[top_right + 2] < 80);
        assert!(dec[top_left + 2] > 180 && dec[top_left] < 80);
    }
}
