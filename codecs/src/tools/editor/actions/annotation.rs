use super::*;

#[link(name = "user32")]
extern "system" {
    fn GetClipboardSequenceNumber() -> u32;
}

trait AnnotationClipboard {
    fn sequence_number(&self) -> u32;
    fn write_image(&mut self, img: &RgbaImage) -> Res<()>;
    fn read_image(&mut self) -> Res<RgbaImage>;
    fn read_text(&mut self) -> Option<String> {
        None
    }
}

struct SystemClipboard;

impl AnnotationClipboard for SystemClipboard {
    fn sequence_number(&self) -> u32 {
        unsafe { GetClipboardSequenceNumber() }
    }
    fn write_image(&mut self, img: &RgbaImage) -> Res<()> {
        copy_image(img)
    }
    fn read_image(&mut self) -> Res<RgbaImage> {
        clipboard_image()
    }
    fn read_text(&mut self) -> Option<String> {
        clipboard_text().ok().flatten()
    }
}

fn trim_transparent(img: &RgbaImage) -> Option<RgbaImage> {
    let (w, h) = img.dimensions();
    let (mut min_x, mut min_y, mut max_x, mut max_y) = (w, h, 0u32, 0u32);
    for (x, y, p) in img.enumerate_pixels() {
        if p[3] != 0 {
            min_x = min_x.min(x);
            min_y = min_y.min(y);
            max_x = max_x.max(x);
            max_y = max_y.max(y);
        }
    }
    if min_x > max_x || min_y > max_y {
        return None;
    }
    let (tw, th) = (max_x - min_x + 1, max_y - min_y + 1);
    let mut out = RgbaImage::new(tw, th);
    crate::raster::crop(img, w, h, min_x, min_y, tw, th, &mut out)?;
    Some(out)
}

/// Renders a standalone annotation onto a transparent canvas for external
/// clipboard consumers without reading or disclosing the underlying screenshot.
fn export_layer_image(layer: &Layer) -> Option<RgbaImage> {
    let style = &layer.m["Style"];
    if style["Hidden"] == true || style["Adjustment"] == true {
        return None;
    }
    if num(&layer.m, "Opacity", 1.).clamp(0., 1.) <= 0. {
        return None;
    }
    let k = layer.kind();
    if !matches!(k, 1..=9 | 11..=13 | 19 | 20) {
        return None;
    }
    let [mut l, mut t, mut r, mut b] = layer.bounds();
    if ![l, t, r, b].iter().all(|v| v.is_finite()) {
        return None;
    }

    let mut copy = layer.clone();
    if !copy.m["Style"].is_object() {
        copy.m["Style"] = json!({});
    }
    copy.m["Style"]["Blend"] = json!("Normal");
    copy.m["Style"]["Clip"] = json!(false);

    if k == 9 {
        layer.asset.as_ref()?;
        let nw = (r - l).round().max(1.) as u32;
        let nh = (b - t).round().max(1.) as u32;
        crate::rgba_len(nw, nh)?;
        copy.translate(-l, -t);
        let mut canvas = RgbaImage::new(nw, nh);
        render::draw(&mut canvas, &copy).ok()?;
        return canvas.pixels().any(|p| p[3] != 0).then_some(canvas);
    }

    if k == 5 {
        if let Some(pts) = layer.m["Points"].as_array() {
            for p in pts.chunks_exact(2) {
                if let (Some(px), Some(py)) = (p[0].as_f64(), p[1].as_f64()) {
                    if px.is_finite() && py.is_finite() {
                        l = l.min(px);
                        t = t.min(py);
                        r = r.max(px);
                        b = b.max(py);
                    }
                }
            }
        }
    }
    if k == 12 {
        r = r.max(l + 28.);
        b = b.max(t + 28.);
    }
    let pad = render::vector_padding(layer);
    let ox = (l - pad).floor();
    let oy = (t - pad).floor();
    let span_w = (r + pad).ceil() - ox;
    let span_h = (b + pad).ceil() - oy;
    if !span_w.is_finite() || !span_h.is_finite() || span_w > 16384. || span_h > 16384. {
        return None;
    }
    let cw = span_w.max(1.) as u32;
    let ch = span_h.max(1.) as u32;
    crate::rgba_len(cw, ch)?;
    copy.translate(-ox, -oy);
    let mut canvas = RgbaImage::new(cw, ch);
    render::draw(&mut canvas, &copy).ok()?;
    trim_transparent(&canvas)
}

