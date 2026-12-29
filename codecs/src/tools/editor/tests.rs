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
fn closing_another_tab_preserves_the_active_document_and_tool() {
    let prefs = json!({});
    let mut ed = make_editor(canvas(), "first".into(), "edit", &prefs);
    ed.add(canvas(), "second".into());
    ed.add(canvas(), "third".into());
    ed.action(2_000_002, &Value::Null).unwrap();
    ed.select_tool(4);
    ed.action(2_000_001, &Value::Null).unwrap();
    assert_eq!((ed.tab().name.as_str(), ed.tool), ("second", 4));
    ed.action(2_000_003, &Value::Null).unwrap();
    assert_eq!((ed.tab().name.as_str(), ed.tool), ("second", 4));
}

#[test]
fn layer_shortcuts_preserve_order_and_undo_only_real_moves() {
    let mut doc = canvas();
    for kind in 1..=4 {
        doc.layers.push(Layer::new(kind, "#ff0000"));
    }
    let prefs = json!({});
    let mut ed = make_editor(doc, "layers".into(), "edit", &prefs);
    ed.tab_mut().selected = Some(1);
    let order = |ed: &Editor<'_>| ed.doc().layers.iter().map(Layer::kind).collect::<Vec<_>>();
    for (key, expected) in [
        (33, [1, 3, 2, 4]),
        (34, [1, 2, 3, 4]),
        (35, [2, 1, 3, 4]),
        (36, [1, 3, 4, 2]),
        (36, [1, 3, 4, 2]),
    ] {
        ed.action(3_000_000 + key, &Value::Null).unwrap();
        assert_eq!(order(&ed), expected);
        assert_eq!(ed.doc().layers[ed.tab().selected.unwrap()].kind(), 2);
    }
    assert_eq!(ed.tab().undo.len(), 4);
    ed.action(44, &Value::Null).unwrap();
    assert_eq!(order(&ed), [2, 1, 3, 4]);
}

#[test]
fn context_hit_targets_only_the_clicked_layer_and_uses_one_undo_step() {
    let prefs = json!({});
    let mut ed = make_editor(canvas(), "menu".into(), "edit", &prefs);
    ed.select_tool(2);
    drag(&mut ed, [36, 36], [116, 116]);
    let before = ed.doc().layers[0].coords();
    let undo = ed.tab().undo.len();
    // The right button must never block on the old modal layer dialog.
    ed.pointer(&json!([[1, 76, 76, 160, 160, 2, 0, 1]]))
        .unwrap();
    assert_eq!(ed.tab().selected, Some(0));
    assert_eq!(ed.tab().undo.len(), undo);
    ed.offset_layer(0, 0, 0);
    assert_eq!(ed.tab().undo.len(), undo);
    ed.offset_layer(0, -10, 1);
    assert_eq!(ed.tab().undo.len(), undo + 1);
    let moved = ed.doc().layers[0].coords();
    assert_eq!(moved[0], before[0] - 10.);
    assert_eq!(moved[1], before[1] + 1.);
    ed.action(44, &Value::Null).unwrap();
    assert_eq!(ed.doc().layers[0].coords(), before);
    ed.pointer(&json!([[1, 0, 0, 160, 160, 2, 0, 1]])).unwrap();
    assert_eq!(ed.tab().selected, None);
    ed.action(68, &Value::Null).unwrap();
    assert_eq!(ed.tool, 0);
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
    for spec in &TOOLS {
        assert!(!icon(spec.icon).is_empty(), "{}", spec.id);
        assert!(!(spec.label)(UiLang::En).is_empty(), "{}", spec.id);
        assert!(!(spec.label)(UiLang::Ru).is_empty(), "{}", spec.id);
    }
    for k in [1, 2, 3, 4, 5, 6, 7, 8, 11, 12, 13, 18, 19, 20] {
        let mut doc = canvas();
        let mut l = Layer::new(k, "#ff4343");
        l.set(15., 15., 93., 88.);
        l.m["Points"] = json!([15, 15, 80, 40, 93, 88]);
        l.m["Text"] = json!("Пример <&>");
        doc.layers.push(l);
        let pixels = doc.render().unwrap();
        assert_ne!(pixels, *doc.src, "{}", TOOLS[k].id);
    }
}

