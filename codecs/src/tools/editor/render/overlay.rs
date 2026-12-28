//! Incremental BGRX rendering bridge for the live annotation overlay.
use super::*;

const MAX_PIECE_BYTES: usize = 16 * 1024 * 1024;
const MAX_CACHE_BYTES: usize = 64 * 1024 * 1024;

struct CachedPiece {
    img: RgbaImage,
    left: i64,
    top: i64,
}

#[derive(Clone, Copy)]
enum LayerKind {
    Empty,
    Independent,
    SimpleSpotlight,
    Raster(RasterPlan),
    Adjustment,
}

struct CachedLayer {
    layer: Arc<Layer>,
    kind: LayerKind,
    write: Rect,
    read: Option<Rect>,
    piece: Option<Arc<CachedPiece>>,
}

#[derive(Default)]
pub(in super::super) struct Overlay {
    src: Option<Arc<RgbaImage>>,
    layers: Vec<CachedLayer>,
}

fn opt_arc_ptr_eq<T>(a: &Option<Arc<T>>, b: &Option<Arc<T>>) -> bool {
    match (a, b) {
        (None, None) => true,
        (Some(x), Some(y)) => Arc::ptr_eq(x, y),
        _ => false,
    }
}

fn same_layer(a: &Layer, b: &Layer) -> bool {
    a.m == b.m && opt_arc_ptr_eq(&a.asset, &b.asset) && opt_arc_ptr_eq(&a.mask, &b.mask)
}

fn simple_spotlight_same_style(a: &Layer, b: &Layer) -> bool {
    num(&a.m, "Opacity", 1.) == num(&b.m, "Opacity", 1.) && a.m["Style"] == b.m["Style"]
}

fn spotlight_hole_rect(layer: &Layer, w: u32, h: u32) -> Rect {
    let [l, t, r, b] = layer.bounds();
    let x0 = (l.floor() - 2.).clamp(0., f64::from(w)) as u32;
    let y0 = (t.floor() - 2.).clamp(0., f64::from(h)) as u32;
    let x1 = (r.ceil() + 2.).clamp(0., f64::from(w)) as u32;
    let y1 = (b.ceil() + 2.).clamp(0., f64::from(h)) as u32;
    if x0 < x1 && y0 < y1 {
        Rect {
            l: x0,
            t: y0,
            r: x1,
            b: y1,
        }
    } else {
        Rect::EMPTY
    }
}

// The center of an unfilled box or spotlight is transparent before AND
// after a drag. Repainting just the surrounding strips keeps the work
// proportional to the perimeter, even with expensive layers underneath.
fn transparent_center(layer: &Layer, w: u32, h: u32) -> Rect {
    let m = &layer.m;
    let inset = match layer.kind() {
        1 if m["Filled"] != true
            && !has_layer_effect(layer)
            && m["Style"]["Adjustment"] != true =>
        {
            num(m, "Radius", 6.).abs() + num(m, "Width", 4.).abs() + 2.
        }
        18 if !has_layer_effect(layer) && m["Style"]["Adjustment"] != true => 2.,
        _ => return Rect::EMPTY,
    };
    let [l, t, r, b] = layer.bounds();
    Rect {
        l: ((l + inset).ceil() as u32).min(w),
        t: ((t + inset).ceil() as u32).min(h),
        r: ((r - inset).floor() as u32).min(w),
        b: ((b - inset).floor() as u32).min(h),
    }
}

fn bands(area: Rect, a: Rect, b: Rect) -> [Rect; 4] {
    let l = a.l.max(b.l).max(area.l);
    let t = a.t.max(b.t).max(area.t);
    let r = a.r.min(b.r).min(area.r);
    let bottom = a.b.min(b.b).min(area.b);
    if l >= r || t >= bottom || u64::from(r - l) * u64::from(bottom - t) < 128 * 1024 {
        return [area, Rect::EMPTY, Rect::EMPTY, Rect::EMPTY];
    }
    [
        Rect { b: t, ..area },
        Rect { t: bottom, ..area },
        Rect {
            t,
            b: bottom,
            r: l,
            ..area
        },
        Rect {
            t,
            b: bottom,
            l: r,
            ..area
        },
    ]
}

