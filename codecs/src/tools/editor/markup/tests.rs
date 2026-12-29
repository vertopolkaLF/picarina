use super::*;

#[test]
fn toolbar_matches_studio_art_and_region_shortcuts() {
    for lang in [0, 1] {
        let mut colors = [0u32; 7];
        let buttons =
            catalog::pp_markup_tools(lang, size_of::<catalog::Button>(), 27, colors.as_mut_ptr());
        assert!(!buttons.is_null());
        assert_eq!(colors, ui::SWATCHES);
        let buttons = unsafe { slice::from_raw_parts(buttons, 27) };
        let keys = b"\tVRELAFTONIDJKHWBPMS";
        for (i, button) in buttons.iter().enumerate() {
            assert!(button.mask.iter().any(|&v| v > 128), "empty SVG {i}");
            if i < keys.len() {
                assert_eq!(button.key, keys[i] as u32);
                assert_ne!(button.label[0], 0);
            }
        }
        for (n, i) in [0, 2, 3, 6, 4, 5, 7, 9, 16, 17].into_iter().enumerate() {
            assert_eq!(buttons[i].numpad, 96 + n as u32);
        }
        // Both halves of the eraser are clear, with ink between them.
        assert_eq!(buttons[15].mask[28 * 48 + 20], 0);
        assert!(buttons[15].mask[20 * 48 + 24] > 0);
    }
}

#[test]
fn large_icons_use_the_same_sprite_and_a_bounded_shared_cache() {
    assert!(catalog::pp_markup_large_icon(0, 320).is_null());
    assert!(catalog::pp_markup_large_icon(20, 96).is_null());
    for side in [96, 192] {
        for slot in 0..20 {
            let mask = catalog::pp_markup_large_icon(slot, side);
            assert!(!mask.is_null());
            assert_eq!(catalog::pp_markup_large_icon(slot, side), mask);
            let pixels = unsafe { slice::from_raw_parts(mask, (side * side) as usize) };
            assert!(pixels.iter().any(|&a| a == 255));
        }
    }
}

struct Capture {
    state: Markup,
    out: Feedback,
    pixels: Vec<u8>,
}
impl Capture {
    fn new() -> Self {
        // Non-square and wider than the editor viewport, with an undefined
        // high byte like a real Win32 screen DIB.
        let pixels: Vec<u8> = (0..1350 * 220).flat_map(|i| [i as u8, 23, 41, 0]).collect();
        Self {
            state: Markup::new(&pixels, 1350, 220, UiLang::Ru, &json!({"Color":"#00DF89"})),
            out: unsafe { std::mem::zeroed() },
            pixels,
        }
    }
    fn send(&mut self, op: u32, x: i32, y: i32, flags: u32, text: &str) {
        let ev = Event {
            op,
            x,
            y,
            flags,
            ..unsafe { std::mem::zeroed() }
        };
        self.out.edit = 0;
        assert!(self.state.input(&ev, text, &mut self.out).unwrap());
        self.state.describe(&mut self.out, op == MOVE);
        if self.out.edit == 0 {
            self.state
                .render
                .update(self.state.editor.doc(), &mut self.pixels)
                .unwrap();
        }
    }
    fn tool(&mut self, slot: i32) {
        self.send(TOOL, slot, 0, 0, "");
    }
    fn drag(&mut self, a: (i32, i32), b: (i32, i32)) {
        self.send(DOWN, a.0, a.1, 0, "");
        if self.out.drawing != 0 {
            self.send(MOVE, (a.0 + b.0) / 2, (a.1 + b.1) / 2, 0, "");
            self.send(UP, b.0, b.1, 0, "");
        }
    }
    fn check_pixels(&self) {
        let painted = self.state.editor.doc().paint().unwrap();
        for (p, q) in self.pixels.chunks_exact(4).zip(painted.pixels()) {
            assert_eq!(p[..3], [q[2], q[1], q[0]]);
        }
    }
}

#[test]
fn markup_keeps_pixel_coordinates_and_editable_layers() {
    let mut c = Capture::new();
    c.tool(2);
    assert_eq!(c.out.props[0].value, 0x00df89);
    c.send(PROPERTY, c.out.props[0].field as i32, 0xff535f, 0, "");
    c.drag((1120, 40), (1270, 120));
    assert_eq!(c.out.bounds, [1120, 40, 1270, 120]);
    assert_eq!(c.out.grip_count, 8);
    let p = (1350 * 40 + 1200) * 4;
    assert_eq!(c.pixels[p..p + 4], [95, 83, 255, 255]);
    c.tool(1);
    c.drag((1190, 40), (1180, 55));
    assert_eq!(c.out.bounds, [1110, 55, 1260, 135]);
    c.drag((1260, 135), (1280, 165));
    assert_eq!(c.out.bounds, [1110, 55, 1280, 165]);
    c.send(KEY, 0, 0, 256 + 90, "");
    c.drag((1185, 55), (1185, 55));
    assert_eq!(c.out.can_redo, 1);
    c.send(KEY, 0, 0, 256 + 89, "");
    c.check_pixels();
    assert_eq!(
        c.state.editor.doc().layers[0].bounds(),
        [1110., 55., 1280., 165.]
    );
    c.tool(5);
    c.send(DOWN, 1150, 190, 0, "");
    c.send(UP, 1250, 170, 2, "");
    assert_eq!(c.out.grip_count, 2);
    assert_eq!(c.out.grips[0][1], c.out.grips[1][1]);
    c.send(REMOVE, 1190, 190, 0, "");
    assert_eq!(c.state.editor.doc().layers.len(), 1);
    c.check_pixels();
}