#[test]
fn inspector_decouples_property_keys_including_double_arrow_in_ru() {
    let prefs = json!({});
    let mut ed = make_editor_with_lang(canvas(), "Снимок".into(), "edit", &prefs, UiLang::Ru);
    ed.select_tool(4); // Arrow
    drag(&mut ed, [28, 28], [124, 124]);
    let (model, _) = ed.snapshot().unwrap();
    assert_eq!(model["title"], "Редактор изображений");
    assert_eq!(model["canvas"]["status"], "Стрелка");
    assert_eq!(model["canvas"]["dimensions"], "128 × 128 пикс.");
    assert_eq!(model["canvas"]["tabs"][0], "Снимок (изменён)");

    let fields = model["fields"].as_array().unwrap();
    let labels: Vec<&str> = fields
        .iter()
        .filter_map(|f| f["label"].as_str())
        .collect();
    assert!(labels.contains(&"Двойная стрелка"));
    assert!(labels.contains(&"Цвет"));
    assert!(labels.contains(&"Ширина"));
    assert!(labels.contains(&"Изгиб"));
    assert!(labels.contains(&"Непрозрачность"));
    assert!(labels.contains(&"Слои"));

    let mut reply: Vec<Value> = fields.iter().map(|f| f["value"].clone()).collect();
    for (idx, field) in fields.iter().enumerate() {
        match field["label"].as_str().unwrap_or("") {
            "Цвет" => reply[idx] = json!("#3AD98B"),
            "Ширина" => reply[idx] = json!("10"),
            "Двойная стрелка" => reply[idx] = json!("true"),
            "Изгиб" => reply[idx] = json!("25"),
            "Непрозрачность" => reply[idx] = json!("50"),
            _ => {}
        }
    }
    let before = ed.doc().render().unwrap();
    ed.action(20, &Value::Array(reply)).unwrap();
    let m = &ed.doc().layers[0].m;
    assert_eq!(m["DoubleArrow"], true);
    assert_eq!(m["Color"], "#3AD98B");
    assert_eq!(m["Width"], 10);
    assert_eq!(m["Bend"], 25);
    assert_eq!(m["Opacity"], 0.5);
    assert!(m.get("Двойнаястрелка").is_none());
    assert!(m.get("Цвет").is_none());
    assert_eq!(ed.defaults[4].m["DoubleArrow"], true);

    let after = ed.doc().render().unwrap();
    assert_ne!(before, after);
    // Undo & Redo preserve the inspector edit cleanly.
    ed.action(44, &Value::Null).unwrap();
    assert_eq!(ed.doc().render().unwrap(), before);
    ed.action(45, &Value::Null).unwrap();
    assert_eq!(ed.doc().render().unwrap(), after);

    // Invalid numeric input returns localized error in RU and EN.
    let (model2, _) = ed.snapshot().unwrap();
    let mut bad_reply: Vec<Value> = model2["fields"]
        .as_array()
        .unwrap()
        .iter()
        .map(|f| f["value"].clone())
        .collect();
    let width_idx = model2["fields"]
        .as_array()
        .unwrap()
        .iter()
        .position(|f| f["label"] == "Ширина")
        .unwrap();
    bad_reply[width_idx] = json!("abc");
    let err_ru = ed.action(20, &Value::Array(bad_reply)).unwrap_err();
    assert_eq!(err_ru, "Некорректное число");

    let mut ed_en = make_editor_with_lang(canvas(), "Shot".into(), "edit", &prefs, UiLang::En);
    ed_en.select_tool(4);
    let (model_en, _) = ed_en.snapshot().unwrap();
    let mut bad_en: Vec<Value> = model_en["fields"]
        .as_array()
        .unwrap()
        .iter()
        .map(|f| f["value"].clone())
        .collect();
    let width_en = model_en["fields"]
        .as_array()
        .unwrap()
        .iter()
        .position(|f| f["label"] == "Width")
        .unwrap();
    bad_en[width_en] = json!("abc");
    let err_en = ed_en.action(20, &Value::Array(bad_en)).unwrap_err();
    assert_eq!(err_en, "Invalid number");
}

