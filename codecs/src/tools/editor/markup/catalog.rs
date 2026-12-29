use super::*;
use resvg::{tiny_skia, usvg};

// A process-lifetime mask has a stable address in the native paint atlas.
// Both languages use the same SVG paths, shortcuts and captions as Studio.
#[repr(C)]
pub struct Button {
    pub(super) key: u32,
    pub(super) numpad: u32,
    pub(super) label: [u16; 64],
    pub(super) mask: [u8; 48 * 48],
}

fn render_icon(name: &str, side: u32) -> tiny_skia::Pixmap {
    let svg = format!(
        r#"<svg xmlns="http://www.w3.org/2000/svg" width="48" height="48" viewBox="0 0 24 24"><path d="{}"/></svg>"#,
        icon(name)
    );
    let tree = usvg::Tree::from_str(&svg, &usvg::Options::default()).expect("Studio icon");
    let mut image = tiny_skia::Pixmap::new(side, side).unwrap();
    let scale = side as f32 / 48.;
    resvg::render(
        &tree,
        tiny_skia::Transform::from_scale(scale, scale),
        &mut image.as_mut(),
    );
    image
}

// The normal toolbar fits the native 48px atlas. Allocate larger masks
// lazily, shared across languages and independent of the button tint.
#[no_mangle]
pub extern "C" fn pp_markup_large_icon(index: u32, side: u32) -> *const u8 {
    static LARGE: [[OnceLock<Vec<u8>>; 20]; 2] = [const { [const { OnceLock::new() }; 20] }; 2];
    let level = match side {
        96 => 0,
        192 => 1,
        _ => return ptr::null(),
    };
    let Some(slot) = LARGE[level].get(index as usize) else {
        return ptr::null();
    };
    catch_unwind(|| {
        slot.get_or_init(|| {
            let name = if index == 0 {
                "fullscreen"
            } else {
                TOOLS[index as usize - 1].icon
            };
            render_icon(name, side)
                .data()
                .chunks_exact(4)
                .map(|p| p[3])
                .collect()
        })
        .as_ptr()
    })
    .unwrap_or(ptr::null())
}

fn button(name: &str, title: &str, key: u32, numpad: u32) -> Button {
    let image = render_icon(name, 48);
    Button {
        key,
        numpad,
        label: wide(title),
        mask: std::array::from_fn(|i| image.data()[4 * i + 3]),
    }
}

fn buttons(lang: UiLang) -> Vec<Button> {
    let mut items = vec![button(
        "fullscreen",
        tr_capture_overlay_select_area(lang),
        9,
        0x60,
    )];
    for (index, tool) in TOOLS[..=18].iter().enumerate() {
        // ShareX uses D for Clone. X remains an alias in capture.
        let key = if tool.id == "Clone" {
            b'D' as u32
        } else {
            tool.key
        };
        let numpad = match index {
            1 => 1,
            2 => 2,
            5 => 3,
            3 => 4,
            4 => 5,
            6 => 6,
            8 => 7,
            15 => 8,
            16 => 9,
            _ => 0,
        };
        items.push(button(
            tool.icon,
            tool_label(lang, index),
            key,
            if numpad == 0 { 0 } else { 0x60 + numpad },
        ));
    }
    for (glyph, label) in [
        ("back", tr_editor_bar_undo(lang)),
        ("forward", tr_editor_bar_redo(lang)),
        ("delete", tr_editor_layer_delete(lang)),
        ("minimize", ""),
        ("add", ""),
        ("drag_handle", ""),
        ("check", ""),
    ] {
        items.push(button(glyph, label, 0, 0));
    }
    items
}

#[no_mangle]
pub extern "C" fn pp_markup_tools(
    russian: u32,
    size: usize,
    count: usize,
    colors: *mut u32,
) -> *const Button {
    static CATALOGS: [OnceLock<Vec<Button>>; 2] = [const { OnceLock::new() }; 2];
    if size != size_of::<Button>() || colors.is_null() {
        return ptr::null();
    }
    catch_unwind(|| {
        let ru = russian != 0;
        let tools =
            CATALOGS[ru as usize].get_or_init(|| buttons(if ru { UiLang::Ru } else { UiLang::En }));
        if tools.len() != count {
            return ptr::null();
        }
        // The native caller provides a seven-element array, copied once at initialization.
        unsafe { ptr::copy_nonoverlapping(ui::SWATCHES.as_ptr(), colors, ui::SWATCHES.len()) };
        tools.as_ptr()
    })
    .unwrap_or(ptr::null())
}
