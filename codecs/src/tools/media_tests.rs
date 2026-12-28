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
fn player_reports_invalid_gif_without_suggesting_video_conversion() {
    let path = std::env::temp_dir().join(format!("picarina-{}.GIF", super::unique_token()));
    std::fs::write(&path, b"invalid").unwrap();
    let player = Player::new(path.clone(), None);
    let until = Instant::now() + Duration::from_secs(5);
    let expected = super::tr_media_gif_error_invalid(super::ui_lang());
    let info = loop {
        let (model, _) = player.model_and_frame();
        let info = &model["video"]["info"];
        if info == expected || Instant::now() >= until {
            break info.clone();
        }
        std::thread::sleep(Duration::from_millis(10));
    };
    drop(player);
    std::fs::remove_file(path).unwrap();
    assert_eq!(info, expected);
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
fn gif_restore_previous_needs_pixels_from_before_the_cut() {
    use gif::{DisposalMethod, Encoder, Frame};
    let mut encoder = Encoder::new(Vec::new(), 2, 1, &[]).unwrap();
    let mut frame = Frame::from_rgba(2, 1, &mut [255, 0, 0, 255, 255, 0, 0, 255]);
    frame.dispose = DisposalMethod::Keep;
    encoder.write_frame(&frame).unwrap();
    let mut full = Frame::from_rgba(2, 1, &mut [0, 255, 0, 255, 0, 255, 0, 255]);
    full.dispose = DisposalMethod::Previous;
    encoder.write_frame(&full).unwrap();
    let patch = Frame::from_rgba(1, 1, &mut [0, 0, 255, 255]);
    encoder.write_frame(&patch).unwrap();
    let mut seq = GifSequence::new(encoder.into_inner().unwrap()).unwrap();
    assert!(!seq.independent(1));
    assert!(seq.trim(1, 2).is_err());
    let mut cropped = GifSequence::new(seq.reencode(1, 2).unwrap()).unwrap();
    let last = cropped.at(1).unwrap();
    assert_eq!(last[(0, 0)].0, [0, 0, 255, 255]);
    assert_eq!(last[(1, 0)].0, [255, 0, 0, 255]);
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

#[test]
fn media_localization_en_ru_and_plurals() {
    use crate::localized::*;
    use std::path::Path;

    // File filters keep technical glob patterns intact across locales.
    let vf_en = super::videos_filter(UiLang::En);
    let vf_ru = super::videos_filter(UiLang::Ru);
    assert!(vf_en.starts_with("Video and animation|*.mp4;"));
    assert!(vf_en.ends_with("|All files|*.*"));
    assert!(vf_ru.starts_with("Видео и анимация|*.mp4;"));
    assert!(vf_ru.ends_with("|Все файлы|*.*"));

    let if_en = super::image_filter(UiLang::En);
    let if_ru = super::image_filter(UiLang::Ru);
    assert!(if_en.starts_with("Images|*.png;"));
    assert!(if_ru.starts_with("Изображения|*.png;"));

    // Multi-argument parameter ordering verified with distinct values.
    assert_eq!(
        super::parse_number_lang("bad", 20, 600_000, UiLang::En).unwrap_err(),
        "Enter a number from 20 to 600000."
    );
    assert_eq!(
        super::parse_number_lang("bad", 20, 600_000, UiLang::Ru).unwrap_err(),
        "Введите число от 20 до 600000."
    );
    assert_eq!(
        tr_media_sheet_dimensions_px(UiLang::En, "1080", "1920"),
        "1920 \u{00D7} 1080 px"
    );
    assert_eq!(
        tr_media_sheet_dimensions_px(UiLang::Ru, "1080", "1920"),
        "1920 \u{00D7} 1080 пикс."
    );
    assert_eq!(
        tr_media_player_info(UiLang::En, "59.94", "1080", "1920"),
        "1920 x 1080 px     59.94 fps"
    );
    assert_eq!(
        tr_media_player_info(UiLang::Ru, "59.94", "1080", "1920"),
        "1920 x 1080 пикс.     59.94 кадр/с"
    );
    assert_eq!(
        tr_media_gif_trim_frame_position(UiLang::En, "3", "1.25", "18"),
        "Frame 3 / 18      1.25 s"
    );
    assert_eq!(
        tr_media_gif_trim_frame_position(UiLang::Ru, "3", "1.25", "18"),
        "Кадр 3 / 18      1.25 с"
    );
    assert_eq!(
        tr_media_sheet_reading_frame(UiLang::Ru, "4", "12"),
        "Чтение кадра 4 из 12"
    );
    assert_eq!(
        tr_media_record_error_preserved_at(UiLang::Ru, "err1", "C:\\clip.mp4"),
        "err1\nЗапись сохранена по пути C:\\clip.mp4"
    );
    assert_eq!(
        tr_media_record_error_segments_remain(UiLang::Ru, "err2", "C:\\tmp"),
        "err2\nЗаписанные фрагменты остались в папке C:\\tmp"
    );

    // Plural rules for contact sheet metadata across boundary values.
    let expected_ru = [
        (0u32, "кадров"),
        (1, "кадр"),
        (2, "кадра"),
        (4, "кадра"),
        (5, "кадров"),
        (11, "кадров"),
        (12, "кадров"),
        (14, "кадров"),
        (21, "кадр"),
        (22, "кадра"),
        (25, "кадров"),
        (101, "кадр"),
        (111, "кадров"),
        (112, "кадров"),
    ];
    for (n, word) in expected_ru {
        let ru = tr_media_sheet_metadata(UiLang::Ru, n, "demo.mp4", "4.20");
        assert_eq!(ru, format!("demo.mp4     4.20 МБ     {n} {word}"));
        let en = tr_media_sheet_metadata(UiLang::En, n, "demo.mp4", "4.20");
        let en_word = if n == 1 { "frame" } else { "frames" };
        assert_eq!(en, format!("demo.mp4     4.20 MB     {n} {en_word}"));
    }

    // Clot MP4 failure composition in EN and RU.
    let clot_en = super::record::clot::format_failure(UiLang::En, -2147467259, 2, 32, true);
    assert_eq!(
        clot_en,
        "MP4 recording failed (0x80004005). Check microphone access and the selected input. HEVC needs a compatible encoder. Try H.264. The selected window must support Windows Graphics Capture."
    );
    let clot_ru = super::record::clot::format_failure(UiLang::Ru, -2147467259, 2, 32, true);
    assert_eq!(
        clot_ru,
        "Не удалось записать MP4 (0x80004005). Проверьте доступ к микрофону и выбранный источник. Для HEVC нужен совместимый кодировщик. Попробуйте H.264. Выбранное окно должно поддерживать Windows Graphics Capture."
    );

    // Recording result card keeps protocol tags ("card", "MP4"/"GIF") unchanged while localizing verb.
    use super::record::{recording_card_lang, RecordingAction};
    let card_en = recording_card_lang(Path::new("clip.mp4"), false, RecordingAction::Save, false, UiLang::En);
    assert_eq!(card_en["kind"], "card");
    assert_eq!(card_en["recording"], "MP4");
    assert_eq!(card_en["verb"], "Saved");
    let card_ru = recording_card_lang(Path::new("clip.gif"), true, RecordingAction::Save, false, UiLang::Ru);
    assert_eq!(card_ru["kind"], "card");
    assert_eq!(card_ru["recording"], "GIF");
    assert_eq!(card_ru["verb"], "Сохранено");

    // Convert dialog & encoder labels preserve technical codecs and localize UI labels.
    assert_eq!(
        super::ffmpeg::encoder_label(&super::ffmpeg::ENCODERS[0], UiLang::Ru),
        "H.264  \u{00B7}  MP4"
    );
    assert_eq!(
        super::ffmpeg::encoder_label(&super::ffmpeg::ENCODERS[7], UiLang::Ru),
        "Анимированный GIF"
    );
    assert_eq!(
        super::ffmpeg::encoder_label(&super::ffmpeg::ENCODERS[8], UiLang::Ru),
        "Анимированный WebP"
    );
    assert_eq!(
        super::ffmpeg::encoder_label(&super::ffmpeg::ENCODERS[9], UiLang::Ru),
        "Анимированный PNG"
    );
    let conv_ru = super::convert::convert_model(
        UiLang::Ru,
        "sample.mp4",
        7,
        0,
        "20",
        "4000",
        "12",
        "0",
        "0",
        "0",
        false,
        true,
        "",
    );
    assert_eq!(conv_ru["kind"], "dialog");
    assert_eq!(conv_ru["title"], "Конвертация видео");
    assert_eq!(conv_ru["buttons"][0], "Отмена");
    assert_eq!(conv_ru["buttons"][1], "Сохранить как");
    assert_eq!(conv_ru["fields"][1]["label"], "Кодировщик видео");
    assert_eq!(conv_ru["fields"][1]["choices"][7], "Анимированный GIF");
    assert_eq!(
        conv_ru["fields"][6]["label"],
        "В анимации нет звука. Параметр FPS задаёт частоту кадров воспроизведения."
    );

    // Before / after dialog model in EN and RU.
    let ba_en = super::before_after_model(UiLang::En, "800", true, "");
    assert_eq!(ba_en["title"], "Before / after GIF");
    assert_eq!(ba_en["buttons"][1], "Save as");
    let ba_ru = super::before_after_model(UiLang::Ru, "800", true, "");
    assert_eq!(ba_ru["title"], "GIF до и после");
    assert_eq!(ba_ru["fields"][0]["label"], "Задержка кадра");
    assert_eq!(ba_ru["fields"][0]["suffix"], " мс");
    assert_eq!(ba_en["fields"][0]["suffix"], " ms");
    for model in [&ba_en, &ba_ru] {
        assert_eq!(model["fields"][0]["numeric"], true);
        assert_eq!(model["fields"][0]["value"], "800");
        assert_eq!(model["fields"][0]["step"], 10);
    }
    assert_eq!(ba_ru["buttons"][0], "Отмена");
    assert_eq!(ba_ru["buttons"][1], "Сохранить как");

    // SessionState initial & finishing statuses in EN and RU.
    let ss_ru = super::record::SessionState::new_with_lang(UiLang::Ru);
    assert_eq!(tr_media_record_status_preparing(UiLang::Ru), "Подготовка");
    assert_eq!(tr_media_record_status_recording(UiLang::Ru, "00:00:05"), "Запись   00:00:05");
    assert_eq!(tr_media_record_status_paused(UiLang::Ru, "00:00:05"), "Пауза   00:00:05");
    assert_eq!(tr_media_record_status_starting_in(UiLang::Ru, "3"), "Запуск через 3 с");
    drop(ss_ru);
}
