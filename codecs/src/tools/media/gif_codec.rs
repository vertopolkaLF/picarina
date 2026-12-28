//! GIF block parser, lossless trimmer, frame compositor, and encoder in straight RGBA.

use super::*;
use gif::{ColorOutput, DecodeOptions, DisposalMethod, Encoder, Frame as GifFrame, Repeat};
use std::io::Read;

#[derive(Clone, Debug)]
pub(super) struct FrameInfo {
    pub offset: usize,
    pub end: usize,
    pub left: u16,
    pub top: u16,
    pub w: u16,
    pub h: u16,
    pub delay: u32,
    pub disposal: u8,
    pub transparent: bool,
}

pub(super) struct ParsedGif {
    pub bytes: Vec<u8>,
    pub width: u16,
    pub height: u16,
    pub header_end: usize,
    pub loop_start: usize,
    pub loop_size: usize,
    pub frames: Vec<FrameInfo>,
}

impl ParsedGif {
    pub fn repeat_count(&self) -> u16 {
        if self.loop_size >= 19 {
            u16::from(self.bytes[self.loop_start + 16])
                | (u16::from(self.bytes[self.loop_start + 17]) << 8)
        } else {
            0
        }
    }
}

fn u16_le(b: &[u8], i: usize) -> u16 {
    u16::from_le_bytes([b[i], b[i + 1]])
}

fn table_size(flags: u8) -> usize {
    if (flags & 0x80) == 0 {
        0
    } else {
        3 * (2usize << (flags & 7))
    }
}

fn skip_sub_blocks(bytes: &[u8], start: usize) -> Res<usize> {
    let lang = ui_lang();
    let mut i = start;
    while i < bytes.len() && bytes[i] != 0 {
        i = i
            .checked_add(usize::from(bytes[i]) + 1)
            .ok_or_else(|| tr_media_gif_error_truncated(lang).to_string())?;
    }
    if i >= bytes.len() {
        return Err(tr_media_gif_error_truncated(lang).into());
    }
    Ok(i + 1)
}

pub(super) fn parse_gif(bytes: Vec<u8>) -> Res<ParsedGif> {
    let lang = ui_lang();
    if bytes.len() < 14 || &bytes[0..3] != b"GIF" {
        return Err(tr_media_gif_error_invalid(lang).into());
    }
    let width = u16_le(&bytes, 6);
    let height = u16_le(&bytes, 8);
    validate_image_size(u32::from(width), u32::from(height))?;
    let gct_size = table_size(bytes[10]);
    let header_end = 13 + gct_size;
    if header_end > bytes.len() {
        return Err(tr_media_gif_error_truncated(lang).into());
    }

    let mut loop_start = 0usize;
    let mut loop_size = 0usize;
    let mut frames = Vec::new();
    let mut pos = header_end;
    let mut pending: Option<FrameInfo> = None;

    while pos < bytes.len() && bytes[pos] != 0x3b {
        if bytes[pos] == 0x21 && pos + 2 < bytes.len() {
            let end = skip_sub_blocks(&bytes, pos + 2)?;
            if bytes[pos + 1] == 0xf9 && bytes[pos + 2] == 4 && pos + 7 < bytes.len() {
                let packed = bytes[pos + 3];
                pending = Some(FrameInfo {
                    offset: pos,
                    end: 0,
                    left: 0,
                    top: 0,
                    w: 0,
                    h: 0,
                    delay: (10 * u32::from(u16_le(&bytes, pos + 4))).max(20),
                    disposal: (packed >> 2) & 7,
                    transparent: (packed & 1) != 0,
                });
            }
            if bytes[pos + 1] == 0xff && end - pos > 16 && bytes[pos + 2] == 11 {
                let app = &bytes[pos + 3..pos + 14];
                if app == b"NETSCAPE2.0" || app == b"ANIMEXTS1.0" {
                    loop_start = pos;
                    loop_size = end - pos;
                }
            }
            pos = end;
            continue;
        }
        if bytes[pos] != 0x2c || pos + 11 > bytes.len() {
            return Err(tr_media_gif_error_invalid_descriptor(lang).into());
        }
        let mut f = pending.take().unwrap_or(FrameInfo {
            offset: pos,
            end: 0,
            left: 0,
            top: 0,
            w: 0,
            h: 0,
            delay: 100,
            disposal: 0,
            transparent: false,
        });
        f.left = u16_le(&bytes, pos + 1);
        f.top = u16_le(&bytes, pos + 3);
        f.w = u16_le(&bytes, pos + 5);
        f.h = u16_le(&bytes, pos + 7);
        if u32::from(f.left) + u32::from(f.w) > u32::from(width)
            || u32::from(f.top) + u32::from(f.h) > u32::from(height)
            || f.w == 0
            || f.h == 0
        {
            return Err(tr_media_gif_error_invalid_frame_dimensions(lang).into());
        }
        let img_packed = bytes[pos + 9];
        let lzw_pos = pos + 10 + table_size(img_packed);
        if lzw_pos >= bytes.len() || bytes[lzw_pos] < 2 || bytes[lzw_pos] > 8 {
            return Err(tr_media_gif_error_invalid_code_size(lang).into());
        }
        f.end = skip_sub_blocks(&bytes, lzw_pos + 1)?;
        pos = f.end;
        frames.push(f);
        if frames.len() > 20_000 {
            return Err(tr_media_gif_error_too_many_frames(lang).into());
        }
    }

    if frames.is_empty() {
        return Err(tr_media_gif_error_cannot_decode_frames(lang).into());
    }

    Ok(ParsedGif {
        bytes,
        width,
        height,
        header_end,
        loop_start,
        loop_size,
        frames,
    })
}