#[test]
fn russian_ui_preserves_canonical_ids_blends_effects_and_user_names() {
    let prefs = json!({
        "ToolOrder": ["Arrow", "Pen"],
        "HiddenTools": ["Blur"],
        "DefaultAction": "Arrow",
        "ToolKeys": { "Pen": "X" }
    });
    let mut ed = make_editor_with_lang(canvas(), "my_file.png".into(), "edit", &prefs, UiLang::Ru);
    assert_eq!(ed.tool, 4); // Arrow
    assert_eq!(ed.status, "Стрелка");
    assert!(!ed.tools.contains(&15)); // Blur hidden via canonical ID

    // Custom ToolKeys mapped by canonical ID ("Pen" -> 'X' = 88) works in RU.
    ed.action(3000088, &Value::Null).unwrap();
    assert_eq!(ed.tool, 5); // Pen
    assert_eq!(ed.status, "Карандаш");

    // Draw a rectangle and apply Layer properties in RU; canonical Blend & Effect must be saved.
    ed.select_tool(1);
    drag(&mut ed, [20, 20], [110, 110]);
    let fields_ru = actions::layer_properties_fields(UiLang::Ru, &ed.doc().layers[0].m["Style"]);
    assert_eq!(fields_ru[0]["label"], "Название");
    assert_eq!(fields_ru[1]["label"], "Наложение");
    assert_eq!(fields_ru[1]["choices"][1], "Умножение");
    assert_eq!(fields_ru[2]["label"], "Эффект");
    assert_eq!(fields_ru[2]["choices"][1], "Оттенки серого");

    let answers = json!(["Мой слой 1", "1", "1", "35", "false", "true"]);
    actions::apply_layer_properties(&mut ed.change().layers[0].m["Style"], &answers);
    let style = &ed.doc().layers[0].m["Style"];
    assert_eq!(style["Name"], "Мой слой 1");
    assert_eq!(style["Blend"], "Multiply");
    assert_eq!(style["Effect"], "Grayscale");
    assert_eq!(style["Amount"], 35);
    assert_eq!(style["Hidden"], false);
    assert_eq!(style["Locked"], true);
    let _ = ed.doc().render().unwrap();

    // Layer list shows custom name verbatim + localized "(заблокирован)".
    let (snap, _) = ed.snapshot().unwrap();
    assert_eq!(snap["canvas"]["tools"][0], "Стрелка");
    assert_eq!(snap["canvas"]["tools"][1], "Карандаш");
    let layer_field = snap["fields"]
        .as_array()
        .unwrap()
        .iter()
        .find(|f| f["kind"] == "layer")
        .unwrap();
    assert_eq!(layer_field["label"], "Мой слой 1 (заблокирован)");

    // Locked layer refuses delete with localized Russian error.
    let lock_err = ed.action(3000046, &Value::Null).unwrap_err();
    assert_eq!(lock_err, "Сначала разблокируйте этот слой.");

    // Toolbar customization saves canonical English tool IDs into HiddenTools.
    let tb_fields = actions::toolbar_fields(UiLang::Ru, false, &ed.tools);
    assert_eq!(tb_fields[0]["label"], "В один столбец");
    assert_eq!(tb_fields[1]["label"], "Выбор");
    let mut tb_answers = vec![json!("true")];
    for &k in &ORDER {
        tb_answers.push(json!(if k == 4 { "false" } else { "true" }));
    }
    let (single, kept, hidden) = actions::apply_toolbar_answers(&Value::Array(tb_answers));
    assert!(single);
    assert!(!kept.contains(&4));
    assert_eq!(hidden, vec!["Arrow"]);
}