#[test]
fn inline_text_cancels_or_commits_once_and_edits_existing_layer() {
    let mut c = Capture::new();
    for slot in [7, 8, 12] {
        c.tool(slot);
        c.drag((40, 35), (40, 35));
        assert_eq!(c.out.edit, 1);
        c.send(CANCEL, 0, 0, 0, "");
        assert_eq!((c.out.can_undo, c.out.can_redo), (0, 0));
        c.drag((40, 35), (40, 35));
        c.send(TEXT, 0, 0, 0, "Текст\r\nA");
        assert_eq!(c.state.editor.doc().layers[0].m["Text"], "Текст\nA");
        assert!(c.out.bounds[3] > 80);
        c.tool(1);
        c.send(EDIT, 50, 40, 0, "");
        assert_eq!(c.out.edit, 1);
        c.send(TEXT, 0, 0, 0, "Изменено");
        c.check_pixels();
        for _ in 0..2 {
            c.send(KEY, 0, 0, 256 + 90, "");
        }
        assert!(c.state.editor.doc().layers.is_empty());
        assert_eq!(c.out.can_redo, 1);
        c = Capture::new();
    }
}

#[test]
fn balloon_leaves_a_gutter_and_centers_the_text_block_in_a_tall_box() {
    let mut c = Capture::new();
    c.tool(8);
    c.drag((20, 20), (240, 154));
    c.send(TEXT, 0, 0, 0, "Hello\r\nWorld");
    c.check_pixels();
    let painted = c.state.editor.doc().paint().unwrap();
    let mut ink = Vec::new();
    for (x, y, pixel) in painted.enumerate_pixels() {
        if (24..236).contains(&x) && (24..150).contains(&y) && pixel[1] > 180 {
            ink.push((x, y));
        }
    }
    assert!(!ink.is_empty());
    assert!(ink.iter().all(|&(x, y)| x >= 32 && (50..124).contains(&y)));
}

#[test]
fn gestures_cancel_without_leaving_ghosts_and_clone_uses_source() {
    let mut c = Capture::new();
    c.tool(11);
    c.drag((15, 18), (15, 18));
    assert_eq!(c.out.clone_ready, 1);
    c.drag((800, 40), (850, 70));
    let at = (1350 * 40 + 800) * 4;
    assert_eq!(c.pixels[at], (1350 * 18 + 15) as u8);
    let before = c.pixels.clone();
    c.tool(6);
    c.send(DOWN, 25, 120, 0, "");
    c.send(MOVE, 1290, 90, 0, "");
    c.send(CANCEL, 0, 0, 0, "");
    c.check_pixels();
    assert!(before
        .chunks_exact(4)
        .zip(c.pixels.chunks_exact(4))
        .all(|(p, q)| p[..3] == q[..3]));
    c.tool(9);
    c.drag((1100, 30), (1100, 30));
    c.drag((1200, 30), (1200, 30));
    assert_eq!(c.state.editor.doc().layers[2].m["Number"], 2);
    c.check_pixels();
}

#[test]
fn nested_shapes_crossed_strokes_and_editing_across_tools() {
    let mut c = Capture::new();
    c.tool(2);
    c.drag((20, 20), (480, 170));
    c.drag((60, 60), (230, 105));
    assert_eq!(c.state.editor.doc().layers.len(), 2);
    c.tool(6);
    c.drag((550, 20), (750, 160));
    c.drag((720, 40), (580, 150));
    assert_eq!(c.state.editor.doc().layers.len(), 4);
    c.tool(8);
    c.drag((825, 60), (825, 60));
    c.send(TEXT, 0, 0, 0, "Callout");
    let small = c.out.bounds;
    let size = c
        .out
        .props
        .iter()
        .take(c.out.count as usize)
        .find(|p| p.high == 160)
        .unwrap()
        .field;
    c.send(PROPERTY, size as i32, 56, 0, "");
    assert!(c.out.bounds[2] > small[2] && c.out.bounds[3] > small[3]);
    c.tool(5);
    c.send(EDIT, 840, 70, 0, "");
    assert_eq!((c.out.edit, c.out.tool), (1, 1));
    c.send(TEXT, 0, 0, 0, "New");
    c.tool(3);
    c.send(REMOVE, 60, 65, 0, "");
    assert_eq!(c.state.editor.doc().layers.len(), 4);
    c.check_pixels();
}

#[test]
fn empty_click_and_canceled_move_leave_redo_intact() {
    let mut c = Capture::new();
    for slot in [2, 3, 4, 5, 14, 15, 16, 17, 18, 19] {
        c.tool(slot);
        c.drag((110, 125), (110, 125));
        assert!(c.state.editor.doc().layers.is_empty());
        assert_eq!(c.out.can_undo, 0);
    }
    c.tool(2);
    c.drag((80, 30), (380, 150));
    c.drag((670, 30), (800, 150));
    c.send(KEY, 0, 0, 256 + 90, "");
    c.tool(1);
    c.send(DOWN, 110, 30, 0, "");
    c.send(CANCEL, 0, 0, 0, "");
    c.send(KEY, 0, 0, 256 + 89, "");
    assert_eq!(c.state.editor.doc().layers.len(), 2);
    c.check_pixels();
}