fn classify_layer(layer: &Layer, w: u32, h: u32) -> Res<(LayerKind, Rect, Option<Rect>)> {
    if layer.m["Style"]["Hidden"] == true {
        return Ok((LayerKind::Empty, Rect::EMPTY, None));
    }
    if layer.m["Style"]["Adjustment"] == true {
        let full = Rect::full(w, h);
        return Ok((LayerKind::Adjustment, full, Some(full)));
    }
    let k = layer.kind();
    if k == 9 {
        if layer.asset.is_none() {
            return Ok((LayerKind::Empty, Rect::EMPTY, None));
        }
        let [l, t, r, b] = layer.bounds();
        let nw = (r - l).round().max(1.) as u32;
        let nh = (b - t).round().max(1.) as u32;
        let write = Rect::from_xywh(l as i64, t as i64, nw, nh, w, h);
        return Ok((LayerKind::Independent, write, None));
    }
    if matches!(k, 10 | 14..=17) {
        return Ok(match raster_plan(layer, w, h) {
            Some(plan) => (LayerKind::Raster(plan), plan.write, Some(plan.read)),
            None => (LayerKind::Empty, Rect::EMPTY, None),
        });
    }
    if !matches!(k, 1..=8 | 11..=13 | 18..=20) {
        return Err(tr_editor_error_unsupported_layer(ui_lang()).into());
    }
    if k == 18 && layer.mask.is_none() && !has_layer_effect(layer) {
        return Ok((LayerKind::SimpleSpotlight, Rect::full(w, h), None));
    }
    let (left, top, sw, sh) = vector_rect(layer, w, h);
    let write = Rect::from_xywh(left, top, sw, sh, w, h);
    Ok((LayerKind::Independent, write, None))
}

fn should_cache(img: &RgbaImage, cache_bytes: usize) -> bool {
    let len = img.len();
    len <= MAX_PIECE_BYTES && cache_bytes.saturating_add(len) <= MAX_CACHE_BYTES
}

