using System;
using System.IO;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Threading;
using Windows.Storage;

namespace Picarina.Studio {
    static partial class Media {
        // The Windows shell reports the nominal rate in thousandths of a
        // frame/second. This path works without FFmpeg for supported codecs.
        internal static async Task<double> FrameRate(string file) {
            try {
                var source = await StorageFile.GetFileFromPathAsync(Path.GetFullPath(file));
                const string key = "System.Video.FrameRate";
                var values = await source.Properties.RetrievePropertiesAsync(new[] { key });
                if (values.TryGetValue(key, out object raw)) {
                    double fps = Convert.ToDouble(raw) / 1000;
                    if (fps >= 1 && fps <= 1000)
                        return fps;
                }
            } catch (Exception e) when (e is IOException || e is ArgumentException || e is UnauthorizedAccessException ||
                    e is System.Runtime.InteropServices.COMException || e is NotSupportedException) { }
            return 30;
        }

        internal static double StepPosition(double position, double fps, int direction, double total) =>
            UI.Clamp((Math.Round(position * fps) + direction) / fps, 0, Math.Max(0, total - 1 / fps));

        internal static Window PlayerWindow(string path) {
            var win = UI.Window("Video player", 960, 620);
            win.MinWidth = Math.Min(win.Width, 560);
            win.MinHeight = Math.Min(win.Height, 300);
            var media = new MediaElement {
                LoadedBehavior = MediaState.Manual,
                UnloadedBehavior = MediaState.Close,
                Stretch = Stretch.Uniform,
                ScrubbingEnabled = true,
                Volume = .65
            };
            var seek = new Slider { Minimum = 0, Maximum = 1, Margin = new Thickness(8, 5, 8, 4), IsMoveToPointEnabled = true };
            var volume = new Slider {
                Minimum = 0,
                Maximum = 1,
                Value = media.Volume,
                Width = 92,
                SmallChange = .05,
                LargeChange = .1,
                Margin = new Thickness(8, 0, 12, 0),
                VerticalAlignment = VerticalAlignment.Center,
                IsMoveToPointEnabled = true
            };
            var clock = UI.Label("", 12, "Tint");
            var info = UI.Label("", 12, "Muted");
            info.TextTrimming = TextTrimming.CharacterEllipsis;
            info.TextWrapping = TextWrapping.NoWrap;
            var video = new Grid { Background = Brushes.Black };
            video.Add(media);
            var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(110) };
            var hide = new DispatcherTimer { Interval = TimeSpan.FromSeconds(3) };
            bool ready = false, playing = false, fullscreen = false, sync = false, ended = false, closed = false;
            double fps = 30, total = 0;
            int generation = 0;
            WindowState original = WindowState.Normal;
            Button ButtonOf(string key, string tip, Action onClick) => UI.Btn("", onClick, key, tip: tip);
            void SetButton(Button button, string name, string caption) {
                button.Content = UI.Icon(name);
                button.ToolTip = caption;
                AutomationProperties.SetName(button, caption);
            }
            Button play = null, mute = null, expand = null;
            Border panel = null;
            void Reveal() {
                panel.Visibility = Visibility.Visible;
                hide.Stop();
                if (playing)
                    hide.Start();
            }
            void UpdateClock(double at) {
                clock.Text = Timestamp(at) + "   /   " + Timestamp(total);
                sync = true;
                seek.Value = at;
                sync = false;
            }
            void MoveTo(double seconds) {
                if (!ready)
                    return;
                double at = UI.Clamp(seconds, 0, total);
                media.Position = TimeSpan.FromSeconds(at);
                ended = at >= total;
                UpdateClock(at);
            }
            void State(bool run) {
                playing = run;
                if (playing) {
                    if (ended)
                        MoveTo(0);
                    media.Play();
                } else
                    media.Pause();
                SetButton(play, run ? "pause" : "play", run ? "Pause   Space" : "Play   Space");
                Reveal();
            }
            void Toggle() { if (ready) State(!playing); }
            void Step(int by) {
                if (!ready)
                    return;
                State(false);
                MoveTo(StepPosition(media.Position.TotalSeconds, fps, by, total));
            }
            void SetMute(bool silent) {
                media.IsMuted = silent;
                SetButton(mute, silent ? "volume_mute" : "volume", silent ? "Unmute   M" : "Mute   M");
            }
            void Fullscreen() {
                if (!fullscreen) {
                    original = win.WindowState;
                    win.WindowState = WindowState.Normal;
                    win.WindowStyle = WindowStyle.None;
                    win.ResizeMode = ResizeMode.NoResize;
                    win.WindowState = WindowState.Maximized;
                } else {
                    win.WindowState = WindowState.Normal;
                    win.WindowStyle = WindowStyle.SingleBorderWindow;
                    win.ResizeMode = ResizeMode.CanResize;
                    win.WindowState = original;
                }
                fullscreen = !fullscreen;
                SetButton(expand, fullscreen ? "fullscreen_exit" : "fullscreen", fullscreen ? "Exit full screen   Esc" : "Full screen   F11");
                Reveal();
            }
            void Load(string file) {
                if (!File.Exists(file))
                    throw new FileNotFoundException("Choose a local video file.");
                ++generation;
                ready = ended = playing = false;
                total = 0;
                fps = 30;
                timer.Stop();
                hide.Stop();
                media.Close();
                win.Title = "Picarina   ·   " + Path.GetFileName(file);
                info.Text = "Opening " + Path.GetFileName(file);
                UpdateClock(0);
                media.Source = new Uri(Path.GetFullPath(file));
                media.Play();
                Reveal();
            }
            void Open() => Load(UI.Open(win, Videos));
            play = ButtonOf("play", "Play   Space", Toggle);
            mute = ButtonOf("volume", "Mute   M", () => SetMute(!media.IsMuted));
            expand = ButtonOf("fullscreen", "Full screen   F11", Fullscreen);
            var tools = UI.Row(ButtonOf("folder_open", "Open   Ctrl+O", Open),
                ButtonOf("skip_previous", "Previous frame   ,", () => Step(-1)), play,
                ButtonOf("skip_forward", "Next frame   .", () => Step(1)),
                ButtonOf("stop", "Stop", () => { if (ready) { State(false); MoveTo(0); } }));
            var sound = UI.Row(mute, volume, expand);
            var footer = UI.Dock(info, left: tools, right: sound);
            panel = UI.Box(UI.Col(UI.Dock(seek, right: clock), footer), "Panel", 8, 12);
            panel.Opacity = .96;
            panel.VerticalAlignment = VerticalAlignment.Bottom;
            panel.Margin = new Thickness(12);
            win.Content = new Grid().Add(video, panel);
            win.AllowDrop = true;
            win.DragOver += (_, e) => { e.Effects = e.Data.GetDataPresent(DataFormats.FileDrop) ? DragDropEffects.Copy : DragDropEffects.None; e.Handled = true; };
            win.Drop += (_, e) => UI.Try(() => {
                if (e.Data.GetData(DataFormats.FileDrop) is string[] files && files.Length > 0)
                    Load(files[0]);
            }, win);
            media.MediaOpened += async (_, __) => {
                if (closed)
                    return;
                int current = generation;
                total = media.NaturalDuration.HasTimeSpan ? media.NaturalDuration.TimeSpan.TotalSeconds : 0;
                seek.Maximum = total;
                ready = true;
                State(true);
                timer.Start();
                double rate = await FrameRate(media.Source.LocalPath);
                if (closed || current != generation)
                    return;
                fps = rate;
                info.Text = $"{media.NaturalVideoWidth} × {media.NaturalVideoHeight} px     {fps:0.###} fps";
            };
            media.MediaEnded += (_, __) => { State(false); ended = true; UpdateClock(total); };
            media.MediaFailed += (_, e) => {
                timer.Stop();
                playing = ready = false;
                Reveal();
                info.Text = "Cannot play this file with Windows codecs. Try Convert video.";
                info.ToolTip = e.ErrorException.Message;
            };
            seek.ValueChanged += (_, __) => { if (!sync && ready) MoveTo(seek.Value); };
            volume.ValueChanged += (_, __) => { media.Volume = volume.Value; SetMute(volume.Value == 0); };
            timer.Tick += (_, __) => { if (playing && !seek.IsMouseCaptureWithin) UpdateClock(media.Position.TotalSeconds); };
            hide.Tick += (_, __) => { if (!panel.IsMouseOver && !panel.IsMouseCaptureWithin) { panel.Visibility = Visibility.Collapsed; hide.Stop(); } };
            video.MouseLeftButtonDown += (_, e) => { if (e.ClickCount == 2) Fullscreen(); else Toggle(); };
            win.MouseMove += (_, __) => Reveal();
            win.PreviewKeyDown += (_, e) => {
                var key = e.Key == Key.System ? e.SystemKey : e.Key;
                var mods = Keyboard.Modifiers;
                Reveal();
                Action action = key switch {
                    Key.O when mods == ModifierKeys.Control => Open,
                    Key.Space => Toggle,
                    Key.Escape when fullscreen => Fullscreen,
                    Key.Escape => win.Close,
                    Key.F11 => Fullscreen,
                    Key.Enter when mods == ModifierKeys.Alt => Fullscreen,
                    Key.M => () => SetMute(!media.IsMuted),
                    Key.Right => () => MoveTo(media.Position.TotalSeconds + 5),
                    Key.Left => () => MoveTo(media.Position.TotalSeconds - 5),
                    Key.Up => () => volume.Value = UI.Clamp(volume.Value + .05, 0, 1),
                    Key.Down => () => volume.Value = UI.Clamp(volume.Value - .05, 0, 1),
                    Key.OemComma => () => Step(-1),
                    Key.OemPeriod => () => Step(1),
                    _ => null
                };
                if (action != null) { e.Handled = true; UI.Try(action, win); }
            };
            win.Loaded += (_, __) => UI.Try(() => Load(path), win);
            win.Closed += (_, __) => { closed = true; timer.Stop(); hide.Stop(); media.Close(); };
            return win;
        }
        internal static void Play() => PlayerWindow(UI.Open(null, Videos)).ShowDialog();
    }
}