#[test]
fn project_save_load_roundtrip_and_localized_errors() {
    let mut doc = canvas();
    let mut arrow = Layer::new(4, "#4196FF");
    arrow.set(10., 10., 100., 90.);
    arrow.m["DoubleArrow"] = json!(true);
    arrow.m["Style"]["Name"] = json!("Подпись");
    arrow.m["Style"]["Blend"] = json!("Multiply");
    arrow.m["Style"]["Effect"] = json!("Sepia");
    doc.layers.push(arrow);

    let mut text = Layer::new(6, "#FFFFFF");
    text.set(16., 32., 120., 80.);
    text.m["Text"] = json!("Привет, мир!");
    doc.layers.push(text);

    let bytes = project::pack_lang(&doc, UiLang::Ru).unwrap();
    let restored_ru = project::unpack_lang(&bytes, UiLang::Ru).unwrap();
    let restored_en = project::unpack_lang(&bytes, UiLang::En).unwrap();
    assert_eq!(doc.render().unwrap(), restored_ru.render().unwrap());
    assert_eq!(doc.render().unwrap(), restored_en.render().unwrap());
    assert_eq!(restored_ru.layers[0].m["DoubleArrow"], true);
    assert_eq!(restored_ru.layers[0].m["Style"]["Name"], "Подпись");
    assert_eq!(restored_ru.layers[0].m["Style"]["Blend"], "Multiply");
    assert_eq!(restored_ru.layers[0].m["Style"]["Effect"], "Sepia");
    assert_eq!(restored_ru.layers[1].m["Text"], "Привет, мир!");

    // File write & read roundtrip on disk.
    let tmp = std::env::temp_dir().join(format!(
        "picarina-editor-i18n-{}.picarina",
        std::process::id()
    ));
    project::write_to_path(&doc, &tmp, UiLang::Ru).unwrap();
    let from_disk = project::read_lang(&tmp, UiLang::Ru).unwrap();
    let _ = std::fs::remove_file(&tmp);
    assert_eq!(doc.render().unwrap(), from_disk.render().unwrap());

    // Localized project decode errors for both EN and RU.
    assert_eq!(
        project::unpack_lang(&[1, 0], UiLang::En).err().as_deref(),
        Some("Incomplete project")
    );
    assert_eq!(
        project::unpack_lang(&[1, 0], UiLang::Ru).err().as_deref(),
        Some("Неполный файл проекта")
    );
    assert_eq!(
        project::unpack_lang(&[99, 0, 0, 0], UiLang::En).err().as_deref(),
        Some("Unsupported project format")
    );
    assert_eq!(
        project::unpack_lang(&[99, 0, 0, 0], UiLang::Ru).err().as_deref(),
        Some("Неподдерживаемый формат проекта")
    );
    assert_eq!(
        project::unpack_lang(&bytes[..bytes.len() - 4], UiLang::En)
            .err()
            .as_deref(),
        Some("Incomplete project")
    );
    assert_eq!(
        project::unpack_lang(&bytes[..bytes.len() - 4], UiLang::Ru)
            .err()
            .as_deref(),
        Some("Неполный файл проекта")
    );
    assert_eq!(
        project::unpack_lang(&bytes[..12], UiLang::En)
            .err()
            .as_deref(),
        Some("Truncated project")
    );
    assert_eq!(
        project::unpack_lang(&bytes[..12], UiLang::Ru)
            .err()
            .as_deref(),
        Some("Файл проекта обрезан")
    );
}

#[test]
fn dialogs_menus_filters_and_crop_actions_in_en_and_ru() {
    let open_en = open_dialog_model(UiLang::En);
    let open_ru = open_dialog_model(UiLang::Ru);
    assert_eq!(open_en["title"], "Image editor");
    assert_eq!(open_ru["title"], "Редактор изображений");
    assert_eq!(open_en["buttons"][0], "Close");
    assert_eq!(open_ru["buttons"][0], "Закрыть");
    assert_eq!(open_ru["fields"][0]["label"], "Открыть изображение");
    assert_eq!(open_ru["fields"][1]["label"], "Открыть проект со слоями");

    assert_eq!(open_ru["fields"].as_array().unwrap().len(), 5);
    assert_eq!(actions::file_menu_options(UiLang::En)[8], "Close tab");
    assert_eq!(actions::file_menu_options(UiLang::Ru)[0], "Открыть изображение");
    assert_eq!(actions::layer_menu_options(UiLang::Ru)[8], "Свойства слоя");
    assert_eq!(actions::backdrop_fields(UiLang::Ru, &json!({}))[0]["label"], "Стиль");
    assert_eq!(actions::backdrop_fields(UiLang::Ru, &json!({}))[0]["choices"][3], "Градиент");
    assert_eq!(actions::backdrop_fields(UiLang::Ru, &json!({}))[7]["choices"][0], "Исходное");

    assert!(image_filter(UiLang::Ru).starts_with("Изображения|*.png;"));
    assert!(image_filter(UiLang::Ru).ends_with("|Все файлы|*.*"));
    assert_eq!(project_filter(UiLang::Ru), "Проект Picarina|*.picarina");
    assert_eq!(project_filter(UiLang::En), "Picarina project|*.picarina");

    assert_eq!(
        actions::dimensions(&json!(["0", "0"]), UiLang::Ru).unwrap_err(),
        "Выберите холст размером до 64 мегапикселей."
    );
    assert_eq!(
        actions::dimensions(&json!(["0", "0"]), UiLang::En).unwrap_err(),
        "Choose a canvas up to 64 megapixels."
    );

    // Region drag status + Enter crop + Undo in RU.
    let prefs = json!({});
    let mut ed = make_editor_with_lang(canvas(), "Снимок".into(), "edit", &prefs, UiLang::Ru);
    assert_eq!(ed.action(3000046, &Value::Null).unwrap_err(), "Сначала нарисуйте или вставьте слой.");
    ed.action(3000067, &Value::Null).unwrap(); // 'C' -> Crop
    assert_eq!(ed.status, "Обрезка");
    drag(&mut ed, [26, 26], [66, 66]);
    assert!(ed.status.contains("пикс.") && ed.status.contains("Enter — применить"));
    ed.action(3000013, &Value::Null).unwrap(); // Enter -> apply crop
    assert_eq!(ed.doc().src.dimensions(), (40, 40));
    ed.action(3000346, &Value::Null).unwrap(); // Ctrl+Z -> Undo
    assert_eq!(ed.doc().src.dimensions(), (128, 128));
}