fn eval_rect(
    src: &RgbaImage,
    layers: &mut [CachedLayer],
    rect: Rect,
    cache_bytes: &mut usize,
) -> Res<RgbaImage> {
    let (w, h) = src.dimensions();
    let mut patch = RgbaImage::new(rect.width(), rect.height());
    if crate::raster::crop(
        src,
        w,
        h,
        rect.l,
        rect.t,
        rect.width(),
        rect.height(),
        &mut patch,
    )
    .is_none()
    {
        return Err(tr_editor_error_layer_dimensions_too_large(ui_lang()).into());
    }
    for i in 0..layers.len() {
        if !layers[i].write.overlaps(rect) {
            continue;
        }
        match layers[i].kind {
            LayerKind::Empty => continue,
            LayerKind::SimpleSpotlight => {
                if spotlight(&mut patch, &layers[i].layer, rect.l, rect.t) {
                    continue;
                }
                let piece = vector_in_rect(
                    &layers[i].layer,
                    w,
                    h,
                    i64::from(rect.l),
                    i64::from(rect.t),
                    rect.width(),
                    rect.height(),
                )?;
                composite(&mut patch, &piece, 0, 0, &layers[i].layer);
            }
            LayerKind::Independent => {
                if layers[i].piece.is_none() {
                    let built = if layers[i].layer.kind() == 9 {
                        image_piece(&layers[i].layer)?
                    } else {
                        Some(vector(&layers[i].layer, w, h)?)
                    };
                    let Some((mut img, left, top)) = built else {
                        continue;
                    };
                    apply_layer_effect(&mut img, &layers[i].layer)?;
                    if should_cache(&img, *cache_bytes) {
                        *cache_bytes += img.len();
                        layers[i].piece = Some(Arc::new(CachedPiece { img, left, top }));
                    } else {
                        composite(
                            &mut patch,
                            &img,
                            left - i64::from(rect.l),
                            top - i64::from(rect.t),
                            &layers[i].layer,
                        );
                        continue;
                    }
                }
                let piece = layers[i].piece.as_ref().unwrap();
                composite(
                    &mut patch,
                    &piece.img,
                    piece.left - i64::from(rect.l),
                    piece.top - i64::from(rect.t),
                    &layers[i].layer,
                );
            }
            LayerKind::Raster(plan) => {
                if layers[i].piece.is_none() {
                    let mut img = if rect.contains(plan.read) {
                        raster_piece(&layers[i].layer, &patch, (rect.l, rect.t), h, plan)?
                    } else {
                        let (below, rest) = layers.split_at_mut(i);
                        let read_img = eval_rect(src, below, plan.read, cache_bytes)?;
                        raster_piece(
                            &rest[0].layer,
                            &read_img,
                            (plan.read.l, plan.read.t),
                            h,
                            plan,
                        )?
                    };
                    apply_layer_effect(&mut img, &layers[i].layer)?;
                    let (left, top) = (i64::from(plan.write.l), i64::from(plan.write.t));
                    if should_cache(&img, *cache_bytes) {
                        *cache_bytes += img.len();
                        layers[i].piece = Some(Arc::new(CachedPiece { img, left, top }));
                    } else {
                        composite(
                            &mut patch,
                            &img,
                            left - i64::from(rect.l),
                            top - i64::from(rect.t),
                            &layers[i].layer,
                        );
                        continue;
                    }
                }
                let piece = layers[i].piece.as_ref().unwrap();
                composite(
                    &mut patch,
                    &piece.img,
                    piece.left - i64::from(rect.l),
                    piece.top - i64::from(rect.t),
                    &layers[i].layer,
                );
            }
            LayerKind::Adjustment => {
                if layers[i].piece.is_none() {
                    let full = Rect::full(w, h);
                    let mut img = if rect == full {
                        patch.clone()
                    } else {
                        let (below, _) = layers.split_at_mut(i);
                        eval_rect(src, below, full, cache_bytes)?
                    };
                    apply_layer_effect(&mut img, &layers[i].layer)?;
                    if should_cache(&img, *cache_bytes) {
                        *cache_bytes += img.len();
                        layers[i].piece = Some(Arc::new(CachedPiece {
                            img,
                            left: 0,
                            top: 0,
                        }));
                    } else {
                        composite(
                            &mut patch,
                            &img,
                            -i64::from(rect.l),
                            -i64::from(rect.t),
                            &layers[i].layer,
                        );
                        continue;
                    }
                }
                let piece = layers[i].piece.as_ref().unwrap();
                composite(
                    &mut patch,
                    &piece.img,
                    piece.left - i64::from(rect.l),
                    piece.top - i64::from(rect.t),
                    &layers[i].layer,
                );
            }
        }
    }
    Ok(patch)
}

