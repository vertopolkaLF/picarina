//! Headless checks for the worker. The video fixture contains no audio.
use super::{
    gif_codec::{encode_gif, parse_gif, GifSequence},
    player::Player,
    RgbaImage,
};
use std::time::{Duration, Instant};
#[test]
fn gif_alpha_delay_loop_and_trim() {
    let a = RgbaImage::from_pixel(32, 16, image::Rgba([20, 40, 210, 255]));
    let mut b = RgbaImage::from_pixel(32, 16, image::Rgba([233, 32, 9, 255]));
    b[(3, 4)] = image::Rgba([0; 4]);
    let gif = encode_gif(&[&a, &b, &a], 70, true, Some(&[80, 110, 180]), 3, false).unwrap();
    let meta = parse_gif(gif.clone()).unwrap();
    assert_eq!(meta.repeat_count(), 3);
    assert_eq!(
        meta.frames.iter().map(|f| f.delay).collect::<Vec<_>>(),
        [80, 110, 180]
    );
    let mut seq = GifSequence::new(gif).unwrap();
    assert_eq!(seq.at(1).unwrap()[(6, 6)][0], 233);
    assert_eq!(seq.at(0).unwrap(), a);
    let cropped = seq.trim(0, 1).unwrap();
    assert_eq!(parse_gif(cropped).unwrap().frames.len(), 2);
    let reencoded = seq.reencode(0, 1).unwrap();
    let parsed = parse_gif(reencoded).unwrap();
    assert_eq!(parsed.repeat_count(), 3);
    assert_eq!(parsed.frames[1].delay, 110);
}
#[test]
fn silent_video_playback() {
    let Ok(file) = std::env::var("PICARINA_SILENT_TEST") else {
        return;
    };
    let mut player = Player::new(file.into(), None);
    let until = Instant::now() + Duration::from_secs(6);
    loop {
        let (m, frame) = player.model_and_frame();
        if frame.width() == 160 && frame.height() == 96 && frame[(10, 10)][0] > 180 {
            break;
        }
        assert!(
            Instant::now() < until,
            "No first frame. {} {:?}",
            m,
            frame.dimensions()
        );
        std::thread::sleep(Duration::from_millis(40));
    }
    player.act(51);
    player.act(54);
    player.act(55);
    let (model, _) = player.model_and_frame();
    assert_eq!(model["video"]["full"], true);
    assert_eq!(model["video"]["muted"], true);
    player.act(9000);
    loop {
        let (m, frame) = player.model_and_frame();
        if frame[(10, 10)][2] > 180 {
            break;
        }
        assert!(
            Instant::now() < until,
            "Did not seek to second scene. {}",
            m
        );
        std::thread::sleep(Duration::from_millis(40));
    }
}

#[test]
fn frame_disposal_preserves_previous_and_clears_only_patch() {
    use gif::{DisposalMethod, Encoder, Frame};
    for disposal in [
        DisposalMethod::Previous,
        DisposalMethod::Background,
        DisposalMethod::Keep,
    ] {
        let mut encoder = Encoder::new(Vec::new(), 3, 1, &[]).unwrap();
        let mut frame = Frame::from_rgba(1, 1, &mut [255, 0, 0, 255]);
        frame.left = 1;
        frame.dispose = disposal;
        encoder.write_frame(&frame).unwrap();
        let bytes = encoder.into_inner().unwrap();
        let mut prior = [42; 12];
        let mut visible = [0; 12];
        let parsed = parse_gif(bytes).unwrap();
        super::gif_codec::composite_frame(&parsed, 0, &mut prior, &mut visible).unwrap();
        assert_eq!(&visible[4..8], &[255, 0, 0, 255]);
        assert_eq!(&prior[..4], &[42; 4]);
        assert_eq!(&prior[8..], &[42; 4]);
        let expected = match disposal {
            DisposalMethod::Previous => [42; 4],
            DisposalMethod::Background => [0; 4],
            _ => [255, 0, 0, 255],
        };
        assert_eq!(&prior[4..8], &expected);
    }
}
