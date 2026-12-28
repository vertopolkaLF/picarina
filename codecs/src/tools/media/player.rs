//! Native video and animated GIF player (`play`) backed by Windows Media
//! Foundation (`IMFSourceReader`), `winmm` waveOut audio, pure-Rust GIF
//! decoding, and optional FFmpeg fallback, driven by Blood UI `draw_blood_player`.

use super::ffmpeg::{encoder, frame_at, probe_length, timestamp};
use super::gif_codec::GifSequence;
use super::*;
use image::Rgba;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{mpsc, Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

const MAX_EDGE: u32 = 1024;

pub(super) fn step_position(position: f64, fps: f64, direction: i32, total: f64) -> f64 {
    let rate = if fps.is_finite() && fps > 0.0 {
        fps
    } else {
        30.0
    };
    let max_pos = (total - 1.0 / rate).max(0.0);
    (((position * rate).round() + f64::from(direction)) / rate).clamp(0.0, max_pos)
}

fn scaled_size(nw: u32, nh: u32) -> (u32, u32) {
    let w = nw.max(1);
    let h = nh.max(1);
    let scale = (f64::from(MAX_EDGE) / f64::from(w.max(h))).min(1.0);
    (
        ((f64::from(w) * scale) as u32).max(1),
        ((f64::from(h) * scale) as u32).max(1),
    )
}

fn format_fps(fps: f64) -> String {
    let s = format!("{fps:.3}");
    let s = s.trim_end_matches('0').trim_end_matches('.');
    if s.is_empty() {
        "30".into()
    } else {
        s.into()
    }
}

// ---------------------------------------------------------------------------
// Player state & commands
// ---------------------------------------------------------------------------

enum Cmd {
    Load(PathBuf),
    SetPlaying(bool),
    Seek(f64),
    SetVolume(f64),
    SetMuted(bool),
    Close,
}

struct SharedState {
    ready: bool,
    playing: bool,
    ended: bool,
    muted: bool,
    volume: f64,
    position: f64,
    total: f64,
    fps: f64,
    nat_w: u32,
    nat_h: u32,
    info: String,
    frame: Option<RgbaImage>,
}

impl SharedState {
    fn new(lang: UiLang) -> Self {
        Self {
            ready: false,
            playing: false,
            ended: false,
            muted: false,
            volume: 0.65,
            position: 0.0,
            total: 0.0,
            fps: 30.0,
            nat_w: 0,
            nat_h: 0,
            info: tr_media_player_opening(lang).into(),
            frame: None,
        }
    }

    fn capture_frame(&self) -> RgbaImage {
        if self.ready {
            if let Some(ref img) = self.frame {
                return img.clone();
            }
        }
        let (w, h) = scaled_size(self.nat_w, self.nat_h);
        RgbaImage::from_pixel(w, h, Rgba([0, 0, 0, 255]))
    }
}

pub(super) struct Player {
    shared: Arc<Mutex<SharedState>>,
    tx: mpsc::Sender<Cmd>,
    closed: Arc<AtomicBool>,
    lang: UiLang,
    fullscreen: bool,
    worker: Option<thread::JoinHandle<()>>,
}

impl Player {
    #[cfg(test)]
    pub(super) fn new(file: PathBuf, ffmpeg_exe: Option<PathBuf>) -> Self {
        Self::new_with_lang(file, ffmpeg_exe, ui_lang())
    }

    pub(super) fn new_with_lang(file: PathBuf, ffmpeg_exe: Option<PathBuf>, lang: UiLang) -> Self {
        let shared = Arc::new(Mutex::new(SharedState::new(lang)));
        let closed = Arc::new(AtomicBool::new(false));
        let (tx, rx) = mpsc::channel();

        let bg_shared = Arc::clone(&shared);
        let bg_closed = Arc::clone(&closed);
        let worker = thread::spawn(move || {
            playback_loop(rx, bg_shared, bg_closed, ffmpeg_exe, lang);
        });

        let mut p = Self {
            shared,
            tx,
            closed,
            lang,
            fullscreen: false,
            worker: Some(worker),
        };
        p.load(file);
        p
    }

    pub(super) fn load(&mut self, file: PathBuf) {
        let fname = file
            .file_name()
            .map(|s| s.to_string_lossy().into_owned())
            .unwrap_or_default();
        {
            let mut st = self.shared.lock().unwrap();
            st.ready = false;
            st.playing = false;
            st.ended = false;
            st.total = 0.0;
            st.position = 0.0;
            st.info = fname;
            st.frame = None;
        }
        let _ = self.tx.send(Cmd::Load(file));
    }

    fn set_playing(&mut self, play: bool) {
        let (ready, ended) = {
            let st = self.shared.lock().unwrap();
            (st.ready, st.ended)
        };
        if !ready {
            return;
        }
        if play && ended {
            let _ = self.tx.send(Cmd::Seek(0.0));
        }
        {
            let mut st = self.shared.lock().unwrap();
            st.playing = play;
            if play && st.ended {
                st.ended = false;
                st.position = 0.0;
            }
        }
        let _ = self.tx.send(Cmd::SetPlaying(play));
    }

    fn seek(&mut self, seconds: f64) {
        let (ready, total) = {
            let st = self.shared.lock().unwrap();
            (st.ready, st.total)
        };
        if !ready {
            return;
        }
        let at = seconds.clamp(0.0, total.max(0.0));
        {
            let mut st = self.shared.lock().unwrap();
            st.position = at;
            st.ended = total > 0.0 && at >= total;
        }
        let _ = self.tx.send(Cmd::Seek(at));
    }

    pub(super) fn act(&mut self, code: u32) {
        let (playing, pos, fps, total, muted, volume) = {
            let st = self.shared.lock().unwrap();
            (
                st.playing,
                if st.ended { st.total } else { st.position },
                st.fps,
                st.total,
                st.muted,
                st.volume,
            )
        };
        match code {
            50 => self.set_playing(!playing),
            51 => {
                self.set_playing(false);
                self.seek(0.0);
            }
            52 | 53 => {
                self.set_playing(false);
                let dir = if code == 52 { -1 } else { 1 };
                self.seek(step_position(pos, fps, dir, total));
            }
            54 => {
                let next = !muted;
                self.shared.lock().unwrap().muted = next;
                let _ = self.tx.send(Cmd::SetMuted(next));
            }
            55 => self.fullscreen = !self.fullscreen,
            56 => {
                if let Ok(path) = pick(&videos_filter(self.lang)) {
                    self.load(path);
                }
            }
            57 | 58 => {
                let delta = if code == 57 { -5.0 } else { 5.0 };
                self.seek(pos + delta);
            }
            59 | 60 => {
                let delta = if code == 59 { -0.05 } else { 0.05 };
                let next = (volume + delta).clamp(0.0, 1.0);
                let next_muted = next == 0.0;
                {
                    let mut st = self.shared.lock().unwrap();
                    st.volume = next;
                    st.muted = next_muted;
                }
                let _ = self.tx.send(Cmd::SetVolume(next));
                let _ = self.tx.send(Cmd::SetMuted(next_muted));
            }
            1000..=11000 => {
                let target = total * f64::from(code - 1000) / 10000.0;
                self.seek(target);
            }
            12000..=12100 => {
                let next = f64::from(code - 12000) / 100.0;
                let next_muted = next == 0.0;
                {
                    let mut st = self.shared.lock().unwrap();
                    st.volume = next;
                    st.muted = next_muted;
                }
                let _ = self.tx.send(Cmd::SetVolume(next));
                let _ = self.tx.send(Cmd::SetMuted(next_muted));
            }
            _ => {}
        }
    }

    pub(super) fn model_and_frame(&self) -> (Value, RgbaImage) {
        let st = self.shared.lock().unwrap();
        let pos = if st.ended { st.total } else { st.position };
        let position = if st.total > 0.0 {
            ((10000.0 * pos / st.total).clamp(0.0, 10000.0)) as i32
        } else {
            0
        };
        let frame = st.capture_frame();
        let (pw, ph) = frame.dimensions();
        let video = json!({
            "playing": st.playing,
            "muted": st.muted,
            "full": self.fullscreen,
            "clock": format!("{}   /   {}", timestamp(pos), timestamp(st.total)),
            "info": st.info,
            "position": position,
            "volume": (st.volume * 100.0).round() as i32
        });
        let interval = if st.playing { 24 } else { 160 };
        let mut model = dialog_model(
            tr_media_player_title(self.lang),
            "",
            Vec::new(),
            &[],
            960,
            620,
        );
        model["pw"] = json!(pw);
        model["ph"] = json!(ph);
        model["interval"] = json!(interval);
        model["allow_drop"] = json!(true);
        model["player"] = json!(true);
        model["video"] = video;
        (model, frame)
    }
}

impl Drop for Player {
    fn drop(&mut self) {
        self.closed.store(true, Ordering::SeqCst);
        let _ = self.tx.send(Cmd::Close);
        if let Some(h) = self.worker.take() {
            let _ = h.join();
        }
    }
}

pub(super) fn play(prefs: &Value) -> Res<()> {
    let lang = ui_lang();
    let file = pick(&videos_filter(lang))?;
    let ffmpeg_exe = encoder(prefs).ok();
    let mut player = Player::new_with_lang(file, ffmpeg_exe, lang);
    let (init_model, init_frame) = player.model_and_frame();
    let _ = live(init_model, Some(&init_frame), |code, val| {
        if code == 30 {
            if let Some(raw) = val.as_str() {
                let trimmed = raw.trim().trim_matches('"');
                if !trimmed.is_empty() {
                    player.load(PathBuf::from(trimmed));
                }
            }
        } else if code != 20 {
            player.act(code);
        }
        let (next_model, next_frame) = player.model_and_frame();
        Ok(Some((next_model, Some(next_frame))))
    })?;
    Ok(())
}

// ---------------------------------------------------------------------------
// Playback worker thread & decoders (GIF, Windows Media Foundation, FFmpeg)
// ---------------------------------------------------------------------------

enum ActiveBackend {
    None,
    Gif(GifBackend),
    #[cfg(windows)]
    MediaFoundation(MfBackend),
    Ffmpeg(FfmpegBackend),
}

struct GifBackend {
    seq: GifSequence,
    times: Vec<i64>,
    index: usize,
    total: f64,
    last_advance: Instant,
}

impl GifBackend {
    fn open(path: &Path) -> Res<Self> {
        let meta = std::fs::metadata(path).map_err(|e| e.to_string())?;
        if meta.len() > 256 * 1024 * 1024 {
            return Err(tr_media_gif_trim_error_size_limit(ui_lang()).into());
        }
        let bytes = std::fs::read(path).map_err(|e| e.to_string())?;
        let seq = GifSequence::new(bytes)?;
        let n = seq.frames().len();
        let mut times = vec![0i64; n + 1];
        for i in 0..n {
            times[i + 1] = times[i] + i64::from(seq.frames()[i].delay);
        }
        let total = times[n] as f64 / 1000.0;
        Ok(Self {
            seq,
            times,
            index: 0,
            total,
            last_advance: Instant::now(),
        })
    }

    fn avg_fps(&self) -> f64 {
        if self.total > 0.0 {
            (self.seq.frames().len() as f64 / self.total).clamp(1.0, 120.0)
        } else {
            10.0
        }
    }

    fn seek(&mut self, seconds: f64) -> Option<RgbaImage> {
        let ms = (seconds * 1000.0).clamp(0.0, self.total * 1000.0) as i64;
        let idx = match self.times.binary_search(&ms) {
            Ok(i) => i,
            Err(i) => i.saturating_sub(1),
        }
        .min(self.seq.frames().len().saturating_sub(1));
        self.index = idx;
        self.last_advance = Instant::now();
        self.seq.at(idx).ok().map(|img| fit_image(&img, MAX_EDGE))
    }

    fn step_if_due(&mut self) -> Option<(RgbaImage, f64, bool)> {
        let delay = u128::from(self.seq.frames()[self.index].delay);
        if self.last_advance.elapsed().as_millis() < delay {
            return None;
        }
        self.last_advance = Instant::now();
        if self.index + 1 >= self.seq.frames().len() {
            return Some((
                fit_image(&self.seq.at(self.index).ok()?, MAX_EDGE),
                self.total,
                true,
            ));
        }
        self.index += 1;
        let img = fit_image(&self.seq.at(self.index).ok()?, MAX_EDGE);
        let pos = self.times[self.index] as f64 / 1000.0;
        Some((img, pos, false))
    }
}

struct FfmpegBackend {
    exe: PathBuf,
    path: PathBuf,
    total: f64,
    pos: f64,
    last_step: Instant,
}

impl FfmpegBackend {
    fn open(exe: &Path, path: &Path) -> Res<(Self, RgbaImage)> {
        let total = probe_length(exe, path)?;
        let first = frame_at(exe, path, 0.0, MAX_EDGE as i32, MAX_EDGE as i32)?
            .ok_or_else(|| "No video frames.".to_string())?;
        Ok((
            Self {
                exe: exe.to_path_buf(),
                path: path.to_path_buf(),
                total: total.max(0.0),
                pos: 0.0,
                last_step: Instant::now(),
            },
            first,
        ))
    }

    fn seek(&mut self, seconds: f64) -> Option<RgbaImage> {
        let clamped = seconds.clamp(0.0, (self.total - 0.04).max(0.0));
        self.pos = seconds.clamp(0.0, self.total);
        self.last_step = Instant::now();
        frame_at(
            &self.exe,
            &self.path,
            clamped,
            MAX_EDGE as i32,
            MAX_EDGE as i32,
        )
        .ok()
        .flatten()
    }
}

fn playback_loop(
    rx: mpsc::Receiver<Cmd>,
    shared: Arc<Mutex<SharedState>>,
    closed: Arc<AtomicBool>,
    ffmpeg_exe: Option<PathBuf>,
    lang: UiLang,
) {
    #[cfg(windows)]
    let _mf_guard = mf::MfSession::init();

    let mut backend = ActiveBackend::None;
    let mut playing = false;
    let mut volume = 0.65f64;
    let mut muted = false;

    while !closed.load(Ordering::SeqCst) {
        // Drain pending commands (coalescing consecutive seeks).
        let mut pending_seek: Option<f64> = None;
        let mut pending_load: Option<PathBuf> = None;
        let mut should_close = false;

        // A paused player has no work until the next command. Drop sends
        // Close before joining the worker, so this cannot delay shutdown.
        let first = if playing {
            match rx.recv_timeout(Duration::from_millis(4)) {
                Ok(cmd) => Some(cmd),
                Err(mpsc::RecvTimeoutError::Timeout) => None,
                Err(mpsc::RecvTimeoutError::Disconnected) => break,
            }
        } else {
            match rx.recv() {
                Ok(cmd) => Some(cmd),
                Err(_) => break,
            }
        };
        for c in first.into_iter().chain(rx.try_iter()) {
            match c {
                Cmd::Close => {
                    should_close = true;
                    break;
                }
                Cmd::Load(p) => {
                    pending_load = Some(p);
                    pending_seek = None;
                }
                Cmd::SetPlaying(p) => {
                    playing = p;
                    #[cfg(windows)]
                    if let ActiveBackend::MediaFoundation(ref mut mf_b) = backend {
                        mf_b.set_playing(p);
                    }
                    if let ActiveBackend::Gif(ref mut g) = backend {
                        g.last_advance = Instant::now();
                    }
                    if let ActiveBackend::Ffmpeg(ref mut ff) = backend {
                        ff.last_step = Instant::now();
                    }
                }
                Cmd::Seek(s) => pending_seek = Some(s),
                Cmd::SetVolume(v) => volume = v.clamp(0.0, 1.0),
                Cmd::SetMuted(m) => muted = m,
            }
        }
        if should_close || closed.load(Ordering::SeqCst) {
            break;
        }

        if let Some(path) = pending_load {
            backend = ActiveBackend::None;
            playing = false;
            let opened = open_backend(&path, ffmpeg_exe.as_deref(), lang);
            match opened {
                Ok((new_backend, first_frame, nat_w, nat_h, total, fps)) => {
                    backend = new_backend;
                    playing = true;
                    #[cfg(windows)]
                    if let ActiveBackend::MediaFoundation(ref mut mf_b) = backend {
                        mf_b.set_playing(true);
                    }
                    let mut st = shared.lock().unwrap();
                    st.nat_w = nat_w;
                    st.nat_h = nat_h;
                    st.total = total;
                    st.fps = fps;
                    st.position = 0.0;
                    st.ready = true;
                    st.playing = true;
                    st.ended = false;
                    st.info = tr_media_player_info(
                        lang,
                        &format_fps(fps),
                        &nat_h.to_string(),
                        &nat_w.to_string(),
                    );
                    st.frame = Some(first_frame);
                }
                Err(error) => {
                    let mut st = shared.lock().unwrap();
                    st.ready = false;
                    st.playing = false;
                    st.ended = false;
                    st.info = error;
                }
            }
        }

        if let Some(sec) = pending_seek {
            match backend {
                ActiveBackend::Gif(ref mut g) => {
                    if let Some(img) = g.seek(sec) {
                        let mut st = shared.lock().unwrap();
                        st.frame = Some(img);
                        st.position = sec.clamp(0.0, g.total);
                    }
                }
                #[cfg(windows)]
                ActiveBackend::MediaFoundation(ref mut m) => {
                    if let Some((img, actual_pos)) = m.seek(sec) {
                        let mut st = shared.lock().unwrap();
                        st.frame = Some(img);
                        st.position = actual_pos;
                        st.ended = m.total > 0.0 && actual_pos >= m.total;
                    }
                }
                ActiveBackend::Ffmpeg(ref mut ff) => {
                    if let Some(img) = ff.seek(sec) {
                        let mut st = shared.lock().unwrap();
                        st.frame = Some(img);
                        st.position = ff.pos;
                    }
                }
                ActiveBackend::None => {}
            }
        }

        if !playing {
            continue;
        }

        match backend {
            ActiveBackend::Gif(ref mut g) => {
                if let Some((img, pos, ended)) = g.step_if_due() {
                    let mut st = shared.lock().unwrap();
                    st.frame = Some(img);
                    st.position = pos;
                    if ended {
                        playing = false;
                        st.playing = false;
                        st.ended = true;
                    }
                }
            }
            #[cfg(windows)]
            ActiveBackend::MediaFoundation(ref mut m) => match m.pump(volume, muted) {
                mf::PumpResult::Frame(img, pos) => {
                    let mut st = shared.lock().unwrap();
                    st.frame = Some(img);
                    st.position = pos;
                }
                mf::PumpResult::Ended => {
                    playing = false;
                    m.set_playing(false);
                    let mut st = shared.lock().unwrap();
                    st.playing = false;
                    st.ended = true;
                    st.position = m.total;
                }
                mf::PumpResult::Pending => {}
            },
            ActiveBackend::Ffmpeg(ref mut ff) => {
                let dt = ff.last_step.elapsed().as_secs_f64();
                if dt >= 0.1 {
                    ff.last_step = Instant::now();
                    let next = ff.pos + dt;
                    if next >= ff.total {
                        playing = false;
                        let mut st = shared.lock().unwrap();
                        st.playing = false;
                        st.ended = true;
                        st.position = ff.total;
                    } else if let Some(img) = ff.seek(next) {
                        let mut st = shared.lock().unwrap();
                        st.frame = Some(img);
                        st.position = next;
                    }
                }
            }
            ActiveBackend::None => {}
        }
    }
}

fn open_backend(
    path: &Path,
    ffmpeg_exe: Option<&Path>,
    lang: UiLang,
) -> Res<(ActiveBackend, RgbaImage, u32, u32, f64, f64)> {
    let is_gif = path
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| e.eq_ignore_ascii_case("gif"));
    if is_gif {
        let mut g = GifBackend::open(path)?;
        let (w, h) = (g.seq.width(), g.seq.height());
        let total = g.total;
        let fps = g.avg_fps();
        let first = g
            .seek(0.0)
            .ok_or_else(|| tr_media_gif_error_invalid(lang).to_string())?;
        return Ok((ActiveBackend::Gif(g), first, w, h, total, fps));
    }

    #[cfg(windows)]
    {
        if let Ok((mf_b, first)) = MfBackend::open(path) {
            let (w, h, total, fps) = (mf_b.nat_w, mf_b.nat_h, mf_b.total, mf_b.fps);
            return Ok((
                ActiveBackend::MediaFoundation(mf_b),
                first,
                w,
                h,
                total,
                fps,
            ));
        }
    }

    if let Some(exe) = ffmpeg_exe {
        if let Ok((ff, first)) = FfmpegBackend::open(exe, path) {
            let (w, h) = first.dimensions();
            let total = ff.total;
            return Ok((ActiveBackend::Ffmpeg(ff), first, w, h, total, 10.0));
        }
    }

    Err(if ffmpeg_exe.is_some() {
        tr_media_player_cannot_play(lang)
    } else {
        tr_media_player_missing_ffmpeg(lang)
    }
    .into())
}