fn sync_patch_to_bgra(
    patch: &RgbaImage,
    rect: Rect,
    bgra: &mut [u8],
    canvas_w: u32,
) -> Option<Rect> {
    let pw = rect.width() as usize;
    let ph = rect.height() as usize;
    let src = patch.as_raw();
    let src_stride = pw * 4;
    let dst_stride = canvas_w as usize * 4;
    let x_off = rect.l as usize * 4;
    let (mut l, mut t, mut r, mut b) = (rect.r, rect.b, rect.l, rect.t);
    for row in 0..ph {
        let s_row = &src[row * src_stride..(row + 1) * src_stride];
        let d_start = (rect.t as usize + row) * dst_stride + x_off;
        let d_row = &mut bgra[d_start..d_start + src_stride];
        let mut row_min = rect.r;
        let mut row_max = rect.l;
        for (col, (sp, dp)) in s_row
            .chunks_exact(4)
            .zip(d_row.chunks_exact_mut(4))
            .enumerate()
        {
            if dp[0] != sp[2] || dp[1] != sp[1] || dp[2] != sp[0] {
                dp[0] = sp[2];
                dp[1] = sp[1];
                dp[2] = sp[0];
                dp[3] = 255;
                let x = rect.l + col as u32;
                row_min = row_min.min(x);
                row_max = x + 1;
            }
        }
        if row_min < row_max {
            let y = rect.t + row as u32;
            l = l.min(row_min);
            r = r.max(row_max);
            t = t.min(y);
            b = y + 1;
        }
    }
    if l >= r || t >= b {
        return None;
    }
    let tight_x = l as usize * 4;
    let tight_len = (r - l) as usize * 4;
    for y in t..b {
        let start = y as usize * dst_stride + tight_x;
        for dp in bgra[start..start + tight_len].chunks_exact_mut(4) {
            dp[3] = 255;
        }
    }
    Some(Rect { l, t, r, b })
}

