// Invoked by tools/StudioTests.py on a newly created, never-activated desktop.
// Never fall back to recording the desktop, even if the test window is missing.
using System;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading.Tasks;
using Forms = System.Windows.Forms;

namespace Picarina.Studio {
    static class LiveTests {
        [DllImport("user32.dll")] static extern IntPtr GetThreadDesktop(uint thread);
        [DllImport("kernel32.dll")] static extern uint GetCurrentThreadId();
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        static extern bool GetUserObjectInformation(IntPtr obj, int type, StringBuilder value, int size, out int needed);

        sealed class TestWindow : Forms.Form {
            internal int Offset;
            internal TestWindow() {
                Text = "Picarina-Test-" + Guid.NewGuid().ToString("N");
                StartPosition = Forms.FormStartPosition.Manual;
                FormBorderStyle = Forms.FormBorderStyle.None;
                Bounds = new Rectangle(30, 30, 320, 200);
                ShowInTaskbar = false;
            }
            protected override void OnMouseWheel(Forms.MouseEventArgs e) {
                Offset = Math.Min(216, Math.Max(0, Offset - e.Delta / 120 * 18));
                Invalidate();
                Update();
            }
            protected override void OnPaint(Forms.PaintEventArgs e) {
                var g = e.Graphics;
                g.Clear(Color.FromArgb(44, 90, 160));
                for (int i = 0; i < 180; ++i) {
                    int y = Offset + i;
                    using var pen = new Pen(Color.FromArgb((y * 113 + 25) % 255, (y * 17 + 44) % 251, (y * 97 + 5) % 255));
                    g.DrawLine(pen, 0, i + 10, 319, i + 10);
                }
            }
            internal byte[] Pixels() {
                using var buffer = new Bitmap(320, 200, PixelFormat.Format32bppArgb);
                DrawToBitmap(buffer, new Rectangle(0, 0, 320, 200));
                var data = buffer.LockBits(new Rectangle(0, 0, 320, 200), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
                var result = new byte[320 * 200 * 4];
                Marshal.Copy(data.Scan0, result, 0, result.Length);
                buffer.UnlockBits(data);
                return result;
            }
        }