// ---------------------------------------------------------------------------
// Windows Media Foundation (`IMFSourceReader`) + `winmm` waveOut backend
// ---------------------------------------------------------------------------

#[cfg(windows)]
use mf::MfBackend;

#[cfg(windows)]
pub(super) mod mf {
    use super::*;
    use std::ffi::c_void;
    use std::os::windows::ffi::OsStrExt;
    use std::ptr;
    use std::sync::OnceLock;

    #[repr(C)]
    #[derive(Clone, Copy, PartialEq, Eq)]
    struct Guid {
        data1: u32,
        data2: u16,
        data3: u16,
        data4: [u8; 8],
    }

    impl Guid {
        const fn from_u128(v: u128) -> Self {
            Self {
                data1: (v >> 96) as u32,
                data2: (v >> 80) as u16,
                data3: (v >> 64) as u16,
                data4: (v as u64).to_be_bytes(),
            }
        }
    }

    const GUID_NULL: Guid = Guid::from_u128(0);
    const MF_VERSION: u32 = 0x0002_0070;
    const MFSTARTUP_NOSOCKET: u32 = 1;
    const MF_SOURCE_READER_MEDIASOURCE: u32 = 0xFFFF_FFFF;
    const MF_SOURCE_READER_ALL_STREAMS: u32 = 0xFFFF_FFFE;
    const MF_SOURCE_READER_ANY_STREAM: u32 = 0xFFFF_FFFE;
    const MF_SOURCE_READER_FIRST_AUDIO_STREAM: u32 = 0xFFFF_FFFD;
    const MF_SOURCE_READER_FIRST_VIDEO_STREAM: u32 = 0xFFFF_FFFC;
    const MF_SOURCE_READERF_ERROR: u32 = 1;
    const MF_SOURCE_READERF_ENDOFSTREAM: u32 = 2;
    const MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED: u32 = 32;