impl Overlay {
    pub(in super::super) fn update(
        &mut self,
        doc: &Document,
        bgra: &mut [u8],
    ) -> Res<Option<[u32; 4]>> {
        let (w, h) = doc.src.dimensions();
        let expected = (w as usize)
            .checked_mul(h as usize)
            .and_then(|n| n.checked_mul(4))
            .filter(|&n| n > 0 && n == doc.src.len())
            .ok_or_else(|| tr_editor_error_layer_dimensions_too_large(ui_lang()))?;
        if bgra.len() != expected {
            return Err(format!(
                "overlay buffer size mismatch: expected {expected} bytes, got {}",
                bgra.len()
            ));
        }

        let src_changed = self
            .src
            .as_ref()
            .is_some_and(|prev| !Arc::ptr_eq(prev, &doc.src));

        if src_changed {
            let mut next_layers = Vec::with_capacity(doc.layers.len());
            for layer in &doc.layers {
                let (kind, write, read) = classify_layer(layer, w, h)?;
                next_layers.push(CachedLayer {
                    layer: Arc::new(layer.clone()),
                    kind,
                    write,
                    read,
                    piece: None,
                });
            }
            let full = Rect::full(w, h);
            let dirty = if next_layers.is_empty() {
                sync_patch_to_bgra(&doc.src, full, bgra, w)
            } else {
                let mut cache_bytes = 0;
                let painted = eval_rect(&doc.src, &mut next_layers, full, &mut cache_bytes)?;
                sync_patch_to_bgra(&painted, full, bgra, w)
            };
            self.src = Some(doc.src.clone());
            self.layers = next_layers;
            return Ok(dirty.map(Rect::to_array));
        }

        if self.src.is_some()
            && doc.layers.len() == self.layers.len()
            && self
                .layers
                .iter()
                .zip(&doc.layers)
                .all(|(prev, curr)| same_layer(&prev.layer, curr))
        {
            return Ok(None);
        }

        let mut dirty = Rect::EMPTY;
        let mut next_layers = Vec::with_capacity(doc.layers.len());
        for (i, layer) in doc.layers.iter().enumerate() {
            if let Some(prev) = self.layers.get(i) {
                if same_layer(&prev.layer, layer) {
                    let mut piece = prev.piece.clone();
                    if prev.read.is_some_and(|rr| dirty.overlaps(rr)) {
                        piece = None;
                        dirty = dirty.union(prev.write);
                    }
                    next_layers.push(CachedLayer {
                        layer: prev.layer.clone(),
                        kind: prev.kind,
                        write: prev.write,
                        read: prev.read,
                        piece,
                    });
                    continue;
                }
            }
            let (kind, write, read) = classify_layer(layer, w, h)?;
            if let Some(prev) = self.layers.get(i) {
                let delta = if matches!(prev.kind, LayerKind::SimpleSpotlight)
                    && matches!(kind, LayerKind::SimpleSpotlight)
                    && simple_spotlight_same_style(&prev.layer, layer)
                {
                    spotlight_hole_rect(&prev.layer, w, h).union(spotlight_hole_rect(layer, w, h))
                } else {
                    prev.write.union(write)
                };
                dirty = dirty.union(delta);
            } else {
                dirty = dirty.union(write);
            }
            next_layers.push(CachedLayer {
                layer: Arc::new(layer.clone()),
                kind,
                write,
                read,
                piece: None,
            });
        }

        for prev in self.layers.iter().skip(doc.layers.len()) {
            dirty = dirty.union(prev.write);
        }

        let updated = if dirty.is_empty() {
            None
        } else {
            let mut cache_bytes = next_layers
                .iter()
                .filter_map(|l| l.piece.as_ref())
                .map(|p| p.img.len())
                .sum();
            let strips = if self.layers.len() == next_layers.len()
                && !next_layers.is_empty()
                && self
                    .layers
                    .iter()
                    .zip(&next_layers)
                    .take(next_layers.len() - 1)
                    .all(|(prev, next)| Arc::ptr_eq(&prev.layer, &next.layer))
            {
                bands(
                    dirty,
                    transparent_center(&self.layers.last().unwrap().layer, w, h),
                    transparent_center(&next_layers.last().unwrap().layer, w, h),
                )
            } else {
                [dirty, Rect::EMPTY, Rect::EMPTY, Rect::EMPTY]
            };
            // Do not publish a partial edit if any raster operation fails.
            let mut patches = Vec::with_capacity(4);
            for rect in strips.into_iter().filter(|r| !r.is_empty()) {
                patches.push((
                    rect,
                    eval_rect(&doc.src, &mut next_layers, rect, &mut cache_bytes)?,
                ));
            }
            patches
                .into_iter()
                .filter_map(|(r, p)| sync_patch_to_bgra(&p, r, bgra, w))
                .reduce(Rect::union)
        };

        self.src = Some(doc.src.clone());
        self.layers = next_layers;
        Ok(updated.map(Rect::to_array))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn integer_spotlight_matches_the_svg_composite() {
        let src = textured_doc(113, 88, true).src;
        let mut layer = Layer::new(18, "#ff535f");
        for bounds in [
            [0., 0., 0., 0.],
            [11., 14., 102., 73.],
            [112., 76., 8., 35.],
            [-8., -3., 33., 75.],
        ] {
            let [x, y, u, v] = bounds;
            layer.set(x, y, u, v);
            let (piece, left, top) = vector(&layer, src.width(), src.height()).unwrap();
            for alpha in [0., 0.01, 0.37, 0.6, 0.82, 1.] {
                layer.m["Opacity"] = json!(alpha);
                let mut expected = (*src).clone();
                composite(&mut expected, &piece, left, top, &layer);
                let mut actual = (*src).clone();
                assert!(spotlight(&mut actual, &layer, 0, 0));
                assert_eq!(expected, actual, "bounds={bounds:?}, alpha={alpha}");
                let mut patch = image::imageops::crop_imm(&*src, 17, 9, 55, 47).to_image();
                assert!(spotlight(&mut patch, &layer, 17, 9));
                assert_eq!(
                    image::imageops::crop_imm(&expected, 17, 9, 55, 47).to_image(),
                    patch
                );
            }
        }
    }

    #[test]
    fn large_box_bands_restore_changed_corners_over_raster_layers() {
        let mut doc = textured_doc(930, 510, false);
        let mut data = rgba_to_bgrx(&doc.src, 0);
        let mut renderer = Overlay::default();
        for kind in [16, 18, 1] {
            let mut layer = Layer::new(kind, "#bc6968");
            layer.set(25., 45., 832., 400.);
            doc.layers.push(layer);
            assert_parity(&mut renderer, &doc, &mut data, Some(true));
        }
        for (x, y) in [(846., 407.), (887., 449.), (851., 443.)] {
            doc.layers.last_mut().unwrap().set(30., 50., x, y);
            assert_parity(&mut renderer, &doc, &mut data, Some(true));
        }
        doc.layers.last_mut().unwrap().m["Filled"] = json!(true);
        assert_parity(&mut renderer, &doc, &mut data, Some(true));
    }

    fn textured_doc(w: u32, h: u32, with_alpha: bool) -> Document {
        Document::new(RgbaImage::from_fn(w, h, |x, y| {
            let a = if with_alpha && (x + y) % 5 == 0 {
                128
            } else {
                255
            };
            Rgba([
                ((x * 13 + y * 5) % 256) as u8,
                ((x * 3 + y * 17 + 40) % 256) as u8,
                ((x ^ y).wrapping_mul(7) % 256) as u8,
                a,
            ])
        }))
    }

    fn rgba_to_bgrx(img: &RgbaImage, init_alpha: u8) -> Vec<u8> {
        let mut out = Vec::with_capacity(img.len());
        for px in img.as_raw().chunks_exact(4) {
            out.extend_from_slice(&[px[2], px[1], px[0], init_alpha]);
        }
        out
    }

    fn assert_parity(
        overlay: &mut Overlay,
        doc: &Document,
        bgra: &mut [u8],
        expect_dirty: Option<bool>,
    ) -> Option<[u32; 4]> {
        let prev = bgra.to_vec();
        let dirty = overlay.update(doc, bgra).unwrap();
        if let Some(want) = expect_dirty {
            assert_eq!(dirty.is_some(), want, "dirty={dirty:?}");
        }
        let expected = doc.paint().unwrap();
        let (w, h) = expected.dimensions();
        if let Some([l, t, r, b]) = dirty {
            assert!(
                l < r && r <= w && t < b && b <= h,
                "invalid dirty rect: {dirty:?}"
            );
        }
        for y in 0..h {
            for x in 0..w {
                let idx = ((y * w + x) * 4) as usize;
                let ep = expected[(x, y)];
                assert_eq!(
                    [bgra[idx + 2], bgra[idx + 1], bgra[idx]],
                    [ep[0], ep[1], ep[2]],
                    "RGB mismatch at ({x}, {y})"
                );
                let inside = dirty.is_some_and(|[l, t, r, b]| x >= l && x < r && y >= t && y < b);
                if inside {
                    assert_eq!(bgra[idx + 3], 255, "alpha not 255 at ({x}, {y})");
                } else {
                    assert_eq!(
                        &bgra[idx..idx + 4],
                        &prev[idx..idx + 4],
                        "modified pixel outside dirty rect {dirty:?} at ({x}, {y})"
                    );
                }
            }
        }
        dirty
    }

    #[test]
    fn overlay_sequence_matches_doc_paint() {
        let mut doc = textured_doc(240, 180, true);
        let mut bgra = rgba_to_bgrx(&doc.src, 0);
        let mut overlay = Overlay::default();
        let mut history = Vec::new();

        // 1. Empty document: no pixels updated on first or repeat call.
        assert_parity(&mut overlay, &doc, &mut bgra, Some(false));
        assert_parity(&mut overlay, &doc, &mut bgra, Some(false));
        history.push(doc.clone());

        // 2. Add arrow and mutate active layer repeatedly (drag / bend / color).
        let mut arrow = Layer::new(4, "#ff535f");
        arrow.set(20., 25., 95., 70.);
        doc.layers.push(arrow);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        assert_parity(&mut overlay, &doc, &mut bgra, Some(false));

        doc.layers[0].set(20., 25., 132.5, 88.25);
        doc.layers[0].m["Bend"] = json!(-18.5);
        doc.layers[0].m["DoubleArrow"] = json!(true);
        doc.layers[0].m["Color"] = json!("#3ad98b");
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        history.push(doc.clone());

        // 3. Move active layer.
        doc.layers[0].translate(14.25, -7.5);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        history.push(doc.clone());

        // 4. Semi-transparent alpha / mask / blend / overlay / clip layer.
        let mut mark = Layer::new(13, "#ffe052");
        mark.set(30.5, 20.25, 145., 96.);
        mark.m["Opacity"] = json!(0.55);
        mark.mask = Some(Arc::new(RgbaImage::from_fn(19, 13, |x, y| {
            Rgba([0, 0, 0, ((x * 13 + y * 19) % 256) as u8])
        })));
        mark.m["Style"] = json!({
            "Blend": "Multiply",
            "Clip": true,
            "InvertMask": true,
            "UseOverlay": true,
            "Overlay": "#4196ff"
        });
        doc.layers.push(mark);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));

