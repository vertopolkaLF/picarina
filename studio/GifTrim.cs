using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace Picarina.Studio {
    // Index GIF blocks without searching inside LZW payloads. Frames with a
    // partial first rectangle depend on prior frames, so they need compositing.
    sealed class GifSequence {
        internal sealed class Frame {
            internal int Offset, End, Left, Top, W, H, Delay = 100, Disposal;
            internal bool Transparent;
        }
        readonly byte[] bytes;
        internal readonly List<Frame> Frames = new List<Frame>();
        readonly int header;
        int loopStart, loopSize;
        internal int RepeatCount => loopSize >= 19 ? bytes[loopStart + 16] + bytes[loopStart + 17] * 256 : 0;
        internal readonly int Width, Height;
        readonly GifBitmapDecoder decoder;
        BitmapSource before;
        int cursor;
        internal GifSequence(byte[] input) {
            bytes = input;
            if (input.Length < 14 || input[0] != 'G' || input[1] != 'I' || input[2] != 'F')
                throw new InvalidDataException("Invalid GIF.");
            int U16(int i) => bytes[i] + bytes[i + 1] * 256;
            int Table(int code) => (code & 128) == 0 ? 0 : 3 * (2 << (code & 7));
            int Blocks(int start) {
                int i = start;
                while (i < bytes.Length && bytes[i] != 0)
                    i += bytes[i] + 1;
                if (i >= bytes.Length)
                    throw new InvalidDataException("Truncated GIF.");
                return i + 1;
            }
            Width = U16(6);
            Height = U16(8);
            Raster.Size(Width, Height);
            header = 13 + Table(bytes[10]);
            int pos = header;
            Frame pending = null;
            while (pos < bytes.Length && bytes[pos] != 0x3b) {
                if (bytes[pos] == 0x21 && pos + 2 < bytes.Length) {
                    int end = Blocks(pos + 2);
                    if (bytes[pos + 1] == 0xf9 && bytes[pos + 2] == 4) {
                        pending = new Frame {
                            Offset = pos,
                            Delay = Math.Max(20, 10 * U16(pos + 4)),
                            Disposal = (bytes[pos + 3] >> 2) & 7,
                            Transparent = (bytes[pos + 3] & 1) != 0
                        };
                    }
                    if (bytes[pos + 1] == 0xff && end - pos > 16 && bytes[pos + 2] == 11 &&
                        System.Text.Encoding.ASCII.GetString(bytes, pos + 3, 11) == "NETSCAPE2.0") {
                        loopStart = pos;
                        loopSize = end - pos;
                    }
                    pos = end;
                    continue;
                }
                if (bytes[pos] != 0x2c || pos + 11 > bytes.Length)
                    throw new InvalidDataException("Invalid GIF image descriptor.");
                var f = pending ?? new Frame { Offset = pos };
                f.Left = U16(pos + 1);
                f.Top = U16(pos + 3);
                f.W = U16(pos + 5);
                f.H = U16(pos + 7);
                if (f.Left + f.W > Width || f.Top + f.H > Height || f.W == 0 || f.H == 0)
                    throw new InvalidDataException("Invalid GIF frame dimensions.");
                f.End = Blocks(pos + 11 + Table(bytes[pos + 9]));
                Frames.Add(f);
                pos = f.End;
                pending = null;
                if (Frames.Count > 20000)
                    throw new InvalidDataException("Too many animation frames.");
            }
            decoder = new GifBitmapDecoder(new MemoryStream(bytes, false), BitmapCreateOptions.PreservePixelFormat, BitmapCacheOption.OnDemand);
            if (Frames.Count == 0 || decoder.Frames.Count != Frames.Count)
                throw new InvalidDataException("Cannot decode these GIF frames.");
        }
        internal bool Independent(int start) {
            var f = Frames[start];
            return start == 0 || !f.Transparent && f.Left == 0 && f.Top == 0 && f.W == Width && f.H == Height;
        }
        internal byte[] Trim(int first, int last) {
            if (first < 0 || last < first || last >= Frames.Count)
                throw new ArgumentOutOfRangeException(nameof(first));
            if (!Independent(first))
                throw new InvalidOperationException("The first frame depends on previous pixels. Choose Re-encode to preserve appearance.");
            using var output = new MemoryStream();
            output.Write(bytes, 0, header);
            if (loopSize > 0)
                output.Write(bytes, loopStart, loopSize);
            for (int i = first; i <= last; ++i) {
                var f = Frames[i];
                output.Write(bytes, f.Offset, f.End - f.Offset);
            }
            output.WriteByte(0x3b);
            return output.ToArray();
        }
        internal BitmapSource At(int index) {
            if (index < cursor || before == null) { cursor = 0; before = Raster.Solid(Width, Height, Colors.Transparent); }
            var size = new Rect(0, 0, Width, Height);
            while (cursor <= index) {
                var f = Frames[cursor];
                var dest = new Rect(f.Left, f.Top, f.W, f.H);
                var frame = decoder.Frames[cursor];
                var visible = Raster.Draw(Width, Height, dc => {
                    dc.DrawImage(before, size);
                    dc.DrawImage(frame, dest);
                });
                if (f.Disposal == 2) {
                    before = Raster.Draw(Width, Height, dc => {
                        dc.PushClip(new CombinedGeometry(GeometryCombineMode.Exclude, new RectangleGeometry(size), new RectangleGeometry(dest)));
                        dc.DrawImage(visible, size);
                        dc.Pop();
                    });
                } else if (f.Disposal != 3)
                    before = visible;
                if (cursor++ == index)
                    return visible;
            }
            throw new InvalidOperationException();
        }
        internal byte[] Reencode(int first, int last) {
            if (first == last)
                return Raster.Encode(At(first), ".gif");
            if ((long)Width * Height * (last - first + 1) > 128L * 1024 * 1024)
                throw new InvalidOperationException("Use a shorter selection, lossless mode or Convert video for this long clip.");
            var frames = new List<BitmapSource>();
            for (int i = first; i <= last; ++i)
                frames.Add(At(i));
            return Media.Animation(frames, 100, loopSize > 0, Frames.Skip(first).Take(frames.Count).Select(f => f.Delay).ToArray(), RepeatCount);
        }
    }

    static class GifTrim {
        internal static int NearestBoundary(long[] times, double seconds) {
            long ms = (long)Math.Round(UI.Clamp(seconds * 1000, 0, times[times.Length - 1]));
            int hit = Array.BinarySearch(times, ms);
            if (hit >= 0)
                return hit;
            int i = ~hit;
            return times[i] - ms < ms - times[i - 1] ? i : i - 1;
        }
        internal static void Open(Settings prefs, string path = null) {
            path ??= UI.Open(null, "Animated GIF|*.gif");
            if (new FileInfo(path).Length > 256L * 1024 * 1024)
                throw new ArgumentException("Choose a GIF up to 256 MB.");
            var gif = new GifSequence(File.ReadAllBytes(path));
            var win = UI.Window("Trim animated GIF", 866, 706);
            var image = new Image { Stretch = Stretch.Uniform };
            var timeline = new Slider {
                Minimum = 0,
                Maximum = gif.Frames.Count - 1,
                TickFrequency = 1,
                IsSnapToTickEnabled = true,
                Margin = new Thickness(8),
                SmallChange = 1,
                LargeChange = 1,
                IsMoveToPointEnabled = true
            };
            var first = UI.Input("1", 76);
            var last = UI.Input(gif.Frames.Count.ToString(), 76);
            var position = UI.Label("", 13, "Tint");
            var hint = UI.Label("", 12, "Muted");
            var mode = UI.Choice(new[] { "Lossless", "Re-encode" }, 0, 144);
            var timer = new DispatcherTimer();
            int Index() => (int)timeline.Value;
            int Start() => int.TryParse(first.Text, out int n) ? UI.Clamp(n - 1, 0, gif.Frames.Count - 1) : 0;
            int End() => int.TryParse(last.Text, out int n) ? UI.Clamp(n - 1, Start(), gif.Frames.Count - 1) : gif.Frames.Count - 1;
            var times = new long[gif.Frames.Count + 1];
            for (int i = 0; i < gif.Frames.Count; ++i)
                times[i + 1] = times[i] + gif.Frames[i].Delay;
            var startTime = UI.Input("", 121);
            var endTime = UI.Input("", 121);
            var track = new Canvas { Height = 20, Background = UI.B("Panel"), Margin = new Thickness(12, 4, 12, 4) };
            var selected = UI.Box(null, "Rim", 0, 4);
            selected.Height = 12;
            var left = UI.Box(null, "Accent", 0, 4);
            var right = UI.Box(null, "Accent", 0, 4);
            var head = UI.Box(null, "Ink", 0, 0);
            head.Width = 2;
            head.Height = 20;
            left.Width = right.Width = 10;
            left.Height = right.Height = 20;
            left.Cursor = right.Cursor = System.Windows.Input.Cursors.SizeWE;
            track.Add(selected, head, left, right);
            double X(int i) => track.ActualWidth * times[i] / times[gif.Frames.Count];
            void DrawRange() {
                double a = X(Start()), b = X(End() + 1);
                Canvas.SetLeft(selected, a);
                Canvas.SetTop(selected, 4);
                selected.Width = b - a;
                Canvas.SetLeft(left, a - 5);
                Canvas.SetLeft(right, b - 5);
                Canvas.SetLeft(head, X(Index()));
            }
            int drag = 0;
            void PlaceHandle(System.Windows.Input.MouseEventArgs e) {
                if (track.ActualWidth == 0)
                    return;
                double seconds = e.GetPosition(track).X / track.ActualWidth * times[gif.Frames.Count] / 1000.0;
                int target = NearestBoundary(times, seconds);
                if (drag < 0) { first.Text = (Math.Min(target, End()) + 1).ToString(); timeline.Value = Start(); } else if (drag > 0) { last.Text = Math.Max(Start() + 1, target).ToString(); timeline.Value = End(); } else
                    timeline.Value = Math.Min(target, gif.Frames.Count - 1);
            }
            track.MouseLeftButtonDown += (_, e) => {
                timer.Stop();
                drag = left.IsMouseOver ? -1 : right.IsMouseOver ? 1 : 0;
                track.CaptureMouse();
                PlaceHandle(e);
            };
            track.MouseMove += (_, e) => { if (track.IsMouseCaptured) PlaceHandle(e); };
            track.MouseLeftButtonUp += (_, e) => { if (track.IsMouseCaptured) PlaceHandle(e); track.ReleaseMouseCapture(); };
            track.SizeChanged += (_, __) => DrawRange();
            void TickField(TextBox field, bool start) {
                void Apply() {
                    if (!Media.ReadTime(field.Text, out var seconds)) { Range(); return; }
                    int target = NearestBoundary(times, seconds);
                    if (start) { first.Text = (Math.Min(target, End()) + 1).ToString(); timeline.Value = Start(); } else { last.Text = Math.Max(Start() + 1, target).ToString(); timeline.Value = End(); }
                    Range();
                }
                field.LostKeyboardFocus += (_, __) => Apply();
                field.KeyDown += (_, e) => { if (e.Key == System.Windows.Input.Key.Enter) { Apply(); e.Handled = true; } };
            }
            TickField(startTime, true);
            TickField(endTime, false);
            void Refresh() {
                int index = Index();
                DrawRange();
                image.Source = gif.At(index);
                position.Text = $"Frame {index + 1} / {gif.Frames.Count}      {times[index] / 1000.0:0.00} s";
                timer.Interval = TimeSpan.FromMilliseconds(gif.Frames[index].Delay);
            }
            void Range() {
                DrawRange();
                startTime.Text = Media.Timestamp(times[Start()] / 1000.0);
                endTime.Text = Media.Timestamp(times[End() + 1] / 1000.0);
                if (!gif.Independent(Start()))
                    mode.SelectedIndex = 1;
                hint.Text = $"Selection   {(times[End() + 1] - times[Start()]) / 1000.0:0.00} s   ·   " +
                    (gif.Independent(Start()) ? "Lossless trim available" : "Dependent first frame requires re-encoding");
            }
            void Export() {
                timer.Stop();
                int a = UI.Number(first, 1, gif.Frames.Count) - 1, b = UI.Number(last, a + 1, gif.Frames.Count) - 1;
                string output = UI.Save(win, Path.GetFileNameWithoutExtension(path) + "-trimmed", "GIF|*.gif", Path.GetDirectoryName(path));
                if (string.Equals(Path.GetFullPath(output), Path.GetFullPath(path), StringComparison.OrdinalIgnoreCase))
                    throw new ArgumentException("Choose a different file to keep the original GIF.");
                if (!Path.GetExtension(output).Equals(".gif", StringComparison.OrdinalIgnoreCase))
                    throw new ArgumentException("Choose a GIF file.");
                Store.Write(output, mode.SelectedIndex == 0 ? gif.Trim(a, b) : gif.Reencode(a, b));
                win.Close();
            }
            timeline.ValueChanged += (_, __) => Refresh();
            first.TextChanged += (_, __) => Range();
            last.TextChanged += (_, __) => Range();
            timer.Tick += (_, __) => timeline.Value = Index() >= End() ? Start() : Index() + 1;
            win.Closed += (_, __) => timer.Stop();
            var controls = UI.Wrap(UI.Btn("", () => { timer.Stop(); timeline.Value--; }, "left", tip: "Previous frame"),
                UI.Btn("Play", () => { if (Index() < Start() || Index() >= End()) timeline.Value = Start(); timer.Start(); }, "play"),
                UI.Btn("Pause", timer.Stop, "pause"), UI.Btn("", () => { timer.Stop(); timeline.Value++; }, "right", tip: "Next frame"), position);
            var range = UI.Wrap(UI.Btn("Set start", () => first.Text = (Index() + 1).ToString()), first,
                UI.Btn("Set end", () => last.Text = (Index() + 1).ToString()), last, mode, UI.Btn("Save GIF", Export, "save_2", true));
            var timeFields = UI.Wrap(UI.Label("Start time", 12, "Muted"), startTime, UI.Label("End time", 12, "Muted"), endTime,
                UI.Label("Times snap to frame boundaries", 12, "Tint"));
            win.Content = UI.Box(UI.Dock(image, UI.Label(Path.GetFileName(path), 17, "Ink", true), UI.Col(track, timeline, controls, range, timeFields, hint)), "Card", 14, 0);
            Refresh();
            Range();
            win.ShowDialog();
        }
    }
}