    const MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING: Guid =
        Guid::from_u128(0xfb394f3d_ccf1_42ee_bbb3_f9b845d5681d);
    const MF_MT_MAJOR_TYPE: Guid = Guid::from_u128(0x48eba18e_f8c9_4687_bf11_0a74c9f96a8f);
    const MF_MT_SUBTYPE: Guid = Guid::from_u128(0xf7e34c9a_42e8_4714_b74b_cb29d72c35e5);
    const MF_MT_FRAME_SIZE: Guid = Guid::from_u128(0x1652c33d_d6b2_4012_b834_72030849a37d);
    const MF_MT_FRAME_RATE: Guid = Guid::from_u128(0xc459a2e8_3d2c_4e44_b132_fee5156c7bb0);
    const MF_MT_DEFAULT_STRIDE: Guid = Guid::from_u128(0x644b4e48_1e02_4516_b0eb_c01ca9d49ac6);
    const MF_MT_AUDIO_NUM_CHANNELS: Guid = Guid::from_u128(0x37e48bf5_645e_4c5b_89de_ada9e29b696a);
    const MF_MT_AUDIO_SAMPLES_PER_SECOND: Guid =
        Guid::from_u128(0x5faeeae7_0290_4c31_9e8a_c534f68d9dba);
    const MF_MT_AUDIO_BITS_PER_SAMPLE: Guid =
        Guid::from_u128(0xf2deb57f_40fa_4764_aa33_ed4f2d1ff669);
    const MF_PD_DURATION: Guid = Guid::from_u128(0x6c990d33_bb8e_477a_8598_0d5d96fcd88a);
    const MF_MEDIA_TYPE_VIDEO: Guid = Guid::from_u128(0x73646976_0000_0010_8000_00aa00389b71);
    const MF_MEDIA_TYPE_AUDIO: Guid = Guid::from_u128(0x73647561_0000_0010_8000_00aa00389b71);
    const MF_VIDEO_FORMAT_RGB32: Guid = Guid::from_u128(0x00000016_0000_0010_8000_00aa00389b71);
    const MF_AUDIO_FORMAT_PCM: Guid = Guid::from_u128(0x00000001_0000_0010_8000_00aa00389b71);