fn copy_selected_layer(
    ed: &mut Editor<'_>,
    index: usize,
    clipboard: &mut impl AnnotationClipboard,
) -> Res<()> {
    let layer = ed.doc().layers[index].clone();
    ed.status = if let Some(img) = export_layer_image(&layer) {
        clipboard.write_image(&img)?;
        tr_editor_status_copied(ed.lang)
    } else {
        tr_editor_status_layer_clipboard(ed.lang)
    }
    .into();
    let seq = clipboard.sequence_number();
    ed.clipboard = Some((seq, layer));
    Ok(())
}

fn paste_annotation_or_image(
    ed: &mut Editor<'_>,
    clipboard: &mut impl AnnotationClipboard,
) -> Res<()> {
    let seq = clipboard.sequence_number();
    let pasted = match &mut ed.clipboard {
        Some((saved_seq, layer)) if *saved_seq == seq => {
            layer.translate(12., 12.);
            Some(layer.clone())
        }
        Some(_) => {
            ed.clipboard = None;
            None
        }
        None => None,
    };
    if let Some(mut layer) = pasted {
        if layer.m["Style"]["Locked"] == true {
            layer.m["Style"]["Locked"] = json!(false);
        }
        ed.change().layers.push(layer);
        ed.select_tool(0);
        ed.tab_mut().selected = Some(ed.doc().layers.len() - 1);
        return Ok(());
    }
    match clipboard.read_image() {
        Ok(image) => ed.paste(image),
        Err(error) => {
            let Some(text) = clipboard
                .read_text()
                .filter(|text| !text.trim().is_empty() && text.encode_utf16().count() <= 4096)
            else {
                return Err(error);
            };
            let mut layer = ed.defaults[6].clone();
            layer.set_text(&text.replace("\r\n", "\n"));
            ed.change().layers.push(layer);
            ed.select_tool(0);
            ed.tab_mut().selected = Some(ed.doc().layers.len() - 1);
        }
    }
    Ok(())
}

pub(super) fn shortcut(ed: &mut Editor<'_>, chord: u32) -> Res<bool> {
    shortcut_with(ed, chord, &mut SystemClipboard)
}

