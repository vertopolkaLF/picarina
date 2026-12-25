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