    #[repr(C)]
    struct PropVariant {
        vt: u16,
        r1: u16,
        r2: u16,
        r3: u16,
        val: i64,
        pad: u64,
    }

    impl PropVariant {
        fn empty() -> Self {
            Self {
                vt: 0,
                r1: 0,
                r2: 0,
                r3: 0,
                val: 0,
                pad: 0,
            }
        }
        fn from_i64(v: i64) -> Self {
            Self {
                vt: 20, // VT_I8
                r1: 0,
                r2: 0,
                r3: 0,
                val: v,
                pad: 0,
            }
        }
    }

    type Hresult = i32;
    type CoInitializeExFn = unsafe extern "system" fn(*mut c_void, u32) -> Hresult;
    type CoUninitializeFn = unsafe extern "system" fn();
    type PropVariantClearFn = unsafe extern "system" fn(*mut PropVariant) -> Hresult;
    type MfStartupFn = unsafe extern "system" fn(u32, u32) -> Hresult;
    type MfShutdownFn = unsafe extern "system" fn() -> Hresult;
    type MfCreateAttributesFn = unsafe extern "system" fn(*mut *mut c_void, u32) -> Hresult;
    type MfCreateMediaTypeFn = unsafe extern "system" fn(*mut *mut c_void) -> Hresult;
    type MfCreateSourceReaderFromUrlFn =
        unsafe extern "system" fn(*const u16, *mut c_void, *mut *mut c_void) -> Hresult;

    struct MfApi {
        co_init: CoInitializeExFn,
        co_uninit: CoUninitializeFn,
        prop_clear: PropVariantClearFn,
        mf_startup: MfStartupFn,
        mf_shutdown: MfShutdownFn,
        mf_create_attrs: MfCreateAttributesFn,
        mf_create_mt: MfCreateMediaTypeFn,
        mf_create_reader: MfCreateSourceReaderFromUrlFn,
    }

    unsafe impl Sync for MfApi {}
    unsafe impl Send for MfApi {}

    extern "system" {
        fn LoadLibraryW(name: *const u16) -> isize;
        fn GetProcAddress(module: isize, name: *const u8) -> *const c_void;
    }

    unsafe fn load_dll(name: &str) -> Option<isize> {
        let wide: Vec<u16> = std::ffi::OsStr::new(name)
            .encode_wide()
            .chain([0])
            .collect();
        let h = LoadLibraryW(wide.as_ptr());
        if h == 0 {
            None
        } else {
            Some(h)
        }
    }

    unsafe fn sym<T: Copy>(dll: isize, name: &[u8]) -> Option<T> {
        let ptr = GetProcAddress(dll, name.as_ptr());
        if ptr.is_null() {
            None
        } else {
            Some(std::mem::transmute_copy(&ptr))
        }
    }

