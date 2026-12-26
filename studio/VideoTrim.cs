using System;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace Picarina.Studio {
    static partial class Media {
        internal static string Timestamp(double seconds) {
            var t = TimeSpan.FromMilliseconds(Math.Round(1000 * Math.Max(0, seconds)));
            return FormattableString.Invariant($"{(int)t.TotalHours:00}:{t.Minutes:00}:{t.Seconds:00}.{t.Milliseconds:000}");
        }

        internal static bool ReadTime(string text, out double seconds) {
            seconds = 0;
            string[] parts = text.Trim().Replace(',', '.').Split(':');
            if (parts.Length > 3)
                return false;
            for (int i = 0; i < parts.Length; ++i) {
                var style = i + 1 == parts.Length ? NumberStyles.AllowDecimalPoint : NumberStyles.None;
                if (!double.TryParse(parts[i], style, CultureInfo.InvariantCulture, out double n) ||
                    double.IsNaN(n) || double.IsInfinity(n) || n < 0 || (i > 0 && n >= 60))
                    return false;
                seconds = seconds * 60 + n;
            }
            return seconds <= TimeSpan.MaxValue.TotalSeconds - 1;
        }

        internal static string TrimArguments(string source, string output, double start, double end, bool copy) {
            if (!(start >= 0 && end - start >= .001) || double.IsInfinity(end))
                throw new ArgumentException("Set the end after the start.");
            string seek = start.ToString("0.000", CultureInfo.InvariantCulture);
            string duration = (end - start).ToString("0.000", CultureInfo.InvariantCulture);
            string tracks = copy ? "-map 0:a? -map 0:s? -c copy -avoid_negative_ts make_zero"
                : "-map 0:a:0? -vf \"pad=ceil(iw/2)*2:ceil(ih/2)*2\" -c:v libx264 -crf 18 -pix_fmt yuv420p -c:a aac -movflags +faststart";
            return $"-ss {seek} -protocol_whitelist file,pipe -i {Quote(source)} -t {duration} -map 0:V:0 -map_chapters -1 {tracks} {Quote(output)}";
        }

        internal static Window TrimWindow(string exe, string source, Action<double, double, bool> accept) {
            var win = UI.Window("Trim video", 984, 752);
            win.MinWidth = Math.Min(win.Width, 630);
            win.MinHeight = Math.Min(win.Height, 490);
            string ext = Path.GetExtension(source).ToLowerInvariant();
            bool supportsCopy = new[] { ".mp4", ".mkv", ".mov", ".m4v", ".avi", ".wmv", ".webm", ".mpg", ".mpeg" }.Contains(ext);
            var modes = UI.Choice(supportsCopy ? new[] { "Lossless (" + ext + ")", "Re-encode (MP4)" } : new[] { "Re-encode (MP4)" }, 0, 184);
            bool Copy() => supportsCopy && modes.SelectedIndex == 0;
            var picture = new Image { Stretch = Stretch.Uniform, Margin = new Thickness(6) };
            var start = UI.Input("00:00:00.000", 124);
            var end = UI.Input("", 124);
            var position = UI.Label("Reading clip…", 13, "Tint", true);
            var selection = UI.Label("", 13, "Ink", true);
            var hint = UI.Label("", 12, "Muted");
            var previewStatus = UI.Label("", 12, "Muted");
            var seek = new Slider { Minimum = 0, Maximum = 1, IsMoveToPointEnabled = true, Margin = new Thickness(0, 4, 0, 4) };
            var strip = new UniformGrid { Columns = 12, Rows = 1, Height = 58 };
            var cells = Enumerable.Range(0, 12).Select(_ => new Image { Stretch = Stretch.UniformToFill, ClipToBounds = true }).ToArray();
            foreach (var cell in cells)
                strip.Add(cell);
            var overlay = new Canvas { IsHitTestVisible = false, ClipToBounds = true };
            var timeline = new Grid { Background = UI.B("Base"), Cursor = Cursors.Hand };
            timeline.Add(strip, overlay);
            var leftShade = UI.Box(null, "Base", 0, 0);
            var rightShade = UI.Box(null, "Base", 0, 0);
            leftShade.Opacity = rightShade.Opacity = .72;
            var line = UI.Box(null, "Ink", 0, 0);
            line.Width = 2;
            var range = UI.Box(null, "Accent", 0, 0);
            range.Height = 4;
            overlay.Add(leftShade, rightShade, range, line);
            double total = 0, from = 0, to = 0;
            bool closed = false, reading = false, requested = false;
            var debounce = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(160) };
            var trim = UI.Btn("Trim", () => {
                accept(from, to, Copy());
                win.DialogResult = true;
            }, "scissors", true);
            void Update() {
                bool valid = total > 0 && ReadTime(start.Text, out from) && ReadTime(end.Text, out to)
                    && from >= 0 && to <= total + .0005 && to - from >= .001;
                trim.IsEnabled = valid;
                selection.Text = valid ? "Selected   " + Timestamp(to - from) : total > 0 ? "Check start and end times" : "";
                selection.Foreground = UI.B(valid ? "Tint" : "Danger");
                hint.Text = Copy() ? "Keeps the video, audio tracks and subtitles. Cuts align with keyframes and may include extra frames."
                    : "Re-encodes H.264 and AAC for a more precise cut. Subtitles are omitted.";
                if (total <= 0)
                    return;
                position.Text = Timestamp(seek.Value) + "   /   " + Timestamp(total);
                double w = overlay.ActualWidth, h = overlay.ActualHeight;
                double a = valid ? w * from / total : 0, b = valid ? Math.Min(w, w * to / total) : w;
                leftShade.Width = a;
                rightShade.Width = w - b;
                leftShade.Height = rightShade.Height = line.Height = h;
                Canvas.SetLeft(rightShade, b);
                Canvas.SetLeft(line, Math.Max(0, (w - 2) * seek.Value / total));
                Canvas.SetLeft(range, a);
                Canvas.SetTop(range, Math.Max(0, h - 4));
                range.Width = b - a;
            }
            async Task AccuratePreview() {
                if (closed || reading || total <= 0)
                    return;
                reading = true;
                try {
                    while (requested && !closed) {
                        requested = false;
                        double at = seek.Value;
                        var frame = await FrameAt(exe, source, Math.Min(at, Math.Max(0, total - .04)), 768, 480);
                        if (closed || seek.Value != at)
                            continue;
                        if (frame != null)
                            picture.Source = frame;
                        previewStatus.Text = frame == null ? "Showing nearest overview frame" : "";
                    }
                } catch (Exception ex) { if (!closed) previewStatus.Text = ex.Message; } finally { reading = false; }
            }
            debounce.Tick += async (_, __) => { debounce.Stop(); requested = true; await AccuratePreview(); };
            seek.ValueChanged += (_, __) => {
                if (total <= 0)
                    return;
                var cell = cells[UI.Clamp((int)(seek.Value * 12 / total), 0, 11)];
                if (cell.Source != null)
                    picture.Source = cell.Source;
                Update();
                debounce.Stop();
                debounce.Start();
            };
            void Seek(MouseEventArgs e) {
                if (total > 0 && timeline.ActualWidth > 0)
                    seek.Value = UI.Clamp(e.GetPosition(timeline).X / timeline.ActualWidth * total, 0, total);
            }
            timeline.MouseLeftButtonDown += (_, e) => { timeline.CaptureMouse(); Seek(e); };
            timeline.MouseMove += (_, e) => { if (timeline.IsMouseCaptured) Seek(e); };
            timeline.MouseLeftButtonUp += (_, e) => { Seek(e); timeline.ReleaseMouseCapture(); };
            timeline.SizeChanged += (_, __) => Update();
            start.TextChanged += (_, __) => Update();
            end.TextChanged += (_, __) => Update();
            modes.SelectionChanged += (_, __) => Update();
            var controls = UI.Wrap(UI.Btn("Set start", () => start.Text = Timestamp(seek.Value)), start,
                UI.Btn("Set end", () => end.Text = Timestamp(seek.Value)), end,
                UI.Btn("Reset", () => { start.Text = Timestamp(0); end.Text = Timestamp(total); seek.Value = 0; }, "restore"));
            var tools = UI.Row(modes, trim, UI.Btn("Cancel", win.Close));
            var bottom = UI.Col(UI.Dock(position, right: previewStatus), timeline, seek, controls, hint, UI.Dock(selection, right: tools));
            win.Content = UI.Box(UI.Dock(UI.Box(picture, "Base", 4), UI.Label(Path.GetFileName(source), 16, "Ink", true), bottom), "Card", 14, 0);
            win.KeyDown += (_, e) => {
                if (e.Key == Key.Escape) { win.Close(); return; }
                if (e.Key == Key.Space && !(Keyboard.FocusedElement is TextBox))
                    seek.Focus();
            };
            win.Closed += (_, __) => { closed = true; debounce.Stop(); };
            Update();
            win.Loaded += async (_, __) => {
                try {
                    double length = await ProbeLength(exe, source);
                    if (closed)
                        return;
                    if (length <= 0)
                        throw new InvalidDataException("The clip has no video duration.");
                    total = length;
                    seek.Maximum = length;
                    end.Text = Timestamp(length);
                    Update();
                    requested = true;
                    await AccuratePreview();
                    for (int i = 0; i < cells.Length && !closed; ++i) {
                        previewStatus.Text = $"Overview   {i + 1} of {cells.Length}";
                        var thumbnail = await FrameAt(exe, source, total * i / cells.Length, 144, 120);
                        if (closed)
                            return;
                        cells[i].Source = thumbnail;
                    }
                    if (!closed)
                        previewStatus.Text = "";
                } catch (Exception ex) {
                    if (!closed)
                        previewStatus.Text = ex.Message;
                }
            };
            return win;
        }

        static void TrimVideo(string exe, string source) {
            double from = 0, to = 0;
            bool copy = false;
            var window = TrimWindow(exe, source, (start, end, lossless) => { from = start; to = end; copy = lossless; });
            if (window.ShowDialog() != true)
                return;
            string ext = copy ? Path.GetExtension(source).TrimStart('.').ToLowerInvariant() : "mp4";
            string output = UI.Save(null, Path.GetFileNameWithoutExtension(source) + "-trimmed", ext.ToUpperInvariant() + "|*." + ext, Path.GetDirectoryName(source));
            ExportWithProgress(exe, source, output, ext, temp => TrimArguments(source, temp, from, to, copy));
        }
    }
}
