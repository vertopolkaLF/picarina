// Each result is a NUL-terminated UTF-16 string. Never return a partial payload.
#[no_mangle]
pub unsafe extern "C" fn pp_qr(
    gray: *const u8,
    w: u32,
    h: u32,
    output: *mut u16,
    capacity: usize,
) -> i32 {
    if gray.is_null()
        || output.is_null()
        || !(8..=4096).contains(&w)
        || !(8..=4096).contains(&h)
        || capacity > 65536
    {
        return -1;
    }
    std::panic::catch_unwind(|| {
        let (w, h) = (w as usize, h as usize);
        let src = std::slice::from_raw_parts(gray, w * h);
        let dst = std::slice::from_raw_parts_mut(output, capacity);
        let mut used = 0;
        let mut count = 0;
        for invert in [0, 255] {
            let mut img =
                rqrr::PreparedImage::prepare_from_greyscale(w, h, |x, y| src[y * w + x] ^ invert);
            for grid in img.detect_grids() {
                let Ok((_, text)) = grid.decode() else {
                    continue;
                };
                if text.is_empty() || text.contains('\0') {
                    continue;
                }
                let len = text.encode_utf16().count() + 1;
                if used + len > capacity {
                    break;
                }
                for ch in text.encode_utf16().chain([0]) {
                    dst[used] = ch;
                    used += 1;
                }
                count += 1;
            }
            if count > 0 {
                break;
            }
        }
        count
    })
    .unwrap_or(-1)
}

/// Encode just the QR matrix. The caller chooses the integer module size and
/// adds the four-module quiet zone, so copying and saving stay pixel-perfect.
///
/// # Safety
/// Input is len bytes of UTF-8, and output is a separate 177*177 byte buffer.
#[no_mangle]
pub unsafe extern "C" fn pp_qr_make(
    input: *const u8,
    len: usize,
    level: u32,
    output: *mut u8,
    capacity: usize,
) -> i32 {
    use qrcodegen::{QrCode, QrCodeEcc::*};
    if input.is_null() || output.is_null() || !(1..=7089).contains(&len) || capacity != 177 * 177 {
        return 0;
    }
    std::panic::catch_unwind(|| {
        let text = std::str::from_utf8(std::slice::from_raw_parts(input, len)).ok()?;
        let ecc = *[Low, Medium, Quartile, High].get(level as usize)?;
        let code = QrCode::encode_text(text, ecc).ok()?;
        let size = code.size();
        let dst = std::slice::from_raw_parts_mut(output, capacity);
        for y in 0..size {
            for x in 0..size {
                dst[(y * size + x) as usize] = u8::from(code.get_module(x, y));
            }
        }
        Some(size)
    })
    .ok()
    .flatten()
    .unwrap_or(0)
}

#[test]
fn qr_round_trip() {
    let text = "Picarina 42";
    let mut bits = [0; 177 * 177];
    for level in 0..4 {
        let n = unsafe {
            pp_qr_make(
                text.as_ptr(),
                text.len(),
                level,
                bits.as_mut_ptr(),
                bits.len(),
            )
        };
        assert!(n >= 21);
        let side = (n + 8) * 6;
        let mut gray = vec![255; (side * side) as usize];
        for y in 0..n * 6 {
            for x in 0..n * 6 {
                gray[((y + 24) * side + x + 24) as usize] =
                    255 - bits[(y / 6 * n + x / 6) as usize] * 255;
            }
        }
        let mut result = [0; 256];
        assert_eq!(
            unsafe {
                pp_qr(
                    gray.as_ptr(),
                    side as u32,
                    side as u32,
                    result.as_mut_ptr(),
                    result.len(),
                )
            },
            1
        );
        assert_eq!(String::from_utf16(&result[..text.len()]).unwrap(), text);
    }
}