/// Composite a single indexed GIF frame in straight RGBA onto `before` and write visible frame to `visible`.
pub(super) fn composite_frame(
    gif: &ParsedGif,
    index: usize,
    before: &mut [u8],
    visible: &mut [u8],
) -> Res<()> {
    let lang = ui_lang();
    let decode_err = || tr_media_gif_error_unable_decode_frame(lang).to_string();
    let f = gif
        .frames
        .get(index)
        .ok_or_else(|| tr_media_gif_error_frame_index_out_of_range(lang).to_string())?;
    let header = gif.header_end;
    if header > f.offset || f.offset >= f.end || f.end > gif.bytes.len() {
        return Err(decode_err());
    }
    let stream = gif.bytes[..header]
        .chain(&gif.bytes[f.offset..f.end])
        .chain(&[0x3b][..]);
    let mut options = DecodeOptions::new();
    options.set_color_output(ColorOutput::RGBA);
    options.check_frame_consistency(true);
    let mut decoder = options.read_info(stream).map_err(|_| decode_err())?;
    let w = decoder.width();
    let h = decoder.height();
    let expected = validate_image_size(u32::from(w), u32::from(h))?;
    if before.len() != expected || visible.len() != expected {
        return Err(decode_err());
    }
    let frame = decoder
        .read_next_frame()
        .map_err(|_| decode_err())?
        .ok_or_else(decode_err)?;
    let stride = usize::from(w) * 4;
    let line = usize::from(frame.width) * 4;
    if line == 0 {
        return Err(decode_err());
    }
    visible.copy_from_slice(before);
    for (y, src) in frame.buffer.chunks_exact(line).enumerate() {
        let offset = (y + usize::from(frame.top)) * stride + usize::from(frame.left) * 4;
        let dst = visible
            .get_mut(offset..offset + line)
            .ok_or_else(decode_err)?;
        for (target, px) in dst.chunks_exact_mut(4).zip(src.chunks_exact(4)) {
            if px[3] != 0 {
                target.copy_from_slice(&[px[0], px[1], px[2], 255]);
            }
        }
        match frame.dispose {
            DisposalMethod::Previous => (),
            DisposalMethod::Background => before[offset..offset + line].fill(0),
            _ => before[offset..offset + line].copy_from_slice(dst),
        }
    }
    Ok(())
}