        static System.Collections.Generic.IEnumerable<T> Descendants<T>(System.Windows.DependencyObject parent) where T : System.Windows.DependencyObject {
            for (int i = 0; i < System.Windows.Media.VisualTreeHelper.GetChildrenCount(parent); ++i) {
                var child = System.Windows.Media.VisualTreeHelper.GetChild(parent, i);
                if (child is T current)
                    yield return current;
                foreach (var nested in Descendants<T>(child))
                    yield return nested;
            }
        }
        static void Press(System.Windows.Window win, string name) {
            var b = Descendants<System.Windows.Controls.Button>(win).First(item =>
                System.Windows.Automation.AutomationProperties.GetName(item).StartsWith(name, StringComparison.Ordinal));
            if (!b.IsEnabled)
                throw new Exception("Disabled button " + name);
            b.RaiseEvent(new System.Windows.RoutedEventArgs(System.Windows.Controls.Button.ClickEvent));
        }
        static async Task Until(Func<bool> predicate, string message) {
            var elapsed = Stopwatch.StartNew();
            while (!predicate()) {
                if (elapsed.Elapsed.TotalSeconds > 9)
                    throw new TimeoutException(message);
                await Task.Delay(80);
            }
        }
        static void ReviewWindow(string log) {
            var sample = Raster.Draw(650, 180, dc => {
                dc.DrawRectangle(System.Windows.Media.Brushes.White, null, new System.Windows.Rect(0, 0, 650, 180));
                var line = new System.Windows.Media.FormattedText("Picarina screenshot", System.Globalization.CultureInfo.InvariantCulture,
                    System.Windows.FlowDirection.LeftToRight, new System.Windows.Media.Typeface("Arial"), 46,
                    System.Windows.Media.Brushes.Black, 1);
                dc.DrawText(line, new System.Windows.Point(24, 22));
                dc.DrawText(line, new System.Windows.Point(24, 94));
            });
            var review = OcrReview.Build(sample, new Settings());
            Exception error = null;
            review.ContentRendered += async (_, __) => {
                try {
                    var output = Descendants<System.Windows.Controls.TextBox>(review).Single();
                    await Until(() => !output.IsReadOnly && output.Text.Contains("Picarina"), "No editable OCR result");
                    var menus = Descendants<System.Windows.Controls.ComboBox>(review).ToArray();
                    menus[0].SelectedItem = "en-US";
                    menus[1].SelectedIndex = 3;
                    var join = Descendants<System.Windows.Controls.CheckBox>(review).First();
                    join.IsChecked = true;
                    join.RaiseEvent(new System.Windows.RoutedEventArgs(System.Windows.Controls.CheckBox.ClickEvent));
                    await Until(() => !output.IsReadOnly && output.Text.Contains("Picarina") && !output.Text.Contains("\n"), "Changing recognition settings did not update the text");
                    output.Text = "corrected";
                    await Task.Delay(140);
                    if (output.Text != "corrected")
                        throw new Exception("Stale OCR overwrote user corrections");
                } catch (Exception ex) { error = ex; } finally { review.Close(); }
            };
            review.ShowDialog();
            if (error != null)
                throw error;
            File.AppendAllText(log, "Local OCR review, language selection, scaling, line joining and editing passed\r\n");
        }
        static void MediaWindows(string folder, string log) {
            var app = new System.Windows.Application { ShutdownMode = System.Windows.ShutdownMode.OnExplicitShutdown };
            UI.Initialize(app);
            if (Environment.GetEnvironmentVariable("PICARINA_TEST_OCR") == "1")
                ReviewWindow(log);
            var ff = Media.Encoder(new Settings());
            var file = Path.Combine(folder, "silent UI fixture.mp4");
            Task.Run(() => Media.Run(ff, $"-f lavfi -i testsrc2=size=320x180:rate=24:duration=4 -c:v libx264 -pix_fmt yuv420p -an \"{file}\"")).GetAwaiter().GetResult();
            Exception error = null;
            (double start, double end, bool copy) chosen = (0, 0, false);
            var trim = Media.TrimWindow(ff, file, (a, b, c) => chosen = (a, b, c));
            trim.ContentRendered += async (_, __) => {
                try {
                    await Until(() => Descendants<System.Windows.Controls.Image>(trim).Count(view => view.Source != null) == 13, "Timeline did not load all 12 frames and preview.");
                    var seek = Descendants<System.Windows.Controls.Slider>(trim).First();
                    seek.Value = .625;
                    Press(trim, "Set start");
                    seek.Value = 2.75;
                    Press(trim, "Set end");
                    await Task.Delay(520);
                    Press(trim, "Trim");
                } catch (Exception ex) { error = ex; trim.Close(); }
            };
            trim.ShowDialog();
            if (error != null)
                throw error;
            if (chosen != (.625, 2.75, true))
                throw new Exception("Timeline cut fields did not match selected times.");
            File.AppendAllText(log, "12-frame timeline, precise preview and cut points passed\r\n");
            var player = Media.PlayerWindow(file);
            player.ContentRendered += async (_, __) => {
                try {
                    var media = Descendants<System.Windows.Controls.MediaElement>(player).Single();
                    await Until(() => media.NaturalDuration.HasTimeSpan && media.NaturalVideoWidth == 320, "Windows media file did not open.");
                    Press(player, "Pause");
                    var seek = Descendants<System.Windows.Controls.Slider>(player).First(s => s.Maximum > 1);
                    seek.Value = 1;
                    await Task.Delay(160);
                    Press(player, "Next frame");
                    await Task.Delay(180);
                    if (media.Position.TotalSeconds <= 1 || media.Position.TotalSeconds > 1.1)
                        throw new Exception("Frame stepping produced " + media.Position);
                    Press(player, "Previous frame");
                    Press(player, "Mute");
                    if (!media.IsMuted)
                        throw new Exception("Mute failed.");
                    Press(player, "Unmute");
                    Press(player, "Full screen");
                    if (player.WindowStyle != System.Windows.WindowStyle.None)
                        throw new Exception("Full screen failed.");
                    Press(player, "Exit full screen");
                    Press(player, "Stop");
                } catch (Exception ex) { error = ex; } finally { player.Close(); }
            };
            player.ShowDialog();
            if (error != null)
                throw error;
            File.AppendAllText(log, "Silent video playback, seek, frame stepping, mute and full screen passed\r\n");
        }