#[test]
fn image_commands_are_distinct_from_file_and_match_saved_shortcuts() {
    let prefs = json!({});
    for lang in [UiLang::En, UiLang::Ru] {
        let file = actions::file_menu_options(lang);
        let layers = actions::layer_menu_options(lang);
        assert_eq!(layers[9], tr_editor_layer_front(lang));
        assert_eq!(layers[10], tr_editor_layer_back(lang));
        assert_eq!(layers[11], tr_editor_layer_nudge(lang));
        assert_eq!(layers[12], tr_editor_layer_paste(lang));
        assert_eq!(file[9], tr_editor_file_capture_settings(lang));
        assert_eq!(file[10], tr_editor_file_previous_tab(lang));
        assert_eq!(file[11], tr_editor_file_next_tab(lang));
        let image = actions::image_menu_options(lang);
        assert!(image.iter().all(|(_, label)| !file.contains(label)));
        assert!(file.contains(&tr_editor_bar_save(lang)));
        assert!(image.contains(&(48, tr_editor_bar_resize(lang))));
        assert!(image.contains(&(46, tr_editor_bar_rotate_left(lang))));
        assert!(image.contains(&(47, tr_editor_bar_rotate_right(lang))));
        assert!(image.contains(&(52, tr_editor_bar_pin(lang))));
        assert!(image.contains(&(65, tr_editor_file_analyze_colors(lang))));
        for (mode, title) in [
            ("beautify", tr_editor_bar_backdrop(lang)),
            ("effects", tr_editor_bar_effects(lang)),
            ("remove-background", tr_editor_file_remove_background(lang)),
        ] {
            assert!(image.contains(&(opening_action(mode).unwrap(), title)));
            let mut ed = make_editor_with_lang(canvas(), "image.png".into(), mode, &prefs, lang);
            let (model, _) = ed.snapshot().unwrap();
            assert_eq!(model["canvas"]["done"], false);
            assert_eq!(model["canvas"]["tabs"][0], "image.png");
            assert!(!ed.closed && !ed.tab().dirty);
        }
    }
    assert_eq!(opening_action("edit"), None);
    assert_eq!(opening_action("capture-edit"), None);
}