    fn mf_api() -> Option<&'static MfApi> {
        static API: OnceLock<Option<MfApi>> = OnceLock::new();
        API.get_or_init(|| unsafe {
            let ole32 = load_dll("ole32.dll")?;
            let mfplat = load_dll("mfplat.dll")?;
            let mfreadwrite = load_dll("mfreadwrite.dll")?;
            Some(MfApi {
                co_init: sym(ole32, b"CoInitializeEx\0")?,
                co_uninit: sym(ole32, b"CoUninitialize\0")?,
                prop_clear: sym(ole32, b"PropVariantClear\0")?,
                mf_startup: sym(mfplat, b"MFStartup\0")?,
                mf_shutdown: sym(mfplat, b"MFShutdown\0")?,
                mf_create_attrs: sym(mfplat, b"MFCreateAttributes\0")?,
                mf_create_mt: sym(mfplat, b"MFCreateMediaType\0")?,
                mf_create_reader: sym(mfreadwrite, b"MFCreateSourceReaderFromURL\0")?,
            })
        })
        .as_ref()
    }

    pub struct MfSession {
        com_ok: bool,
        mf_ok: bool,
    }

    impl MfSession {
        pub fn init() -> Self {
            let Some(api) = mf_api() else {
                return Self {
                    com_ok: false,
                    mf_ok: false,
                };
            };
            let com_ok = unsafe {
                (api.co_init)(ptr::null_mut(), 0 /* COINIT_MULTITHREADED */) >= 0
            };
            let mf_ok = unsafe { (api.mf_startup)(MF_VERSION, MFSTARTUP_NOSOCKET) >= 0 };
            Self { com_ok, mf_ok }
        }
    }

    impl Drop for MfSession {
        fn drop(&mut self) {
            if let Some(api) = mf_api() {
                if self.mf_ok {
                    unsafe { (api.mf_shutdown)() };
                }
                if self.com_ok {
                    unsafe { (api.co_uninit)() };
                }
            }
        }
    }

    #[inline]
    unsafe fn vtbl_fn<T: Copy>(obj: *mut c_void, slot: usize) -> T {
        let vtbl = *(obj as *const *const *const c_void);
        let f = *vtbl.add(slot);
        std::mem::transmute_copy(&f)
    }

    struct ComPtr(*mut c_void);

    impl ComPtr {
        fn new(p: *mut c_void) -> Option<Self> {
            if p.is_null() {
                None
            } else {
                Some(Self(p))
            }
        }
        fn as_ptr(&self) -> *mut c_void {
            self.0
        }
    }

    impl Drop for ComPtr {
        fn drop(&mut self) {
            if !self.0.is_null() {
                unsafe {
                    let release: unsafe extern "system" fn(*mut c_void) -> u32 = vtbl_fn(self.0, 2);
                    release(self.0);
                }
                self.0 = ptr::null_mut();
            }
        }
    }

    unsafe fn attr_get_u32(obj: *mut c_void, key: &Guid) -> Option<u32> {
        let f: unsafe extern "system" fn(*mut c_void, *const Guid, *mut u32) -> Hresult =
            vtbl_fn(obj, 7);
        let mut v = 0u32;
        if f(obj, key, &mut v) >= 0 {
            Some(v)
        } else {
            None
        }
    }

    unsafe fn attr_get_u64(obj: *mut c_void, key: &Guid) -> Option<u64> {
        let f: unsafe extern "system" fn(*mut c_void, *const Guid, *mut u64) -> Hresult =
            vtbl_fn(obj, 8);
        let mut v = 0u64;
        if f(obj, key, &mut v) >= 0 {
            Some(v)
        } else {
            None
        }
    }

    unsafe fn attr_get_guid(obj: *mut c_void, key: &Guid) -> Option<Guid> {
        let f: unsafe extern "system" fn(*mut c_void, *const Guid, *mut Guid) -> Hresult =
            vtbl_fn(obj, 10);
        let mut v = GUID_NULL;
        if f(obj, key, &mut v) >= 0 {
            Some(v)
        } else {
            None
        }
    }

    unsafe fn attr_set_u32(obj: *mut c_void, key: &Guid, val: u32) -> Hresult {
        let f: unsafe extern "system" fn(*mut c_void, *const Guid, u32) -> Hresult =
            vtbl_fn(obj, 21);
        f(obj, key, val)
    }

    unsafe fn attr_set_guid(obj: *mut c_void, key: &Guid, val: &Guid) -> Hresult {
        let f: unsafe extern "system" fn(*mut c_void, *const Guid, *const Guid) -> Hresult =
            vtbl_fn(obj, 24);
        f(obj, key, val)
    }

    unsafe fn reader_set_selection(reader: *mut c_void, stream: u32, selected: bool) -> Hresult {
        let f: unsafe extern "system" fn(*mut c_void, u32, i32) -> Hresult = vtbl_fn(reader, 4);
        f(reader, stream, if selected { 1 } else { 0 })
    }

    unsafe fn reader_get_current_mt(reader: *mut c_void, stream: u32) -> Option<ComPtr> {
        let f: unsafe extern "system" fn(*mut c_void, u32, *mut *mut c_void) -> Hresult =
            vtbl_fn(reader, 6);
        let mut out = ptr::null_mut();
        if f(reader, stream, &mut out) >= 0 {
            ComPtr::new(out)
        } else {
            None
        }
    }

    unsafe fn reader_set_current_mt(reader: *mut c_void, stream: u32, mt: *mut c_void) -> Hresult {
        let f: unsafe extern "system" fn(*mut c_void, u32, *const u32, *mut c_void) -> Hresult =
            vtbl_fn(reader, 7);
        f(reader, stream, ptr::null(), mt)
    }

    unsafe fn reader_set_pos(reader: *mut c_void, pos_100ns: i64) -> Hresult {
        let f: unsafe extern "system" fn(*mut c_void, *const Guid, *const PropVariant) -> Hresult =
            vtbl_fn(reader, 8);
        let pv = PropVariant::from_i64(pos_100ns.max(0));
        f(reader, &GUID_NULL, &pv)
    }

    unsafe fn reader_read_sample(
        reader: *mut c_void,
        stream: u32,
    ) -> Result<(u32, u32, i64, Option<ComPtr>), Hresult> {
        let f: unsafe extern "system" fn(
            *mut c_void,
            u32,
            u32,
            *mut u32,
            *mut u32,
            *mut i64,
            *mut *mut c_void,
        ) -> Hresult = vtbl_fn(reader, 9);
        let mut actual_idx = 0u32;
        let mut flags = 0u32;
        let mut ts = 0i64;
        let mut sample = ptr::null_mut();
        let hr = f(
            reader,
            stream,
            0,
            &mut actual_idx,
            &mut flags,
            &mut ts,
            &mut sample,
        );
        if hr < 0 {
            Err(hr)
        } else {
            Ok((actual_idx, flags, ts, ComPtr::new(sample)))
        }
    }

    unsafe fn reader_get_pres_attr(
        reader: *mut c_void,
        stream: u32,
        key: &Guid,
        pv: &mut PropVariant,
    ) -> Hresult {
        let f: unsafe extern "system" fn(
            *mut c_void,
            u32,
            *const Guid,
            *mut PropVariant,
        ) -> Hresult = vtbl_fn(reader, 12);
        f(reader, stream, key, pv)
    }

    unsafe fn sample_to_buffer(sample: *mut c_void) -> Option<ComPtr> {
        let f: unsafe extern "system" fn(*mut c_void, *mut *mut c_void) -> Hresult =
            vtbl_fn(sample, 41);
        let mut buf = ptr::null_mut();
        if f(sample, &mut buf) >= 0 {
            ComPtr::new(buf)
        } else {
            None
        }
    }

    unsafe fn buffer_lock(buf: *mut c_void) -> Option<(*const u8, usize)> {
        let f: unsafe extern "system" fn(*mut c_void, *mut *mut u8, *mut u32, *mut u32) -> Hresult =
            vtbl_fn(buf, 3);
        let mut ptr = ptr::null_mut();
        let mut max_len = 0u32;
        let mut cur_len = 0u32;
        if f(buf, &mut ptr, &mut max_len, &mut cur_len) >= 0 && !ptr.is_null() {
            Some((ptr as *const u8, cur_len as usize))
        } else {
            None
        }
    }

    unsafe fn buffer_unlock(buf: *mut c_void) {
        let f: unsafe extern "system" fn(*mut c_void) -> Hresult = vtbl_fn(buf, 4);
        let _ = f(buf);
    }

    // -----------------------------------------------------------------------
    // winmm.dll waveOut audio output
    // -----------------------------------------------------------------------

    #[repr(C, packed)]
    struct WaveFormatEx {
        format_tag: u16,
        channels: u16,
        samples_per_sec: u32,
        avg_bytes_per_sec: u32,
        block_align: u16,
        bits_per_sample: u16,
        cb_size: u16,
    }

    #[repr(C)]
    struct WaveHdr {
        data: *mut u8,
        buffer_length: u32,
        bytes_recorded: u32,
        user: usize,
        flags: u32,
        loops: u32,
        next: *mut WaveHdr,
        reserved: usize,
    }

    const WHDR_DONE: u32 = 0x1;
    const WHDR_PREPARED: u32 = 0x2;

    type WaveOutOpenFn =
        unsafe extern "system" fn(*mut isize, u32, *const WaveFormatEx, usize, usize, u32) -> u32;
    type WaveOutPrepareHeaderFn = unsafe extern "system" fn(isize, *mut WaveHdr, u32) -> u32;
    type WaveOutUnprepareHeaderFn = unsafe extern "system" fn(isize, *mut WaveHdr, u32) -> u32;
    type WaveOutWriteFn = unsafe extern "system" fn(isize, *mut WaveHdr, u32) -> u32;
    type WaveOutResetFn = unsafe extern "system" fn(isize) -> u32;
    type WaveOutCloseFn = unsafe extern "system" fn(isize) -> u32;

    struct WinMmApi {
        open: WaveOutOpenFn,
        prepare: WaveOutPrepareHeaderFn,
        unprepare: WaveOutUnprepareHeaderFn,
        write: WaveOutWriteFn,
        reset: WaveOutResetFn,
        close: WaveOutCloseFn,
    }

    unsafe impl Sync for WinMmApi {}
    unsafe impl Send for WinMmApi {}

    fn winmm_api() -> Option<&'static WinMmApi> {
        static API: OnceLock<Option<WinMmApi>> = OnceLock::new();
        API.get_or_init(|| unsafe {
            let dll = load_dll("winmm.dll")?;
            Some(WinMmApi {
                open: sym(dll, b"waveOutOpen\0")?,
                prepare: sym(dll, b"waveOutPrepareHeader\0")?,
                unprepare: sym(dll, b"waveOutUnprepareHeader\0")?,
                write: sym(dll, b"waveOutWrite\0")?,
                reset: sym(dll, b"waveOutReset\0")?,
                close: sym(dll, b"waveOutClose\0")?,
            })
        })
        .as_ref()
    }

    struct PendingWave {
        hdr: Box<WaveHdr>,
        _data: Vec<u8>,
    }

    struct WaveAudio {
        api: &'static WinMmApi,
        handle: isize,
        queue: Vec<PendingWave>,
    }

    impl WaveAudio {
        fn open(channels: u16, sample_rate: u32, bits: u16) -> Option<Self> {
            let api = winmm_api()?;
            if channels == 0 || sample_rate == 0 || bits != 16 {
                return None;
            }
            let block_align = channels * (bits / 8);
            let fmt = WaveFormatEx {
                format_tag: 1, // WAVE_FORMAT_PCM
                channels,
                samples_per_sec: sample_rate,
                avg_bytes_per_sec: sample_rate * u32::from(block_align),
                block_align,
                bits_per_sample: bits,
                cb_size: 0,
            };
            let mut handle = 0isize;
            let res = unsafe {
                (api.open)(
                    &mut handle,
                    0xFFFF_FFFF, // WAVE_MAPPER
                    &fmt,
                    0,
                    0,
                    0,
                )
            };
            if res != 0 || handle == 0 {
                return None;
            }
            Some(Self {
                api,
                handle,
                queue: Vec::new(),
            })
        }

        fn reclaim(&mut self) {
            let api = self.api;
            let handle = self.handle;
            self.queue.retain_mut(|item| {
                if (item.hdr.flags & WHDR_DONE) != 0 {
                    unsafe {
                        (api.unprepare)(
                            handle,
                            item.hdr.as_mut(),
                            std::mem::size_of::<WaveHdr>() as u32,
                        );
                    }
                    false
                } else {
                    true
                }
            });
        }

        fn submit_pcm16(&mut self, bytes: &[u8], gain: f64) {
            self.reclaim();
            if bytes.len() < 2 || self.queue.len() >= 32 {
                return;
            }
            let mut scaled = Vec::with_capacity(bytes.len());
            let g = gain.clamp(0.0, 1.0);
            for chunk in bytes.chunks_exact(2) {
                let s = i16::from_le_bytes([chunk[0], chunk[1]]);
                let out = (f64::from(s) * g).round().clamp(-32768.0, 32767.0) as i16;
                scaled.extend_from_slice(&out.to_le_bytes());
            }
            let mut hdr = Box::new(WaveHdr {
                data: scaled.as_mut_ptr(),
                buffer_length: scaled.len() as u32,
                bytes_recorded: 0,
                user: 0,
                flags: 0,
                loops: 0,
                next: ptr::null_mut(),
                reserved: 0,
            });
            let sz = std::mem::size_of::<WaveHdr>() as u32;
            unsafe {
                if (self.api.prepare)(self.handle, hdr.as_mut(), sz) == 0 {
                    if (self.api.write)(self.handle, hdr.as_mut(), sz) == 0 {
                        self.queue.push(PendingWave { hdr, _data: scaled });
                    } else {
                        (self.api.unprepare)(self.handle, hdr.as_mut(), sz);
                    }
                }
            }
        }

        fn reset(&mut self) {
            unsafe { (self.api.reset)(self.handle) };
            let sz = std::mem::size_of::<WaveHdr>() as u32;
            for item in &mut self.queue {
                if (item.hdr.flags & WHDR_PREPARED) != 0 {
                    unsafe { (self.api.unprepare)(self.handle, item.hdr.as_mut(), sz) };
                }
            }
            self.queue.clear();
        }
    }

    impl Drop for WaveAudio {
        fn drop(&mut self) {
            self.reset();
            unsafe { (self.api.close)(self.handle) };
        }
    }

    // -----------------------------------------------------------------------
    // MfBackend
    // -----------------------------------------------------------------------

    pub(super) enum PumpResult {
        Frame(RgbaImage, f64),
        Ended,
        Pending,
    }

    pub struct MfBackend {
        reader: ComPtr,
        video_stream: u32,
        audio_stream: Option<u32>,
        audio: Option<WaveAudio>,
        pub nat_w: u32,
        pub nat_h: u32,
        stride: i32,
        pub fps: f64,
        pub total: f64,
        clock_anchor: Option<(Instant, f64)>,
        queued_frame: Option<(RgbaImage, f64)>,
        video_eof: bool,
    }

    fn decode_bgrx_to_rgba(data: &[u8], w: u32, h: u32, stride: i32) -> Option<RgbaImage> {
        let wu = w as usize;
        let hu = h as usize;
        let row_bytes = wu * 4;
        let abs_stride = stride.unsigned_abs() as usize;
        let src_stride = if abs_stride >= row_bytes {
            abs_stride
        } else {
            row_bytes
        };
        if data.len() < src_stride * hu {
            return None;
        }
        let mut rgba = vec![0u8; wu * hu * 4];
        let bottom_up = stride < 0;
        for y in 0..hu {
            let src_y = if bottom_up { hu - 1 - y } else { y };
            let src_row = &data[src_y * src_stride..src_y * src_stride + row_bytes];
            let dst_row = &mut rgba[y * row_bytes..(y + 1) * row_bytes];
            for (d, s) in dst_row.chunks_exact_mut(4).zip(src_row.chunks_exact(4)) {
                d[0] = s[2];
                d[1] = s[1];
                d[2] = s[0];
                d[3] = 255;
            }
        }
        let img = RgbaImage::from_raw(w, h, rgba)?;
        Some(fit_image(&img, MAX_EDGE))
    }

    impl MfBackend {
        pub fn open(path: &Path) -> Res<(Self, RgbaImage)> {
            let api = mf_api().ok_or_else(|| "Media Foundation unavailable.".to_string())?;
            let abs = if path.is_absolute() {
                path.to_path_buf()
            } else {
                std::env::current_dir()
                    .map_err(|e| e.to_string())?
                    .join(path)
            };
            let wide: Vec<u16> = abs.as_os_str().encode_wide().chain([0]).collect();

            let reader = unsafe {
                let mut attrs_ptr = ptr::null_mut();
                if (api.mf_create_attrs)(&mut attrs_ptr, 1) < 0 {
                    return Err("Could not create MF attributes.".into());
                }
                let attrs = ComPtr::new(attrs_ptr)
                    .ok_or_else(|| "Could not create MF attributes.".to_string())?;
                attr_set_u32(attrs.as_ptr(), &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, 1);

                let mut reader_ptr = ptr::null_mut();
                if (api.mf_create_reader)(wide.as_ptr(), attrs.as_ptr(), &mut reader_ptr) < 0 {
                    return Err("Cannot open media file.".into());
                }
                ComPtr::new(reader_ptr).ok_or_else(|| "Cannot open media file.".to_string())?
            };

            // Find numeric indices of first video and audio streams.
            let mut video_stream: Option<u32> = None;
            let mut audio_stream: Option<u32> = None;
            unsafe {
                for idx in 0..16u32 {
                    let Some(mt) = reader_get_current_mt(reader.as_ptr(), idx) else {
                        break;
                    };
                    if let Some(major) = attr_get_guid(mt.as_ptr(), &MF_MT_MAJOR_TYPE) {
                        if major == MF_MEDIA_TYPE_VIDEO && video_stream.is_none() {
                            video_stream = Some(idx);
                        } else if major == MF_MEDIA_TYPE_AUDIO && audio_stream.is_none() {
                            audio_stream = Some(idx);
                        }
                    }
                }
            }
            let video_idx = video_stream.ok_or_else(|| "No video stream found.".to_string())?;

            // Select only video (and optional audio) streams.
            unsafe {
                reader_set_selection(reader.as_ptr(), MF_SOURCE_READER_ALL_STREAMS, false);
                reader_set_selection(reader.as_ptr(), video_idx, true);
            }

            // Configure RGB32 output on video stream.
            let (nat_w, nat_h, stride, fps) = unsafe {
                let mut mt_ptr = ptr::null_mut();
                if (api.mf_create_mt)(&mut mt_ptr) < 0 {
                    return Err("Could not create video media type.".into());
                }
                let mt = ComPtr::new(mt_ptr).unwrap();
                attr_set_guid(mt.as_ptr(), &MF_MT_MAJOR_TYPE, &MF_MEDIA_TYPE_VIDEO);
                attr_set_guid(mt.as_ptr(), &MF_MT_SUBTYPE, &MF_VIDEO_FORMAT_RGB32);
                if reader_set_current_mt(
                    reader.as_ptr(),
                    MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                    mt.as_ptr(),
                ) < 0
                {
                    return Err("Unsupported video codec.".into());
                }
                let actual = reader_get_current_mt(reader.as_ptr(), video_idx)
                    .ok_or_else(|| "Could not inspect video format.".to_string())?;
                read_video_format(actual.as_ptr())?
            };

            // Read duration (100-ns units).
            let total = unsafe {
                let mut pv = PropVariant::empty();
                let dur = if reader_get_pres_attr(
                    reader.as_ptr(),
                    MF_SOURCE_READER_MEDIASOURCE,
                    &MF_PD_DURATION,
                    &mut pv,
                ) >= 0
                {
                    if pv.vt == 20 || pv.vt == 21 {
                        (pv.val as u64) as f64 / 10_000_000.0
                    } else {
                        0.0
                    }
                } else {
                    0.0
                };
                (api.prop_clear)(&mut pv);
                dur.max(0.0)
            };

            // Optional 16-bit PCM audio setup.
            let mut active_audio_stream = None;
            let mut audio_out = None;
            if let Some(aidx) = audio_stream {
                unsafe {
                    reader_set_selection(reader.as_ptr(), aidx, true);
                    let mut mt_ptr = ptr::null_mut();
                    if (api.mf_create_mt)(&mut mt_ptr) >= 0 {
                        if let Some(mt) = ComPtr::new(mt_ptr) {
                            attr_set_guid(mt.as_ptr(), &MF_MT_MAJOR_TYPE, &MF_MEDIA_TYPE_AUDIO);
                            attr_set_guid(mt.as_ptr(), &MF_MT_SUBTYPE, &MF_AUDIO_FORMAT_PCM);
                            attr_set_u32(mt.as_ptr(), &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                            if reader_set_current_mt(
                                reader.as_ptr(),
                                MF_SOURCE_READER_FIRST_AUDIO_STREAM,
                                mt.as_ptr(),
                            ) >= 0
                            {
                                if let Some(actual) = reader_get_current_mt(reader.as_ptr(), aidx) {
                                    let ch =
                                        attr_get_u32(actual.as_ptr(), &MF_MT_AUDIO_NUM_CHANNELS)
                                            .unwrap_or(2)
                                            as u16;
                                    let sr = attr_get_u32(
                                        actual.as_ptr(),
                                        &MF_MT_AUDIO_SAMPLES_PER_SECOND,
                                    )
                                    .unwrap_or(44100);
                                    let bits =
                                        attr_get_u32(actual.as_ptr(), &MF_MT_AUDIO_BITS_PER_SAMPLE)
                                            .unwrap_or(16)
                                            as u16;
                                    if let Some(wa) = WaveAudio::open(ch, sr, bits) {
                                        audio_out = Some(wa);
                                        active_audio_stream = Some(aidx);
                                    }
                                }
                            }
                        }
                    }
                    if active_audio_stream.is_none() {
                        reader_set_selection(reader.as_ptr(), aidx, false);
                    }
                }
            }

            let mut backend = Self {
                reader,
                video_stream: video_idx,
                audio_stream: active_audio_stream,
                audio: audio_out,
                nat_w,
                nat_h,
                stride,
                fps,
                total,
                clock_anchor: None,
                queued_frame: None,
                video_eof: false,
            };

            let first = backend
                .read_one_video_frame()
                .map(|(img, _)| img)
                .unwrap_or_else(|| {
                    let (sw, sh) = scaled_size(nat_w, nat_h);
                    RgbaImage::from_pixel(sw, sh, Rgba([0, 0, 0, 255]))
                });
            Ok((backend, first))
        }

        pub(super) fn set_playing(&mut self, play: bool) {
            if !play {
                self.clock_anchor = None;
                if let Some(ref mut a) = self.audio {
                    a.reset();
                }
            }
        }

        fn refresh_video_format(&mut self) {
            unsafe {
                if let Some(mt) = reader_get_current_mt(self.reader.as_ptr(), self.video_stream) {
                    if let Ok((w, h, stride, fps)) = read_video_format(mt.as_ptr()) {
                        self.nat_w = w;
                        self.nat_h = h;
                        self.stride = stride;
                        self.fps = fps;
                    }
                }
            }
        }

        fn read_one_video_frame(&mut self) -> Option<(RgbaImage, f64)> {
            for _ in 0..32 {
                let res = unsafe { reader_read_sample(self.reader.as_ptr(), self.video_stream) };
                let Ok((_, flags, ts, sample)) = res else {
                    return None;
                };
                if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0 {
                    self.refresh_video_format();
                }
                if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) != 0 {
                    self.video_eof = true;
                    return None;
                }
                if let Some(s) = sample {
                    if let Some(img) = self.decode_video_sample(&s) {
                        return Some((img, (ts as f64 / 10_000_000.0).max(0.0)));
                    }
                }
            }
            None
        }

        fn decode_video_sample(&self, sample: &ComPtr) -> Option<RgbaImage> {
            unsafe {
                let buf = sample_to_buffer(sample.as_ptr())?;
                let (ptr, len) = buffer_lock(buf.as_ptr())?;
                let slice = std::slice::from_raw_parts(ptr, len);
                let img = decode_bgrx_to_rgba(slice, self.nat_w, self.nat_h, self.stride);
                buffer_unlock(buf.as_ptr());
                img
            }
        }

        pub fn seek(&mut self, seconds: f64) -> Option<(RgbaImage, f64)> {
            let target = seconds.clamp(0.0, self.total.max(0.0));
            if let Some(ref mut a) = self.audio {
                a.reset();
            }
            self.queued_frame = None;
            self.clock_anchor = None;
            self.video_eof = false;
            let target_100ns = (target * 10_000_000.0) as i64;
            if unsafe { reader_set_pos(self.reader.as_ptr(), target_100ns) } < 0 {
                return None;
            }
            let mut best: Option<(RgbaImage, f64)> = None;
            for _ in 0..150 {
                let Some((img, pts)) = self.read_one_video_frame() else {
                    break;
                };
                let reached = pts + 0.002 >= target;
                best = Some((img, pts));
                if reached {
                    break;
                }
            }
            if let Some((_, pts)) = best {
                self.clock_anchor = Some((Instant::now(), pts));
            }
            best
        }

        pub(super) fn pump(&mut self, volume: f64, muted: bool) -> PumpResult {
            // If we already decoded the next video frame, emit it when its PTS arrives.
            if let Some((_, pts)) = self.queued_frame {
                let now_pos = match self.clock_anchor {
                    Some((t0, p0)) => p0 + t0.elapsed().as_secs_f64(),
                    None => {
                        self.clock_anchor = Some((Instant::now(), pts));
                        pts
                    }
                };
                if now_pos + 0.003 >= pts {
                    let (img, p) = self.queued_frame.take().unwrap();
                    return PumpResult::Frame(img, p);
                }
                return PumpResult::Pending;
            }
            if self.video_eof {
                return PumpResult::Ended;
            }

            let res =
                unsafe { reader_read_sample(self.reader.as_ptr(), MF_SOURCE_READER_ANY_STREAM) };
            let Ok((idx, flags, ts, sample)) = res else {
                self.video_eof = true;
                return PumpResult::Ended;
            };
            if idx == self.video_stream && (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0
            {
                self.refresh_video_format();
            }
            if (flags & MF_SOURCE_READERF_ERROR) != 0
                || (idx == self.video_stream && (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0)
            {
                self.video_eof = true;
                return PumpResult::Ended;
            }
            let Some(sample) = sample else {
                return PumpResult::Pending;
            };

            if idx == self.video_stream {
                if let Some(img) = self.decode_video_sample(&sample) {
                    let pts = (ts as f64 / 10_000_000.0).max(0.0);
                    let now_pos = match self.clock_anchor {
                        Some((t0, p0)) => p0 + t0.elapsed().as_secs_f64(),
                        None => {
                            self.clock_anchor = Some((Instant::now(), pts));
                            pts
                        }
                    };
                    if now_pos + 0.003 >= pts {
                        return PumpResult::Frame(img, pts);
                    }
                    self.queued_frame = Some((img, pts));
                }
            } else if Some(idx) == self.audio_stream {
                if let Some(ref mut audio) = self.audio {
                    unsafe {
                        if let Some(buf) = sample_to_buffer(sample.as_ptr()) {
                            if let Some((ptr, len)) = buffer_lock(buf.as_ptr()) {
                                let slice = std::slice::from_raw_parts(ptr, len);
                                audio.submit_pcm16(slice, if muted { 0.0 } else { volume });
                                buffer_unlock(buf.as_ptr());
                            }
                        }
                    }
                }
            }
            PumpResult::Pending
        }
    }

    unsafe fn read_video_format(mt: *mut c_void) -> Res<(u32, u32, i32, f64)> {
        let size = attr_get_u64(mt, &MF_MT_FRAME_SIZE)
            .ok_or_else(|| "Missing video frame size.".to_string())?;
        let w = (size >> 32) as u32;
        let h = (size & 0xFFFF_FFFF) as u32;
        validate_image_size(w, h)?;
        let stride = attr_get_u32(mt, &MF_MT_DEFAULT_STRIDE)
            .map(|v| v as i32)
            .unwrap_or((w * 4) as i32);
        let fps = attr_get_u64(mt, &MF_MT_FRAME_RATE)
            .and_then(|r| {
                let num = (r >> 32) as u32;
                let den = (r & 0xFFFF_FFFF) as u32;
                if den > 0 && num > 0 {
                    let v = f64::from(num) / f64::from(den);
                    (1.0..=1000.0).contains(&v).then_some(v)
                } else {
                    None
                }
            })
            .unwrap_or(30.0);
        Ok((w, h, stride, fps))
    }
}
