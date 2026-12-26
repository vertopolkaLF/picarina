use super::*;
fn canvas() -> Document {
    Document::new(RgbaImage::from_pixel(
        128,
        128,
        image::Rgba([21, 32, 50, 255]),
    ))
}
fn drag(ed: &mut Editor<'_>, a: [i32; 2], b: [i32; 2]) {
    ed.action(
        40,
        &json!([
            [1, a[0], a[1], 160, 160, 0, 0, 1],
            [2, (a[0] + b[0]) / 2, (a[1] + b[1]) / 2, 160, 160, 0, 0, 0],
            [3, b[0], b[1], 160, 160, 0, 0, 0]
        ]),
    )
    .unwrap();
}
#[test]
fn stroke_and_move_have_separate_undo_steps() {
    let prefs = json!({});
    let mut ed = make_editor(canvas(), "test".into(), "edit", &prefs);
    ed.action(1000002, &Value::Null).unwrap();
    drag(&mut ed, [36, 36], [116, 116]);
    let arrow = ed.doc().render().unwrap();
    assert!(arrow[(61, 61)][0] > 160);
    ed.action(1000000, &Value::Null).unwrap();
    drag(&mut ed, [76, 76], [92, 76]);
    assert_ne!(arrow, ed.doc().render().unwrap());
    assert_eq!(ed.tab().undo.len(), 2);
    ed.action(44, &Value::Null).unwrap();
    assert_eq!(ed.doc().render().unwrap(), arrow);
    ed.action(44, &Value::Null).unwrap();
    assert!(ed.doc().layers.is_empty());
    ed.action(45, &Value::Null).unwrap();
    assert_eq!(ed.doc().render().unwrap(), arrow);
}
#[test]
fn layered_roundtrip_undo_and_crop() {
    let mut doc = canvas();
    let mut l = Layer::new(9, "#FA6752");
    l.asset = Some(Arc::new(RgbaImage::from_pixel(
        24,
        24,
        image::Rgba([170, 70, 30, 255]),
    )));
    l.mask = Some(Arc::new(RgbaImage::from_fn(24, 24, |x, _| {
        image::Rgba([0, 0, 0, if x > 11 { 255 } else { 0 }])
    })));
    l.set(10., 10., 34., 34.);
    doc.layers.push(l);
    let data = project::pack(&doc).unwrap();
    let restored = project::unpack(&data).unwrap();
    let pixels = restored.render().unwrap();
    assert_eq!(doc.render().unwrap(), pixels);
    assert_eq!(pixels[(27, 24)][0], 170);
    assert_eq!(pixels[(11, 24)][0], 21);
    assert!(project::unpack(&data[..data.len() - 4]).is_err());
    let prefs = json!({});
    let mut ed = make_editor(restored, "test".into(), "capture-edit", &prefs);
    ed.select_tool(21);
    drag(&mut ed, [26, 26], [66, 66]);
    ed.action(120, &Value::Null).unwrap();
    assert_eq!(ed.doc().src.dimensions(), (40, 40));
    assert_eq!(ed.doc().layers[0].bounds(), [0., 0., 24., 24.]);
    ed.action(44, &Value::Null).unwrap();
    assert_eq!(ed.doc().render().unwrap(), pixels);
}
#[test]
fn all_toolbar_icons_present_and_vector_marks_render() {
    for &(_, name, id, _) in &TOOLS {
        assert!(!icon(id).is_empty(), "{name}");
    }
    for k in [1, 2, 3, 4, 5, 6, 7, 8, 11, 12, 13, 18, 19, 20] {
        let mut doc = canvas();
        let mut l = Layer::new(k, "#ff4343");
        l.set(15., 15., 93., 88.);
        l.m["Points"] = json!([15, 15, 80, 40, 93, 88]);
        l.m["Text"] = json!("Пример <&>");
        doc.layers.push(l);
        let pixels = doc.render().unwrap();
        assert_ne!(pixels, *doc.src, "{}", TOOLS[k].1);
    }
}