pub(super) struct GifSequence {
    parsed: ParsedGif,
    canvas: Vec<u8>,
    cursor: usize,
    initialized: bool,
}

impl GifSequence {
    pub fn new(bytes: Vec<u8>) -> Res<Self> {
        let parsed = parse_gif(bytes)?;
        let len = usize::from(parsed.width) * usize::from(parsed.height) * 4;
        Ok(Self {
            parsed,
            canvas: vec![0u8; len],
            cursor: 0,
            initialized: false,
        })
    }

    pub fn width(&self) -> u32 {
        u32::from(self.parsed.width)
    }

    pub fn height(&self) -> u32 {
        u32::from(self.parsed.height)
    }

    pub fn frames(&self) -> &[FrameInfo] {
        &self.parsed.frames
    }

    pub fn independent(&self, start: usize) -> bool {
        if start == 0 {
            return true;
        }
        let Some(f) = self.parsed.frames.get(start) else {
            return false;
        };
        // Restore-to-previous may expose pixels from before the cut even
        // when the first selected frame itself covers the entire canvas.
        f.disposal != DisposalMethod::Previous as u8
            && !f.transparent
            && f.left == 0
            && f.top == 0
            && f.w == self.parsed.width
            && f.h == self.parsed.height
    }

    pub fn trim(&self, first: usize, last: usize) -> Res<Vec<u8>> {
        let lang = ui_lang();
        if first > last || last >= self.parsed.frames.len() {
            return Err(tr_media_gif_error_frame_range_out_of_bounds(lang).into());
        }
        if !self.independent(first) {
            return Err(tr_media_gif_error_dependent_first_frame(lang).into());
        }
        let mut out = Vec::new();
        out.extend_from_slice(&self.parsed.bytes[..self.parsed.header_end]);
        if self.parsed.loop_size > 0 {
            out.extend_from_slice(
                &self.parsed.bytes
                    [self.parsed.loop_start..self.parsed.loop_start + self.parsed.loop_size],
            );
        }
        for f in &self.parsed.frames[first..=last] {
            out.extend_from_slice(&self.parsed.bytes[f.offset..f.end]);
        }
        out.push(0x3b);
        Ok(out)
    }

    pub fn at(&mut self, index: usize) -> Res<RgbaImage> {
        let lang = ui_lang();
        if index >= self.parsed.frames.len() {
            return Err(tr_media_gif_error_frame_index_out_of_bounds(lang).into());
        }
        if !self.initialized || index < self.cursor {
            self.canvas.fill(0);
            self.cursor = 0;
            self.initialized = true;
        }
        let mut visible = vec![0u8; self.canvas.len()];
        while self.cursor <= index {
            composite_frame(&self.parsed, self.cursor, &mut self.canvas, &mut visible)?;
            if self.cursor == index {
                self.cursor += 1;
                return RgbaImage::from_raw(self.width(), self.height(), visible)
                    .ok_or_else(|| tr_media_gif_error_unable_decode_frame(lang).to_string());
            }
            self.cursor += 1;
        }
        Err(tr_media_gif_error_unable_decode_frame(lang).into())
    }

    pub fn reencode(&mut self, first: usize, last: usize) -> Res<Vec<u8>> {
        let lang = ui_lang();
        if first > last || last >= self.parsed.frames.len() {
            return Err(tr_media_gif_error_frame_range_out_of_bounds(lang).into());
        }
        let count = last - first + 1;
        if u64::from(self.width()) * u64::from(self.height()) * count as u64 > 128 * 1024 * 1024 {
            return Err(tr_media_gif_error_long_clip_reencode(lang).into());
        }
        let mut owned = Vec::with_capacity(count);
        for i in first..=last {
            owned.push(self.at(i)?);
        }
        let delays: Vec<u32> = self.parsed.frames[first..=last]
            .iter()
            .map(|f| f.delay)
            .collect();
        let refs: Vec<&RgbaImage> = owned.iter().collect();
        encode_gif(
            &refs,
            100,
            self.parsed.loop_size > 0,
            Some(&delays),
            self.parsed.repeat_count(),
            false,
        )
    }
}

