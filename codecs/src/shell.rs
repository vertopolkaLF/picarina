//! Stream-only Explorer rendering. Pixels passed to Windows are premultiplied BGRA.
use resvg::{tiny_skia, usvg};
use std::{
    ffi::c_void,
    sync::{Arc, OnceLock},
};

extern "C" {
    fn shell_factory(class: *const c_void, iid: *const c_void, out: *mut *mut c_void) -> i32;
    fn shell_idle() -> i32;
    fn shell_bitmap(width: u32, height: u32, pixels: *const u8) -> *mut c_void;
}

#[no_mangle]
unsafe extern "system" fn DllGetClassObject(
    class: *const c_void,
    iid: *const c_void,
    out: *mut *mut c_void,
) -> i32 {
    shell_factory(class, iid, out)
}

#[no_mangle]
unsafe extern "system" fn DllCanUnloadNow() -> i32 {
    shell_idle()
}

fn render(bytes: &[u8], size: u32) -> Option<(u32, u32, Vec<u8>)> {
    let edge = size.min(2048);
    if edge == 0 {
        return None;
    }
    let (w, h, mut pixels) =
        if bytes.starts_with(b"\xff\x0a") || bytes.starts_with(b"\0\0\0\x0cJXL \r\n\x87\n") {
            // No process-global Rayon workers left executing in an unloaded COM DLL.
            let decoder = jxl_oxide::integration::JxlDecoder::with_thread_pool(
                bytes,
                jxl_oxide::JxlThreadPool::none(),
            )
            .ok()?;
            let (w, h, mut data) = super::read_frame(decoder)?;
            for px in data.chunks_exact_mut(4) {
                let a = u16::from(px[3]);
                for ch in &mut px[..3] {
                    *ch = ((u16::from(*ch) * a + 127) / 255) as u8;
                }
            }
            if w.max(h) > edge {
                let frame = image::RgbaImage::from_raw(w, h, data)?;
                let frame = image::DynamicImage::ImageRgba8(frame).thumbnail(edge, edge);
                (frame.width(), frame.height(), frame.into_rgba8().into_raw())
            } else {
                (w, h, data)
            }
        } else {
            if bytes.len() > 8 * 1024 * 1024 {
                return None;
            }
            let xml = std::str::from_utf8(bytes).ok()?;
            let mut opts = usvg::Options::default();
            opts.image_href_resolver.resolve_string = Box::new(|_, _| None);
            if xml.contains("text") {
                static FONTS: OnceLock<Arc<usvg::fontdb::Database>> = OnceLock::new();
                opts.fontdb = FONTS
                    .get_or_init(|| {
                        let mut db = usvg::fontdb::Database::new();
                        db.load_system_fonts();
                        db.set_sans_serif_family("Arial");
                        Arc::new(db)
                    })
                    .clone();
            }
            let tree = usvg::Tree::from_str(xml, &opts).ok()?;
            let size = tree.size();
            let scale = edge as f32 / size.width().max(size.height());
            let w = (size.width() * scale).round().max(1.) as u32;
            let h = (size.height() * scale).round().max(1.) as u32;
            let mut pix = tiny_skia::Pixmap::new(w, h)?;
            resvg::render(
                &tree,
                tiny_skia::Transform::from_scale(scale, scale),
                &mut pix.as_mut(),
            );
            (w, h, pix.take())
        };
    for px in pixels.chunks_exact_mut(4) {
        px.swap(0, 2);
    }
    Some((w, h, pixels))
}

#[no_mangle]
unsafe extern "C" fn shell_render(data: *const u8, len: usize, edge: u32) -> *mut c_void {
    std::panic::catch_unwind(|| {
        let (w, h, pixels) = render(std::slice::from_raw_parts(data, len), edge)?;
        Some(shell_bitmap(w, h, pixels.as_ptr()))
    })
    .ok()
    .flatten()
    .unwrap_or(std::ptr::null_mut())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn thumbnails() {
        let svg = br#"<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 8 4"><rect width="4" height="4" fill="red" opacity=".5"/></svg>"#;
        let (w, h, p) = render(svg, 256).unwrap();
        assert_eq!((w, h), (256, 128));
        assert_eq!(&p[..4], &[0, 0, 128, 128]);
        assert_eq!(&p[p.len() - 4..], &[0; 4]);
        let jxl = crate::encode(crate::JXL, 8, 4, 100, &[255, 0, 0, 128].repeat(32)).unwrap();
        let (w, h, p) = render(&jxl, 4).unwrap();
        assert_eq!((w, h), (4, 2));
        assert_eq!(&p[..4], &[0, 0, 128, 128]);
        assert!(render(b"not an image", 128).is_none());
        assert!(render(&jxl[..4], 128).is_none());
        assert!(render(svg, 0).is_none());
    }
}