fn shortcut_with(
    ed: &mut Editor<'_>,
    chord: u32,
    clipboard: &mut impl AnnotationClipboard,
) -> Res<bool> {
    let key = chord & 255;
    let ctrl = chord & 256 != 0;
    let shift = chord & 512 != 0;

    if !ctrl {
        if key == 46 {
            if shift {
                if ed.doc().layers.is_empty() {
                    return Ok(false);
                }
                if ed
                    .doc()
                    .layers
                    .iter()
                    .all(|l| l.m["Style"]["Locked"] == true)
                {
                    return Err(tr_editor_error_layer_locked(ed.lang).into());
                }
                ed.change()
                    .layers
                    .retain(|l| l.m["Style"]["Locked"] == true);
                ed.tab_mut().selected = None;
                return Ok(true);
            }
            if ed.tab().selected.is_some() {
                ed.layer(3)?;
                return Ok(true);
            }
            return Ok(false);
        }
        if (33..=36).contains(&key) {
            if ed.tab().selected.is_some() {
                // Page Up / Down move one step, End / Home go to the back / front.
                ed.layer([0, 1, 10, 9][(key - 33) as usize])?;
                return Ok(true);
            }
            return Ok(false);
        }
        if (37..=40).contains(&key) {
            if let Some(i) = ed.tab().selected {
                let step = if shift { 10. } else { 1. };
                let (dx, dy) = match key {
                    37 => (-step, 0.),
                    38 => (0., -step),
                    39 => (step, 0.),
                    _ => (0., step),
                };
                if ed.doc().layers[i].m["Style"]["Locked"] != true {
                    ed.change().layers[i].translate(dx, dy);
                }
                return Ok(true);
            }
            return Ok(false);
        }
        return Ok(false);
    }

    match key {
        90 => {
            ed.undo_redo(shift);
            Ok(true)
        }
        89 => {
            ed.undo_redo(true);
            Ok(true)
        }
        68 if !shift => {
            if ed.tab().selected.is_some() {
                ed.layer(2)?;
                Ok(true)
            } else {
                Ok(false)
            }
        }
        70 if shift => {
            if !ed.doc().layers.is_empty() || num(&ed.doc().background, "Mode", 0.) != 0. {
                ed.layer(6)?;
            }
            Ok(true)
        }
        67 if shift => {
            let Some(i) = ed.tab().selected else {
                return Ok(false);
            };
            copy_selected_layer(ed, i, clipboard)?;
            Ok(true)
        }
        88 if !shift => {
            let Some(i) = ed.tab().selected else {
                return Ok(false);
            };
            if ed.doc().layers[i].m["Style"]["Locked"] == true {
                return Err(tr_editor_error_layer_locked(ed.lang).into());
            }
            copy_selected_layer(ed, i, clipboard)?;
            ed.layer(3)?;
            Ok(true)
        }
        86 if !shift => {
            paste_annotation_or_image(ed, clipboard)?;
            Ok(true)
        }
        _ => Ok(false),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const CTRL: u32 = 256;
    const SHIFT: u32 = 512;

    struct MockClipboard {
        seq: u32,
        external: Option<RgbaImage>,
        written: Option<RgbaImage>,
        writes: usize,
    }

    impl MockClipboard {
        fn new(seq: u32) -> Self {
            Self {
                seq,
                external: None,
                written: None,
                writes: 0,
            }
        }

        fn replace_external(&mut self, img: RgbaImage) {
            self.seq = self.seq.wrapping_add(1);
            self.external = Some(img);
        }
    }

    impl AnnotationClipboard for MockClipboard {
        fn sequence_number(&self) -> u32 {
            self.seq
        }
        fn write_image(&mut self, img: &RgbaImage) -> Res<()> {
            self.seq = self.seq.wrapping_add(1);
            self.writes += 1;
            self.written = Some(img.clone());
            Ok(())
        }
        fn read_image(&mut self) -> Res<RgbaImage> {
            self.external
                .clone()
                .ok_or_else(|| "empty clipboard".to_string())
        }
    }

    fn magenta_doc() -> Document {
        Document::new(RgbaImage::from_pixel(
            128,
            128,
            image::Rgba([255, 0, 255, 255]),
        ))
    }

    fn rect_layer(x: f64, y: f64, u: f64, v: f64) -> Layer {
        let mut l = Layer::new(1, "#22CC66");
        l.set(x, y, u, v);
        l
    }

    #[test]
    fn annotation_shortcut_handles_ordering_nudge_duplicate_delete_undo_and_flatten() {
        let prefs = json!({});
        let mut doc = magenta_doc();
        for kind in 1..=3 {
            let mut l = Layer::new(kind, "#22CC66");
            l.set(20., 20., 60., 60.);
            doc.layers.push(l);
        }
        let mut ed = make_editor(doc, "cap".into(), "edit", &prefs);
        let mut clip = MockClipboard::new(10);

        // Without selection, single-layer shortcuts return false and leave layers untouched.
        assert!(!shortcut_with(&mut ed, 46, &mut clip).unwrap());
        assert!(!shortcut_with(&mut ed, 33, &mut clip).unwrap());
        assert!(!shortcut_with(&mut ed, 39, &mut clip).unwrap());
        assert!(!shortcut_with(&mut ed, CTRL + 68, &mut clip).unwrap());
        assert!(!shortcut_with(&mut ed, CTRL + SHIFT + 67, &mut clip).unwrap());
        assert!(!shortcut_with(&mut ed, CTRL + 88, &mut clip).unwrap());
        assert!(!shortcut_with(&mut ed, 27, &mut clip).unwrap());
        assert!(!shortcut_with(&mut ed, CTRL + 83, &mut clip).unwrap());
        assert_eq!(ed.doc().layers.len(), 3);

        // Ordering: PgUp, PgDn, End, Home.
        ed.tab_mut().selected = Some(1);
        let kinds = |ed: &Editor<'_>| ed.doc().layers.iter().map(Layer::kind).collect::<Vec<_>>();
        assert!(shortcut_with(&mut ed, 33, &mut clip).unwrap());
        assert_eq!(kinds(&ed), [1, 3, 2]);
        assert!(shortcut_with(&mut ed, 34, &mut clip).unwrap());
        assert_eq!(kinds(&ed), [1, 2, 3]);
        assert!(shortcut_with(&mut ed, 35, &mut clip).unwrap());
        assert_eq!(kinds(&ed), [2, 1, 3]);
        assert!(shortcut_with(&mut ed, 36, &mut clip).unwrap());
        assert_eq!(kinds(&ed), [1, 3, 2]);

        // Arrow nudge (1px) and Shift+Arrow (10px).
        let before = ed.doc().layers[2].bounds();
        assert!(shortcut_with(&mut ed, 39, &mut clip).unwrap());
        assert!(shortcut_with(&mut ed, SHIFT + 40, &mut clip).unwrap());
        assert_eq!(
            ed.doc().layers[2].bounds(),
            [
                before[0] + 1.,
                before[1] + 10.,
                before[2] + 1.,
                before[3] + 10.
            ]
        );

        // Ctrl+D duplicates selected layer; Delete removes only selected layer.
        assert!(shortcut_with(&mut ed, CTRL + 68, &mut clip).unwrap());
        assert_eq!(ed.doc().layers.len(), 4);
        assert_eq!(ed.tab().selected, Some(3));
        assert!(shortcut_with(&mut ed, 46, &mut clip).unwrap());
        assert_eq!(ed.doc().layers.len(), 3);
        assert_eq!(ed.tab().selected, None);

        // Undo (Ctrl+Z) and Redo (Ctrl+Shift+Z, Ctrl+Y).
        assert!(shortcut_with(&mut ed, CTRL + 90, &mut clip).unwrap());
        assert_eq!(ed.doc().layers.len(), 4);
        assert!(shortcut_with(&mut ed, CTRL + SHIFT + 90, &mut clip).unwrap());
        assert_eq!(ed.doc().layers.len(), 3);
        assert!(shortcut_with(&mut ed, CTRL + 90, &mut clip).unwrap());
        assert_eq!(ed.doc().layers.len(), 4);
        assert!(shortcut_with(&mut ed, CTRL + 89, &mut clip).unwrap());
        assert_eq!(ed.doc().layers.len(), 3);

        // Shift+Delete clears unlocked layers and preserves locked ones.
        ed.tab_mut().doc.layers[0].m["Style"]["Locked"] = json!(true);
        assert!(shortcut_with(&mut ed, SHIFT + 46, &mut clip).unwrap());
        assert_eq!(ed.doc().layers.len(), 1);
        assert_eq!(ed.doc().layers[0].kind(), 1);
        assert_eq!(
            shortcut_with(&mut ed, SHIFT + 46, &mut clip).unwrap_err(),
            tr_editor_error_layer_locked(ed.lang)
        );

        // Unlock and Shift+Delete clears all; repeating on empty returns false.
        ed.tab_mut().doc.layers[0].m["Style"]["Locked"] = json!(false);
        assert!(shortcut_with(&mut ed, SHIFT + 46, &mut clip).unwrap());
        assert!(ed.doc().layers.is_empty());
        assert!(!shortcut_with(&mut ed, SHIFT + 46, &mut clip).unwrap());

        // Ctrl+Shift+F flattens layers into doc.src.
        ed.change().layers.push(rect_layer(16., 16., 80., 80.));
        assert!(shortcut_with(&mut ed, CTRL + SHIFT + 70, &mut clip).unwrap());
        assert!(ed.doc().layers.is_empty());
        assert_ne!(ed.doc().src[(48, 16)], image::Rgba([255, 0, 255, 255]));
    }

    #[test]
    fn copy_cut_paste_preserves_mutable_layer_asset_mask_and_falls_back_on_external_change() {
        let prefs = json!({});
        let mut doc = magenta_doc();
        let mut arrow = Layer::new(4, "#33AAFF");
        arrow.set(20., 20., 90., 70.);
        arrow.m["DoubleArrow"] = json!(true);
        doc.layers.push(arrow);

        let asset = Arc::new(RgbaImage::from_pixel(
            20,
            20,
            image::Rgba([40, 200, 90, 255]),
        ));
        let mask = Arc::new(RgbaImage::from_fn(20, 20, |x, _| {
            image::Rgba([0, 0, 0, if x >= 10 { 255 } else { 0 }])
        }));
        let mut pic = Layer::new(9, "#FFFFFF");
        pic.set(10., 10., 30., 30.);
        pic.asset = Some(asset.clone());
        pic.mask = Some(mask.clone());
        doc.layers.push(pic);

        let mut ed = make_editor(doc, "copy".into(), "edit", &prefs);
        let mut clip = MockClipboard::new(100);

        // Copy vector arrow: exported externally without leaking magenta background.
        ed.tab_mut().selected = Some(0);
        // Plain Ctrl+C must reach the host's full-image copy command.
        assert!(!shortcut_with(&mut ed, CTRL + 67, &mut clip).unwrap());
        assert_eq!(clip.writes, 0);
        assert!(shortcut_with(&mut ed, CTRL + SHIFT + 67, &mut clip).unwrap());
        assert_eq!(clip.writes, 1);
        let exported = clip.written.as_ref().unwrap();
        assert!(exported.pixels().any(|p| p[3] != 0));
        assert!(exported.pixels().all(|p| p.0 != [255, 0, 255, 255]));

        // Paste keeps mutable vector Arrow layer (not rasterized to kind 9).
        assert!(shortcut_with(&mut ed, CTRL + 86, &mut clip).unwrap());
        assert_eq!(ed.doc().layers.len(), 3);
        assert_eq!(ed.tab().selected, Some(2));
        assert_eq!(ed.tool, 0);
        assert_eq!(ed.doc().layers[2].kind(), 4);
        assert_eq!(ed.doc().layers[2].m["DoubleArrow"], true);
        assert_eq!(ed.doc().layers[2].bounds(), [32., 32., 102., 82.]);

        // Mutating pasted layer does not mutate original or clipboard copy.
        ed.tab_mut().doc.layers[2].m["Color"] = json!("#00FF00");
        assert_eq!(ed.doc().layers[0].m["Color"], "#33AAFF");
        assert_eq!(ed.clipboard.as_ref().unwrap().1.m["Color"], "#33AAFF");

        // Cut locked image layer fails without deleting or replacing clipboard.
        ed.tab_mut().doc.layers[1].m["Style"]["Locked"] = json!(true);
        ed.tab_mut().selected = Some(1);
        let seq_before = clip.seq;
        assert_eq!(
            shortcut_with(&mut ed, CTRL + 88, &mut clip).unwrap_err(),
            tr_editor_error_layer_locked(ed.lang)
        );
        assert_eq!(ed.doc().layers.len(), 3);
        assert_eq!(clip.seq, seq_before);

        // Unlock and cut image layer: preserves asset and mask, exports without background.
        ed.tab_mut().doc.layers[1].m["Style"]["Locked"] = json!(false);
        assert!(shortcut_with(&mut ed, CTRL + 88, &mut clip).unwrap());
        assert_eq!(ed.doc().layers.len(), 2);
        assert_eq!(ed.tab().selected, None);
        let exported_img = clip.written.as_ref().unwrap();
        assert_eq!(exported_img.dimensions(), (20, 20));
        assert_eq!(exported_img[(5, 10)][3], 0);
        assert_eq!(exported_img[(15, 10)].0, [40, 200, 90, 255]);

        // Paste restores kind 9 layer with identical asset and mask buffers.
        assert!(shortcut_with(&mut ed, CTRL + 86, &mut clip).unwrap());
        assert_eq!(ed.doc().layers.len(), 3);
        let restored = &ed.doc().layers[2];
        assert_eq!(restored.kind(), 9);
        assert!(Arc::ptr_eq(restored.asset.as_ref().unwrap(), &asset));
        assert!(Arc::ptr_eq(restored.mask.as_ref().unwrap(), &mask));

        // External clipboard replacement switches Ctrl+V to pasting external image.
        let external = RgbaImage::from_pixel(16, 12, image::Rgba([10, 20, 30, 255]));
        clip.replace_external(external.clone());
        assert!(shortcut_with(&mut ed, CTRL + 86, &mut clip).unwrap());
        assert!(ed.clipboard.is_none());
        let pasted_ext = ed.doc().layers.last().unwrap();
        assert_eq!(pasted_ext.kind(), 9);
        assert_eq!(pasted_ext.asset.as_deref(), Some(&external));
    }

    #[test]
    fn screenshot_dependent_layers_do_not_disclose_background_on_copy() {
        let prefs = json!({});
        let mut doc = magenta_doc();
        for kind in [10, 14, 15, 16, 17, 18] {
            let mut l = Layer::new(kind, "#FFFFFF");
            l.set(16., 16., 64., 64.);
            doc.layers.push(l);
        }
        let mut adj = rect_layer(16., 16., 64., 64.);
        adj.m["Style"]["Adjustment"] = json!(true);
        doc.layers.push(adj);

        let mut ed = make_editor(doc, "private".into(), "edit", &prefs);
        let mut clip = MockClipboard::new(50);

        let count = ed.doc().layers.len();
        for i in 0..count {
            let expected_kind = ed.doc().layers[i].kind();
            ed.tab_mut().selected = Some(i);
            assert!(shortcut_with(&mut ed, CTRL + SHIFT + 67, &mut clip).unwrap());
            assert_eq!(ed.status, tr_editor_status_layer_clipboard(ed.lang));
            assert_eq!(
                clip.writes, 0,
                "kind {expected_kind} must not publish externally"
            );
            let before_len = ed.doc().layers.len();
            assert!(shortcut_with(&mut ed, CTRL + 86, &mut clip).unwrap());
            assert_eq!(ed.doc().layers.len(), before_len + 1);
            assert_eq!(ed.doc().layers.last().unwrap().kind(), expected_kind);
        }

        // After external clipboard change, Ctrl+V pastes external image instead of stale layer.
        let external = RgbaImage::from_pixel(8, 8, image::Rgba([12, 34, 56, 255]));
        clip.replace_external(external.clone());
        assert!(shortcut_with(&mut ed, CTRL + 86, &mut clip).unwrap());
        assert_eq!(
            ed.doc().layers.last().unwrap().asset.as_deref(),
            Some(&external)
        );
    }
}