pub(super) fn animation(
    frames: &[&RgbaImage],
    delay_ms: u32,
    loop_anim: bool,
    delays: Option<&[u32]>,
    repetitions: u16,
) -> Res<Vec<u8>> {
    if frames.len() < 2 {
        return Err(tr_media_error_select_at_least_two_images(ui_lang()).into());
    }
    encode_gif(frames, delay_ms, loop_anim, delays, repetitions, true)
}

pub(super) fn encode_gif(
    frames: &[&RgbaImage],
    delay_ms: u32,
    loop_anim: bool,
    delays: Option<&[u32]>,
    repetitions: u16,
    flatten_white: bool,
) -> Res<Vec<u8>> {
    let lang = ui_lang();
    let encode_err = || tr_media_gif_error_unable_encode(lang).to_string();
    if frames.is_empty() || frames.len() > 20_000 {
        return Err(tr_media_gif_error_choose_frames_limit(lang).into());
    }
    let width = frames.iter().map(|f| f.width()).max().unwrap_or(0);
    let height = frames.iter().map(|f| f.height()).max().unwrap_or(0);
    let len = validate_image_size(width, height)?;
    if (len as u64).saturating_mul(frames.len() as u64) > 512 * 1024 * 1024 {
        return Err(tr_media_gif_error_fewer_frames_or_smaller(lang).into());
    }
    let w = u16::try_from(width)
        .map_err(|_| tr_media_gif_error_dimensions_exceed(lang).to_string())?;
    let h = u16::try_from(height)
        .map_err(|_| tr_media_gif_error_dimensions_exceed(lang).to_string())?;

    let mut encoder = Encoder::new(Vec::new(), w, h, &[]).map_err(|_| encode_err())?;
    if loop_anim {
        let rep = if repetitions == 0 {
            Repeat::Infinite
        } else {
            Repeat::Finite(repetitions)
        };
        encoder.set_repeat(rep).map_err(|_| encode_err())?;
    }

    let mut canvas = vec![0u8; len];
    for (idx, f) in frames.iter().enumerate() {
        let fw = f.width() as usize;
        let fh = f.height() as usize;
        let src = f.as_raw();
        let left = (width as usize - fw) / 2;
        let top = (height as usize - fh) / 2;
        canvas.fill(if flatten_white { 255 } else { 0 });
        for (y, row) in src.chunks_exact(fw * 4).enumerate() {
            let offset = ((top + y) * width as usize + left) * 4;
            for (out, px) in canvas[offset..offset + row.len()]
                .chunks_exact_mut(4)
                .zip(row.chunks_exact(4))
            {
                if flatten_white {
                    let a = u16::from(px[3]);
                    let inv = 255 - a;
                    out[0] = ((u16::from(px[0]) * a + 255 * inv + 127) / 255) as u8;
                    out[1] = ((u16::from(px[1]) * a + 255 * inv + 127) / 255) as u8;
                    out[2] = ((u16::from(px[2]) * a + 255 * inv + 127) / 255) as u8;
                    out[3] = 255;
                } else if px[3] >= 128 {
                    out.copy_from_slice(&[px[0], px[1], px[2], 255]);
                }
            }
        }
        let ms = delays.and_then(|d| d.get(idx).copied()).unwrap_or(delay_ms);
        let mut frame = GifFrame::from_rgba_speed(w, h, &mut canvas, 10);
        frame.delay = ((f64::from(ms) / 10.0).round() as u32).clamp(2, 65535) as u16;
        frame.dispose = DisposalMethod::Background;
        encoder.write_frame(&frame).map_err(|_| encode_err())?;
    }
    encoder.into_inner().map_err(|_| encode_err())
}