        // 5. Text layer and text editing.
        let mut label = Layer::new(6, "#ffffff");
        label.set(16., 102., 130., 138.);
        label.m["Text"] = json!("Hi <1>");
        label.m["Filled"] = json!(true);
        doc.layers.push(label);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        doc.layers[2].m["Text"] = json!("Updated!");
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        history.push(doc.clone());

        // 6. Blur over existing layers, resize blur, then move arrow underneath blur.
        let mut blur = Layer::new(15, "#ffffff");
        blur.set(40., 30., 118., 92.);
        blur.m["Width"] = json!(6);
        doc.layers.push(blur);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        doc.layers[3].set(44., 34., 126., 98.);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        doc.layers[0].translate(-6., 4.);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        history.push(doc.clone());

        // 7. Clone reading from blurred/arrow area and writing elsewhere, plus source change.
        let mut clone = Layer::new(10, "#ffffff");
        clone.set(150., 95., 220., 155.);
        clone.m["SourceX"] = json!(35.);
        clone.m["SourceY"] = json!(25.);
        doc.layers.push(clone);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        doc.layers[4].translate(6., -5.);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        // Editing layer 0 inside Clone's SourceX/SourceY must propagate into Clone's dest rect.
        doc.layers[0].m["Color"] = json!("#ff9b38");
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        history.push(doc.clone());

