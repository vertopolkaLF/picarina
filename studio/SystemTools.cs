using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Net.NetworkInformation;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Shapes;
using System.Windows.Threading;
using FilePath = System.IO.Path;

namespace Picarina.Studio {
    static class SystemTools {
        internal static void Inspect() {
            IntPtr h = Capture.ChooseWindow();
            var r = Native.Bounds(h);
            var cls = new StringBuilder(256);
            Native.GetClassName(h, cls, cls.Capacity);
            var thread = Native.GetWindowThreadProcessId(h, out var pid);
            using var process = Process.GetProcessById((int)pid);
            UI.Report(null, "Window information",
                $"{Native.Title(h)}\r\n\r\nApplication   {process.ProcessName}\r\nClass   {cls}\r\n" +
                $"Position   {r.X}, {r.Y}\r\nSize   {r.Width} × {r.Height} px\r\n" +
                $"Window   0x{h.ToInt64():X}\r\nProcess   {pid}\r\nThread   {thread}\r\n" +
                $"Style   0x{Native.GetStyle(h, -16).ToInt64():X}\r\nExtended style   0x{Native.GetStyle(h, -20).ToInt64():X}");
        }
        internal static void Borderless() {
            IntPtr h = Capture.ChooseWindow();
            var bounds = Native.Bounds(h, true);
            var original = Native.GetStyle(h, -16);
            var thread = Native.GetWindowThreadProcessId(h, out var pid);
            var panel = UI.Window("Borderless window", 480, 260);
            var full = UI.Check("Fill the current monitor");
            bool changed = false;
            bool Same() => Native.IsWindow(h) && Native.GetWindowThreadProcessId(h, out uint id) == thread && id == pid;
            void Restore() {
                if (!changed || !Same())
                    return;
                Native.SetStyle(h, -16, original);
                Native.SetWindowPos(h, IntPtr.Zero, bounds.X, bounds.Y, bounds.Width, bounds.Height, 0x34);
                changed = false;
            }
            void Apply() {
                if (!Same())
                    throw new InvalidOperationException("This window is no longer available.");
                var rect = full.IsChecked == true ? System.Windows.Forms.Screen.FromHandle(h).Bounds : bounds;
                long style = original.ToInt64() & ~0x00C40000L;
                Native.SetStyle(h, -16, new IntPtr(style));
                changed = true;
                if (!Native.SetWindowPos(h, IntPtr.Zero, rect.X, rect.Y, rect.Width, rect.Height, 0x34) ||
                    (Native.GetStyle(h, -16).ToInt64() & 0x00C40000L) != 0) {
                    Restore();
                    throw new InvalidOperationException("This application does not allow borderless mode.");
                }
            }
            panel.Content = UI.Box(UI.Col(UI.Heading(Native.Title(h)), full,
                UI.Label("Closing this controller restores the original frame and position.", 12, "Muted"),
                UI.Wrap(UI.Btn("Apply", Apply, "fullscreen", true), UI.Btn("Restore", Restore, "restore"))), "Card", 16, 0);
            panel.Closed += (_, __) => Restore();
            panel.ShowDialog();
        }
        internal static void Network() {
            var w = UI.Window("Network monitor", 590, 416);
            var devices = NetworkInterface.GetAllNetworkInterfaces().Where(n => n.NetworkInterfaceType != NetworkInterfaceType.Loopback).ToArray();
            if (devices.Length == 0)
                throw new InvalidOperationException("No network interfaces available.");
            int selected = Array.FindIndex(devices, n => n.OperationalStatus == OperationalStatus.Up);
            var choice = UI.Choice(devices.Select(n => n.Name), selected);
            var incoming = UI.Label("", 25, "Tint", true);
            var outgoing = UI.Label("", 25, "Ink", true);
            var totals = UI.Label("", 13, "Muted");
            var graph = new Canvas { Height = 122, ClipToBounds = true, Background = UI.B("Base"), Margin = new Thickness(4) };
            var samples = new Queue<(double down, double up)>();
            long down = 0, up = 0;
            var elapsed = new Stopwatch();
            string Rate(double bytes) => bytes > 1024 * 1024 ? $"{bytes / 1048576:0.00} MB/s" : $"{Math.Max(0, bytes) / 1024:0.0} KB/s";
            void Tick() {
                var adapter = devices[choice.SelectedIndex];
                var stats = adapter.GetIPStatistics();
                double time = elapsed.Elapsed.TotalSeconds;
                var current = (down: time > .1 ? (stats.BytesReceived - down) / time : 0, up: time > .1 ? (stats.BytesSent - up) / time : 0);
                down = stats.BytesReceived;
                up = stats.BytesSent;
                elapsed.Restart();
                incoming.Text = "Receive   " + Rate(current.down);
                outgoing.Text = "Send   " + Rate(current.up);
                totals.Text = $"{adapter.OperationalStatus}    {down / 1048576.0:N1} MB received    {up / 1048576.0:N1} MB sent";
                samples.Enqueue(current);
                if (samples.Count > 60)
                    samples.Dequeue();
                double max = Math.Max(1, samples.Max(v => Math.Max(v.down, v.up)));
                graph.Children.Clear();
                foreach (bool receive in new[] { true, false }) {
                    var line = new Polyline { Stroke = UI.B(receive ? "Accent" : "Ink"), StrokeThickness = 2 };
                    int x = 60 - samples.Count;
                    foreach (var s in samples)
                        line.Points.Add(new Point(x++ * graph.ActualWidth / 59,
                        120 - (receive ? s.down : s.up) * 115 / max));
                    graph.Children.Add(line);
                }
            }
            var timer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
            timer.Tick += (_, __) => { try { Tick(); } catch (NetworkInformationException) { totals.Text = "Interface unavailable."; } };
            choice.SelectionChanged += (_, __) => { samples.Clear(); elapsed.Reset(); Tick(); };
            w.Content = UI.Box(UI.Col(UI.Heading("Traffic over the last minute"), choice, incoming, outgoing, graph, totals), "Card", 14, 0);
            w.Closed += (_, __) => timer.Stop();
            Tick();
            timer.Start();
            w.ShowDialog();
        }
        internal static void MonitorTest() {
            var screens = System.Windows.Forms.Screen.AllScreens;
            var select = UI.Choice(screens.Select((s, i) => $"Display {i + 1}    {s.Bounds.Width} × {s.Bounds.Height}"));
            if (!UI.Form(null, "Monitor test", UI.Col(select, UI.Label(
                "Click or use arrow keys to change the pattern. Press Esc or right-click to exit.", 13, "Muted")), "Start", height: 254))
                return;
            var r = screens[select.SelectedIndex].Bounds;
            var w = UI.Window("Monitor test", 720, 480);
            w.WindowStyle = WindowStyle.None;
            w.ResizeMode = ResizeMode.NoResize;
            w.Topmost = true;
            w.Cursor = Cursors.None;
            w.WindowStartupLocation = WindowStartupLocation.Manual;
            w.SourceInitialized += (_, __) => Native.SetWindowPos(new WindowInteropHelper(w).Handle, IntPtr.Zero, r.X, r.Y, r.Width, r.Height, 0x04);
            var check = new DrawingGroup();
            using (var dc = check.Open()) {
                dc.DrawRectangle(Brushes.Black, null, new Rect(0, 0, 2, 2));
                dc.DrawRectangle(Brushes.White, null, new Rect(0, 0, 1, 1));
                dc.DrawRectangle(Brushes.White, null, new Rect(1, 1, 1, 1));
            }
            Brush[] patterns ={Brushes.White,Brushes.Black,Brushes.Red,Brushes.Lime,Brushes.Blue,Brushes.Gray,
                new LinearGradientBrush(Colors.Black,Colors.White,0),
                new DrawingBrush(check) { TileMode=TileMode.Tile,ViewportUnits=BrushMappingMode.Absolute,Viewport=new Rect(0,0,16,16) }};
            int n = 0;
            void Show(int by) { n = (n + patterns.Length + by) % patterns.Length; w.Background = patterns[n]; }
            w.KeyDown += (_, e) => { if (e.Key == Key.Escape) w.Close(); else Show(e.Key == Key.Left ? -1 : 1); };
            w.MouseLeftButtonUp += (_, __) => Show(1);
            w.MouseRightButtonUp += (_, __) => w.Close();
            Show(0);
            w.ShowDialog();
        }
        // Watching is scoped to this visible controller. Ignore pre-existing files
        // and wait for an exclusive read so a partial write is not converted.
        internal static void Watch(Settings prefs) {
            string dir = UI.Folder();
            var win = UI.Window("Watch folder", 622, 430);
            var path = UI.Input(FilePath.Combine(dir, "Processed"));
            var format = UI.Choice(Raster.Formats, Array.IndexOf(Raster.Formats, prefs.Format));
            var log = UI.Input("", multiline: true);
            log.IsReadOnly = true;
            var pending = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
            using var watch = new FileSystemWatcher(dir) { IncludeSubdirectories = false, NotifyFilter = NotifyFilters.FileName };
            var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(650) };
            var status = UI.Label("Choose a separate output folder, then start watching.", 12, "Muted");
            bool busy = false, closed = false;
            void Enqueue(string file) {
                string ext = FilePath.GetExtension(file).TrimStart('.').ToLowerInvariant();
                if (Raster.Formats.Contains(ext) || new[] { "jpeg", "tif", "svg", "heic" }.Contains(ext))
                    win.Dispatcher.BeginInvoke(new Action(() => { if (watch.EnableRaisingEvents) pending[file] = 0; }));
            }
            watch.Created += (_, e) => Enqueue(e.FullPath);
            watch.Renamed += (_, e) => Enqueue(e.FullPath);
            watch.Error += (_, e) => win.Dispatcher.BeginInvoke(new Action(() => status.Text = e.GetException().Message));
            void Start() {
                if (!FilePath.IsPathRooted(path.Text) || string.Equals(FilePath.GetFullPath(path.Text).TrimEnd('\\'), dir.TrimEnd('\\'), StringComparison.OrdinalIgnoreCase))
                    throw new ArgumentException("Use a separate destination folder.");
                Directory.CreateDirectory(path.Text);
                path.IsEnabled = format.IsEnabled = false;
                watch.EnableRaisingEvents = true;
                timer.Start();
                status.Text = "Watching for new images. Closing this window stops processing.";
            }
            timer.Tick += async (_, __) => {
                if (busy || pending.Count == 0)
                    return;
                busy = true;
                string file = pending.Keys.First(), folder = path.Text, ext = "." + (string)format.SelectedItem;
                int attempts = pending[file] + 1;
                try {
                    string output = await Task.Run(() => {
                        using (var stream = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.None))
                            if (stream.Length == 0)
                                throw new IOException("Empty file");
                        return Store.Unique(folder, FilePath.GetFileNameWithoutExtension(file), ext, Raster.Encode(Raster.Load(file), ext, prefs.Quality));
                    });
                    log.AppendText("Saved " + output + Environment.NewLine);
                    pending.Remove(file);
                } catch (Exception e) {
                    if (attempts >= 12) { log.AppendText("Skipped " + file + "   " + e.Message + Environment.NewLine); pending.Remove(file); } else
                        pending[file] = attempts;
                } finally {
                    busy = false;
                    if (closed)
                        win.Close();
                }
            };
            win.Closing += (_, e) => {
                watch.EnableRaisingEvents = false;
                timer.Stop();
                closed = true;
                if (busy) { e.Cancel = true; status.Text = "Finishing the current file…"; }
            };
            var controls = UI.Col(UI.Heading("Watch folder"), UI.Label(dir, 13, "Muted"),
                UI.Field("Output", UI.Dock(path, right: UI.Btn("Browse", () => { if (path.IsEnabled) path.Text = UI.Folder(path.Text); }))),
                UI.Field("Format", format), status);
            win.Content = UI.Box(UI.Dock(log, controls, UI.Wrap(UI.Btn("Start watching", Start, "play", true), UI.Btn("Stop and close", win.Close, "stop"))), "Card", 14, 0);
            win.ShowDialog();
        }
    }
}
