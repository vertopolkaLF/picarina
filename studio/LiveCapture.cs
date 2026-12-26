using System;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Threading;

namespace Picarina.Studio {
    // A second press of the same global hotkey signals this producer. Never
    // terminate a recording process: the encoder must finalize its container.
    sealed class SessionBar : IDisposable {
        readonly EventWaitHandle stop;
        internal readonly bool Existing;
        internal readonly Window Window;
        readonly TextBlock label;
        readonly Button pause;
        readonly DispatcherTimer poll;
        bool closing;
        internal bool Stopped { get; private set; }
        internal bool Paused { get; private set; }
        internal bool Cancelled { get; private set; }
        internal SessionBar(string command) {
            stop = new EventWaitHandle(false, EventResetMode.AutoReset, @"Local\Picarina.Stop." + command, out bool created);
            Existing = !created;
            if (Existing) { stop.Set(); return; }
            Window = UI.Window("Capture in progress", 445, 72);
            Window.MinHeight = 0;
            Window.MinWidth = 0;
            Window.Height = 66;
            Window.Width = 448;
            Window.WindowStyle = WindowStyle.None;
            Window.ResizeMode = ResizeMode.NoResize;
            Window.Topmost = true;
            Window.ShowInTaskbar = false;
            Window.ShowActivated = false;
            Window.AllowsTransparency = true;
            Window.Background = System.Windows.Media.Brushes.Transparent;
            Window.WindowStartupLocation = WindowStartupLocation.Manual;
            label = UI.Label("Preparing", 13, "Tint", true);
            label.TextTrimming = TextTrimming.CharacterEllipsis;
            label.TextWrapping = TextWrapping.NoWrap;
            label.MouseLeftButtonDown += (_, e) => { if (e.LeftButton == System.Windows.Input.MouseButtonState.Pressed) Window.DragMove(); };
            pause = UI.Btn("Pause", Toggle, "pause");
            var end = UI.Btn("Finish", Finish, "stop", true);
            var cancel = UI.Btn("", Cancel, "close", tip: "Discard and stop");
            var card = UI.Box(UI.Dock(label, right: UI.Row(pause, end, cancel)), "Card", 10);
            card.BorderThickness = new Thickness(1);
            card.BorderBrush = UI.B("Rim");
            Window.Content = card;
            Window.Closing += (_, e) => { if (!closing) { Cancel(); e.Cancel = true; } };
            Window.KeyDown += (_, e) => { if (e.Key == System.Windows.Input.Key.Escape) Cancel(); };
            poll = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(100) };
            poll.Tick += (_, __) => { if (stop.WaitOne(0)) Finish(); };
        }
        void Toggle() {
            Paused = !Paused;
            pause.Content = Paused ? "Resume" : "Pause";
        }
        void Cancel() { Cancelled = true; Finish(); }
        void Finish() { Stopped = true; pause.IsEnabled = false; label.Text = "Finishing…"; }
        internal void Say(string text) { if (!Stopped) label.Text = text; }
        internal async Task Wait(int ms) {
            var timer = Stopwatch.StartNew();
            while (!Stopped && timer.ElapsedMilliseconds < ms) {
                if (Paused) {
                    timer.Stop();
                    while (Paused && !Stopped)
                        await Task.Delay(80);
                    timer.Start();
                }
                int slice = (int)Math.Min(100, ms - timer.ElapsedMilliseconds);
                if (slice > 0)
                    await Task.Delay(slice);
            }
        }
        internal void Run(Rectangle rect, Func<Task> work, bool canPause = true) {
            if (Existing)
                return;
            var area = SystemParameters.WorkArea;
            Window.Top = area.Top + 14;
            Window.Left = area.Right - Window.Width - 14;
            if (!canPause)
                pause.Visibility = Visibility.Collapsed;
            Exception error = null;
            Window.ContentRendered += async (_, __) => {
                if (poll.IsEnabled)
                    return;
                try {
                    IntPtr h = new WindowInteropHelper(Window).Handle;
                    bool excluded = Native.SetWindowDisplayAffinity(h, 0x11);
                    var bounds = Native.Bounds(h, true);
                    var screen = System.Windows.Forms.Screen.FromRectangle(rect).WorkingArea;
                    int x = Math.Min(screen.Right - bounds.Width - 6, Math.Max(screen.Left + 6, rect.Right - bounds.Width));
                    int y = rect.Top - bounds.Height - 8;
                    if (y < screen.Top)
                        y = rect.Bottom + 8;
                    if (y + bounds.Height <= screen.Bottom)
                        Native.SetWindowPos(h, IntPtr.Zero, x, y, bounds.Width, bounds.Height, 0x14);
                    else if (!excluded && bounds.IntersectsWith(rect))
                        throw new InvalidOperationException("Select a smaller area with room for the recording controls.");
                    poll.Start();
                    Native.DwmFlush();
                    await work();
                } catch (Exception ex) { error = ex; } finally { poll.Stop(); closing = true; Window.Close(); }
            };
            Window.ShowDialog();
            if (error != null)
                throw error;
            if (Cancelled)
                throw new OperationCanceledException();
        }
        public void Dispose() { poll?.Stop(); stop.Dispose(); }
    }

    static class LiveCapture {
        internal static void Auto(Settings prefs) {
            using var bar = new SessionBar("auto");
            if (bar.Existing)
                return;
            int interval = prefs.Interval, count = prefs.AutoCount;
            var where = UI.Choice(new[] { "Area", "Active monitor", "Desktop", "Last region", "Active window" });
            var seconds = UI.Input(interval.ToString());
            var amount = UI.Input(count.ToString());
            var path = UI.Input(prefs.Folder);
            if (!UI.Form(null, "Auto capture", UI.Col(UI.Field("Source", where), UI.Field("Interval in seconds", seconds),
                UI.Field("Capture count", amount), UI.Dock(path, right: UI.Btn("Browse", () => path.Text = UI.Folder(path.Text))),
                UI.Label("Frames are saved as individual files. Stopping keeps completed files.", 12, "Muted")),
                "Select and start", () => {
                    count = UI.Number(amount, 1, 10000);
                    interval = UI.Number(seconds, 1, 86400);
                    if (!Path.IsPathRooted(path.Text))
                        throw new ArgumentException("Choose a full folder path.");
                }, height: 364))
                return;
            prefs.Folder = path.Text;
            var first = Capture.Get(new[] { "area", "monitor", "desktop", "last", "window" }[where.SelectedIndex], Native.GetForegroundWindow(), prefs);
            if (first.Override != null) { Workflow.Start("area", first, prefs); return; }
            int saved = 0;
            bar.Run(first.Region, async () => {
                for (int i = 0; i < count && !bar.Stopped; ++i) {
                    int index = i + 1;
                    bar.Say($"Saving {index} of {count}");
                    var image = i == 0 ? first.Image : Capture.Grab(first.Region, prefs.Cursor).Image;
                    await Task.Run(() => Store.Save(image, prefs, index: index));
                    saved++;
                    bar.Say($"{saved} of {count} saved");
                    if (i + 1 < count)
                        await bar.Wait(interval * 1000);
                }
            });
            if (saved > 0)
                Workflow.Toast(first.Image, $"{saved} files saved", prefs);
        }

        internal static bool Wheel(IntPtr target, System.Drawing.Point point, int step) {
            int wp = unchecked((step * 120) << 16);
            int lp = unchecked((point.Y << 16) | (point.X & 65535));
            return Native.PostMessage(target, 0x20A, new IntPtr(wp), new IntPtr(lp));
        }
        internal static void Scroll(Settings prefs, bool? upwards = null, Flow profile = null) {
            bool reverse = upwards ?? prefs.ReverseScroll;
            using var bar = new SessionBar("scroll");
            if (bar.Existing)
                return;
            var first = Capture.Select("scroll");
            if (first.Override != null) { Workflow.Start("area", first, prefs, profile); return; }
            var rect = first.Region;
            var point = new System.Drawing.Point(rect.Left + rect.Width / 2, rect.Top + rect.Height / 2);
            var target = Native.WindowFromPoint(point);
            if (target == IntPtr.Zero)
                throw new InvalidOperationException("Choose a visible scrolling panel.");
            using var stitch = new Stitcher(Raster.Pixels(first.Image), rect.Width, rect.Height, prefs.ScrollLimit, reverse);
            var delay = UI.Clamp(prefs.ScrollDelay, 100, 5000);
            var step = UI.Clamp(prefs.ScrollStep, 1, 20) * (reverse ? 1 : -1);
            string warning = null;
            bar.Run(rect, async () => {
                int consecutive = 0;
                while (!bar.Stopped) {
                    bar.Say((prefs.ManualScroll ? "Scroll manually" : "Scrolling") + $"   {stitch.Height:N0} px");
                    if (!prefs.ManualScroll) {
                        if (!Native.IsWindow(target)) { warning = "The target window closed."; break; }
                        if (!Wheel(target, point, step)) {
                            warning = "Scrolling was blocked. Try manual scrolling in Capture settings.";
                            break;
                        }
                    }
                    await bar.Wait(delay);
                    if (bar.Stopped)
                        break;
                    var result = await Task.Run(() => stitch.Append(Native.ScreenPixels(rect, false)));
                    if (result == Stitch.Appended) { consecutive = 0; continue; }
                    if (result == Stitch.Limit) { warning = "The configured height or image size limit was reached."; break; }
                    if (result == Stitch.Mismatch) {
                        // Give kinetic scrolling and lazy-loaded content one chance to settle.
                        await bar.Wait(delay);
                        if (bar.Stopped)
                            break;
                        result = await Task.Run(() => stitch.Append(Native.ScreenPixels(rect, false)));
                        if (result == Stitch.Appended) { consecutive = 0; continue; }
                        if (result == Stitch.Mismatch || result == Stitch.Limit) {
                            warning = "Could not match another frame. Try a smaller scroll step or select only moving content.";
                            break;
                        }
                    }
                    if (!prefs.ManualScroll && ++consecutive >= 2)
                        break;
                }
            });
            if (stitch.Frames == 1)
                throw new InvalidOperationException(warning ?? "No scrolling detected. Try manual scrolling or a different area.");
            if (warning != null)
                MessageBox.Show(warning + " The matched part will open in the editor.", "Picarina");
            Workflow.Start("scroll", new CaptureFrame(rect, stitch.Build()), prefs, profile);
        }
    }
}