        // 8. Spotlight added, then hole dragged (local delta smaller than full canvas).
        let mut spot = Layer::new(18, "#000000");
        spot.set(35.3, 28.7, 115.6, 86.2);
        doc.layers.push(spot);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        doc.layers[5].set(42.8, 33.1, 122.4, 92.9);
        let spot_dirty = assert_parity(&mut overlay, &doc, &mut bgra, Some(true)).unwrap();
        assert!(
            spot_dirty[0] > 0 || spot_dirty[1] > 0 || spot_dirty[2] < 240 || spot_dirty[3] < 180,
            "spotlight drag should update locally, got {spot_dirty:?}"
        );
        // Changing spotlight opacity updates full frame cleanly.
        doc.layers[5].m["Opacity"] = json!(0.35);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        history.push(doc.clone());

        // 9. Undo back through history and redo to the latest state.
        let before_undo = doc.clone();
        for snap in history.iter().rev().skip(1) {
            doc = snap.clone();
            assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        }
        doc = before_undo.clone();
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));

        // 10. Flatten replaces src with painted image and clears layers (no RGB diff -> None).
        let flattened = Document::new(doc.paint().unwrap());
        doc = flattened;
        assert_parity(&mut overlay, &doc, &mut bgra, Some(false));

        // Draw on top of flattened doc, then undo flatten, then clear.
        let mut rect = Layer::new(1, "#ffdc47");
        rect.set(8., 8., 54., 46.);
        doc.layers.push(rect);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));

        // Undo flatten back to pre-flatten src + layers.
        doc = before_undo;
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));

        // Clear all layers back to original src.
        doc.layers.clear();
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
    }

    #[test]
    fn overlay_supports_all_kinds_effects_and_many_layers() {
        let mut doc = textured_doc(200, 150, false);
        let mut bgra = rgba_to_bgrx(&doc.src, 0);
        let mut overlay = Overlay::default();

        // Exercise every kind k = 1..=20 including Image (9), Erase (14) at edge, Pixelate (16), Magnify (17).
        let sprite = Arc::new(RgbaImage::from_fn(20, 16, |x, y| {
            Rgba([
                (x * 12) as u8,
                (y * 15) as u8,
                210,
                if x < 10 { 255 } else { 140 },
            ])
        }));
        for k in 1..=20usize {
            let mut l = Layer::new(k, "#ff535f");
            let off = (k as f64) * 3.;
            if k == 14 {
                l.set(10., 0., 50., 18.);
            } else {
                l.set(12. + off, 10. + off, 72. + off, 54. + off);
            }
            l.m["Points"] = json!([15, 15, 45, 30, 70, 50]);
            l.m["Text"] = json!("A");
            l.m["SourceX"] = json!(5.);
            l.m["SourceY"] = json!(5.);
            if k == 9 {
                l.asset = Some(sprite.clone());
            }
            if k == 1 {
                l.m["Style"]["Effect"] = json!("Sepia");
            }
            if k == 2 {
                l.m["Style"]["Effect"] = json!("Trim borders");
                l.m["Style"]["Amount"] = json!(5);
            }
            doc.layers.push(l);
            assert_parity(&mut overlay, &doc, &mut bgra, None);
        }

        // Add an Adjustment layer and toggle Hidden.
        let mut adj = Layer::new(1, "#ffffff");
        adj.m["Style"]["Adjustment"] = json!(true);
        adj.m["Style"]["Effect"] = json!("Grayscale");
        adj.m["Opacity"] = json!(0.5);
        doc.layers.push(adj);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        let last = doc.layers.len() - 1;
        doc.layers[last].m["Style"]["Hidden"] = json!(true);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        doc.layers.pop();
        assert_parity(&mut overlay, &doc, &mut bgra, Some(false));

        // Many layers: append 30 more vector layers, move middle & top layers, reorder.
        let palette = ["#4196ff", "#ff535f", "#3ad98b", "#ffdc47"];
        for i in 0..30 {
            let mut r = Layer::new(1 + (i % 4), palette[i % palette.len()]);
            let x = ((i * 19) % 140) as f64;
            let y = ((i * 13) % 100) as f64;
            r.set(x, y, x + 32., y + 24.);
            doc.layers.push(r);
        }
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));

        let mid = doc.layers.len() / 2;
        doc.layers[mid].translate(9., -6.);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));

        let top = doc.layers.len() - 1;
        doc.layers[top].set(25., 25., 85., 75.);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));

        // Bring the opaque Redact layer (k=19, index 18) above all later layers.
        let moved = doc.layers.remove(18);
        doc.layers.push(moved);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
    }

    #[test]
    fn overlay_handles_errors_without_corrupting_state() {
        let mut doc = textured_doc(64, 48, false);
        let mut bgra = rgba_to_bgrx(&doc.src, 0);
        let mut overlay = Overlay::default();

        // Buffer length mismatch rejected.
        let mut short = vec![0u8; 16];
        assert!(overlay.update(&doc, &mut short).is_err());

        // Valid layer first.
        let mut r = Layer::new(1, "#ff535f");
        r.set(8., 8., 40., 32.);
        doc.layers.push(r);
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
        let snap_bgra = bgra.clone();

        // Invalid layer kind errors without modifying bgra or desyncing overlay state.
        let mut bad = Layer::new(99, "#ff535f");
        bad.set(4., 4., 20., 20.);
        doc.layers.push(bad);
        assert!(overlay.update(&doc, &mut bgra).is_err());
        assert_eq!(bgra, snap_bgra);

        // Removing invalid layer and continuing works seamlessly.
        doc.layers.pop();
        assert_parity(&mut overlay, &doc, &mut bgra, Some(false));
        doc.layers.clear();
        assert_parity(&mut overlay, &doc, &mut bgra, Some(true));
    }
}