#[test]
fn default_background_survives_preview_project_and_undo() {
    let prefs = json!({});
    let mut ed = make_editor(canvas(), "test".into(), "beautify", &prefs);
    let original = ed.doc().render().unwrap();
    let fields = actions::backdrop_fields(ed.lang, &ed.doc().background);
    let mut values = Value::Array(fields.iter().map(|f| f["value"].clone()).collect());
    assert_eq!(values[0], "3");
    ed.apply_backdrop(&values).unwrap();
    assert!(ed.tab().dirty);
    let framed = ed.doc().render().unwrap();
    assert_eq!(framed.dimensions(), (248, 248));
    assert_eq!(ed.cache.as_ref().unwrap().base.as_ref(), &framed);
    assert_eq!(project::unpack(&project::pack(ed.doc()).unwrap()).unwrap().render().unwrap(), framed);
    ed.action(44, &Value::Null).unwrap();
    assert_eq!(ed.doc().render().unwrap(), original);
    ed.action(45, &Value::Null).unwrap();
    assert_eq!(ed.doc().render().unwrap(), framed);
    values[0] = json!("0");
    ed.apply_backdrop(&values).unwrap();
    assert_eq!(ed.doc().render().unwrap(), original);
}

#[test]
fn local_preview_matches_full_composite() {
    let prefs = json!({});
    let mut doc = Document::new(RgbaImage::from_fn(641, 403, |x, y| {
        image::Rgba([x as u8, y as u8, 173, (x + y) as u8])
    }));
    let mut arrow = Layer::new(4, "#70ff64");
    arrow.set(389.75, 212.5, 205.3, 166.7);
    arrow.m["Bend"] = json!(-27.5);
    arrow.m["DoubleArrow"] = json!(true);
    let mut mark = Layer::new(13, "#ffffff");
    mark.set(194.5, 156.25, 390., 222.);
    mark.mask = Some(Arc::new(RgbaImage::from_fn(17, 9, |x, y| {
        image::Rgba([0, 0, 0, (x * 15 + y) as u8])
    })));
    mark.m["Style"] = json!({"Clip":true,"InvertMask":true,"UseOverlay":true,"Overlay":"#7ad8ff"});
    doc.layers = vec![arrow, mark];
    let mut ed = make_editor(doc, "test".into(), "edit", &prefs);
    for offset in [0., -240., 540.] {
        for layer in &mut ed.tab_mut().doc.layers {
            layer.translate(offset, 0.);
        }
        for scale in [0., 0.371, 1., 3.25] {
            ed.view.scale = scale;
            ed.cache = None;
            let actual = ed.viewport().unwrap();
            let cache = ed.cache.as_ref().unwrap();
            assert!(Arc::ptr_eq(&cache.base, &ed.doc().src));
            assert!(cache.patch.is_some());
            // The generic fallback performs the original float round trip.
            let mut reference = ed.doc().clone();
            for layer in &mut reference.layers {
                layer.m["Style"]["Blend"] = json!("test-normal-fallback");
            }
            ed.cache = Some(render::Preview::full(Arc::new(reference.render().unwrap())));
            assert_eq!(actual, ed.viewport().unwrap());
        }
    }
}

#[test]
fn raster_reads_fall_back_to_full_preview() {
    let mut doc = canvas();
    let mut layer = Layer::new(10, "#ffffff");
    layer.set(20., 30., 80., 60.);
    doc.layers.push(layer);
    let preview = render::Preview::new(&doc).unwrap();
    assert!(preview.patch.is_none());
    assert_eq!(*preview.base, doc.render().unwrap());
}

#[test]
#[ignore = "release timing: 4K arrow drag, full render vs local preview"]
fn benchmark_editor_preview_4k() {
    let prefs = json!({});
    let mut doc = Document::new(RgbaImage::from_pixel(3840, 2160, image::Rgba([21, 32, 50, 255])));
    let mut arrow = Layer::new(4, "#ff535f");
    arrow.set(1700., 925., 2020., 1085.);
    doc.layers.push(arrow);
    let mut ed = make_editor(doc, "bench".into(), "edit", &prefs);
    for local in [false, true] {
        let mut times = vec![];
        for i in 0..33 {
            ed.tab_mut().doc.layers[0].m["EndX"] = json!(2020 + i);
            ed.cache = None;
            let start = std::time::Instant::now();
            if !local {
                ed.cache = Some(render::Preview::full(Arc::new(ed.doc().render().unwrap())));
            }
            std::hint::black_box(ed.viewport().unwrap());
            if i > 0 {
                times.push(start.elapsed());
            }
        }
        times.sort();
        let cache = ed.cache.as_ref().unwrap();
        let bytes = cache.patch.as_ref().map_or(cache.base.len(), |p| p.2.len());
        eprintln!("local={local} median={:?} cached_bytes={bytes}", times[times.len() / 2]);
    }
}
