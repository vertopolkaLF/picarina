use resvg::{tiny_skia, usvg};
use std::sync::{Arc, OnceLock};

// Some font families label several faces as normal weight in the OS/2 table.
// Break that tie using the explicit Regular face, regardless of file order.
fn prefer_regular(db: &usvg::fontdb::Database, id: usvg::fontdb::ID) -> Option<usvg::fontdb::ID> {
    let face = db.face(id)?;
    let (family, suffix) = face.post_script_name.rsplit_once('-')?;
    if suffix == "Regular" || face.weight != usvg::fontdb::Weight::NORMAL {
        return None;
    }
    db.faces()
        .find(|f| {
            f.post_script_name.strip_suffix("-Regular") == Some(family)
                && f.families == face.families
                && f.weight == face.weight
                && f.style == face.style
                && f.stretch == face.stretch
        })
        .map(|f| f.id)
}

// Explorer requests a specific long edge and consumes premultiplied pixels.
// The viewer and converter need the document's intrinsic size.
pub(super) fn render(bytes: &[u8], edge: Option<u32>) -> Option<(u32, u32, Vec<u8>)> {
    let xml = std::str::from_utf8(bytes).ok()?;
    let mut opts = usvg::Options::default();
    // Allow embedded data URLs, never read paths referenced by the document.
    opts.image_href_resolver.resolve_string = Box::new(|_, _| None);
    if edge.is_none() {
        opts.default_size = usvg::Size::from_wh(512., 512.)?;
    }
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
        let select = usvg::FontResolver::default_font_selector();
        opts.font_resolver.select_font = Box::new(move |font, db| {
            let id = select(font, db)?;
            if font.weight() == 400 && font.style() == usvg::FontStyle::Normal {
                return prefer_regular(db, id).or(Some(id));
            }
            Some(id)
        });
    }
    let tree = usvg::Tree::from_str(xml, &opts).ok()?;
    let size = tree.size();
    let scale = edge.map_or(1., |e| e as f32 / size.width().max(size.height()));
    let w = (size.width() * scale).round().max(1.) as u32;
    let h = (size.height() * scale).round().max(1.) as u32;
    super::rgba_len(w, h)?;
    let mut pix = tiny_skia::Pixmap::new(w, h)?;
    resvg::render(
        &tree,
        tiny_skia::Transform::from_scale(scale, scale),
        &mut pix.as_mut(),
    );
    Some((w, h, pix.take()))
}

pub(super) fn decode(bytes: &[u8]) -> Option<(u32, u32, Vec<u8>)> {
    let (w, h, mut pixels) = render(bytes, None)?;
    // Picarina expects straight RGBA and premultiplies once for display.
    for px in pixels.chunks_exact_mut(4) {
        let a = u16::from(px[3]);
        if a != 0 && a != 255 {
            for ch in &mut px[..3] {
                *ch = ((u16::from(*ch) * 255 + a / 2) / a) as u8;
            }
        }
    }
    Some((w, h, pixels))
}

#[cfg(test)]
mod tests {
    use crate::{decode, SVG};

    #[test]
    fn regular_face_breaks_a_weight_tie_only_within_the_same_family() {
        use resvg::usvg::fontdb::{Database, FaceInfo, Source, Stretch, Style, Weight, ID};
        let mut db = Database::new();
        let face = FaceInfo {
            id: ID::dummy(),
            source: Source::Binary(std::sync::Arc::new(Vec::<u8>::new())),
            index: 0,
            families: vec![],
            post_script_name: "Example-Bold".into(),
            style: Style::Normal,
            weight: Weight::NORMAL,
            stretch: Stretch::Normal,
            monospaced: false,
        };
        let bold = db.push_face_info(face.clone());
        db.push_face_info(FaceInfo {
            post_script_name: "Other-Regular".into(),
            ..face.clone()
        });
        assert_eq!(super::prefer_regular(&db, bold), None);
        let regular = db.push_face_info(FaceInfo {
            post_script_name: "Example-Regular".into(),
            ..face
        });
        assert_eq!(super::prefer_regular(&db, bold), Some(regular));
    }

    #[test]
    fn intrinsic_size_gradient_embedded_png_and_straight_alpha() {
        let svg = br##"<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="32" height="16">
            <defs><radialGradient id="g"><stop stop-color="white"/><stop offset="1" stop-color="black"/></radialGradient></defs>
            <rect width="16" height="16" fill="url(#g)"/>
            <image x="16" width="8" height="8" xlink:href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNg+M/wHwAEAQH/cetH5QAAAABJRU5ErkJggg=="/>
            <rect x="24" width="8" height="8" fill="red" opacity=".5"/>
        </svg>"##;
        let (w, h, pixels) = decode(SVG, svg).unwrap();
        assert_eq!((w, h), (32, 16));
        let pixel = |x: usize, y: usize| &pixels[(y * 32 + x) * 4..][..4];
        assert!(pixel(8, 8)[0] > 200);
        assert_eq!(pixel(0, 0), [0, 0, 0, 255]);
        assert_eq!(pixel(20, 4), [0, 255, 0, 255]);
        assert_eq!(pixel(28, 4), [255, 0, 0, 128]);
        assert_eq!(pixel(28, 12), [0; 4]);
    }

    #[test]
    fn oversized_canvas_can_still_be_thumbnailed() {
        let svg = br#"<svg xmlns="http://www.w3.org/2000/svg" width="16384" height="8192"/>"#;
        assert!(decode(SVG, svg).is_none());
        let (w, h, _) = super::render(svg, Some(128)).unwrap();
        assert_eq!((w, h), (128, 64));
    }
}