        internal static int Run(string folder) {
            var name = new StringBuilder(256);
            if (!GetUserObjectInformation(GetThreadDesktop(GetCurrentThreadId()), 2, name, 512, out _) ||
                !name.ToString().StartsWith("PicarinaBench-", StringComparison.Ordinal))
                return 3;
            var log = Path.Combine(folder, "live-test.txt");
            try {
                using var form = new TestWindow();
                Exception error = null;
                form.Shown += async (_, __) => {
                    try {
                        using var stitch = new Stitcher(form.Pixels(), 320, 200, 2000);
                        for (int i = 1; i <= 4; ++i) {
                            if (!LiveCapture.Wheel(form.Handle, new Point(120, 110), -3))
                                throw new Exception("Window refused the wheel");
                            await Task.Delay(125);
                            if (form.Offset != 54 * i)
                                throw new Exception("Wheel did not scroll the test canvas.");
                            if (stitch.Append(form.Pixels()) != Stitch.Appended)
                                throw new Exception("Could not match a scrolling frame.");
                        }
                        if (stitch.Height != 416 || stitch.Build().PixelHeight != 416)
                            throw new Exception("Incorrect stitched height.");
                        File.AppendAllText(log, "Live window scroll and 416-row stitch passed\r\n");
                        var prefs = new Settings { CaptureMouse = false, Fps = 12, GifFps = 8 };
                        string ff = Media.Encoder(prefs);
                        foreach (bool gif in new[] { false, true }) {
                            string target = Path.Combine(folder, gif ? "test-gif.mkv" : "test-mp4.mkv");
                            string args = Media.CaptureArguments(new Rectangle(0, 0, 320, 200), prefs, gif, target)
                                .Replace("-i desktop", "-i title=" + form.Text);
                            if (args.Contains("desktop") || !args.Contains("-i title=Picarina-Test-"))
                                throw new Exception("Expected a private window handle only.");
                            var timer = Stopwatch.StartNew();
                            await Media.Run(ff, args, () => timer.ElapsedMilliseconds > 1200);
                            if (!File.Exists(target) || new FileInfo(target).Length < 200)
                                throw new Exception("Missing recorder output");
                            var samples = await Media.Samples(ff, target, 0, 0, 320, 3, () => false, _ => { });
                            if (samples.frames.Count < 2 || samples.frames.Any(frame => frame.PixelWidth != 320 || frame.PixelHeight != 200))
                                throw new Exception("The frame dimensions or duration are wrong.");
                            var colors = Raster.Pixels(samples.frames[1]);
                            int min = 255, max = 0;
                            for (int i = 0; i < colors.Length; i += 4) { min = Math.Min(min, colors[i]); max = Math.Max(max, colors[i]); }
                            if (max - min < 35)
                                throw new Exception("Inactive GDI surface returned no test colors.");
                            File.AppendAllText(log, "GDI recording of synthetic window at " + (gif ? 8 : 12) + " fps and graceful stop passed\r\n");
                        }
                    } catch (Exception ex) { error = ex; } finally { form.Close(); }
                };
                Forms.Application.Run(form);
                if (error != null)
                    throw error;
                MediaWindows(folder, log);
                return 0;
            } catch (Exception ex) {
                File.AppendAllText(log, ex.ToString());
                return 1;
            }
        }
    }
}
