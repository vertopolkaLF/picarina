using System;
using System.Diagnostics;
using System.IO;
using System.IO.MemoryMappedFiles;
using System.Text;
using System.Windows;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace Picarina.Studio {
    // The Blood session owns the visible UI. Studio keeps the exact rendered
    // frame and the callbacks alive only until the user chooses or dismisses.
    static class BloodUI {
        const int Header = 20;
        static int pending;
        static bool running;

        internal static int Run(Application app) {
            if (pending == 0 && app.Windows.Count == 0) return 0;
            running = true;
            if (pending == 0) app.ShutdownMode = ShutdownMode.OnLastWindowClose;
            return app.Run();
        }

        static void Send(object request, byte[] pixels, Action<int> answer) {
            string token = Guid.NewGuid().ToString("N");
            byte[] json = Encoding.UTF8.GetBytes(Store.Json().Serialize(request));
            if (json.Length > 1048576) throw new InvalidOperationException("The UI request is too large.");
            var file = MemoryMappedFile.CreateNew(@"Local\Picarina.UI." + token, Header + json.Length + pixels.Length);
            MemoryMappedViewAccessor view = null;
            Process client = null;
            var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(40) };
            void Dispose() {
                timer.Stop();
                client?.Dispose();
                view?.Dispose();
                file.Dispose();
            }
            try {
                view = file.CreateViewAccessor();
                view.Write(0, 0x31554950);
                view.Write(4, json.Length);
                view.Write(8, pixels.Length);
                view.WriteArray(Header, json, 0, json.Length);
                if (pixels.Length > 0) view.WriteArray(Header + json.Length, pixels, 0, pixels.Length);
                using var launcher = Process.Start(new ProcessStartInfo(Path.Combine(UI.Directory, "picarina.exe"),
                    "--studio-ui " + token) { UseShellExecute = false, CreateNoWindow = true });
            } catch { Dispose(); throw; }

            var app = Application.Current;
            app.ShutdownMode = ShutdownMode.OnExplicitShutdown;
            pending++;
            var elapsed = Stopwatch.StartNew();
            timer.Tick += (_, __) => {
                int choice = view.ReadInt32(16);
                if (choice == 0) {
                    int pid = view.ReadInt32(12);
                    if (pid == 0 && elapsed.ElapsedMilliseconds < 10000) return;
                    if (pid > 0) {
                        try {
                            client ??= Process.GetProcessById(pid);
                            if (!client.HasExited) return;
                        } catch (ArgumentException) { }
                    }
                    choice = 5;
                }
                Dispose();
                try { answer(choice); }
                finally {
                    if (--pending == 0 && running) {
                        if (app.Windows.Count == 0) app.Shutdown();
                        else app.ShutdownMode = ShutdownMode.OnLastWindowClose;
                    }
                }
            };
            timer.Start();
        }

        static void Card(BitmapSource image, string title, string verb, int profile, bool ask, bool folder,
                         bool text, bool retry, Action<int> answer) {
            var thumb = Raster.Fit(image, 96);
            var rgba = Raster.Pixels(thumb);
            for (int i = 0; i < rgba.Length; i += 4) {
                byte b = rgba[i];
                rgba[i] = rgba[i + 2];
                rgba[i + 2] = b;
            }
            Send(new {
                kind = "card", title, verb, profile, ask, folder, text, retry,
                w = image.PixelWidth, h = image.PixelHeight, pw = thumb.PixelWidth, ph = thumb.PixelHeight
            }, rgba, answer);
        }

        internal static Flow Choose(BitmapSource image, Settings prefs, Flow source) {
            var wait = new DispatcherFrame();
            int choice = 5;
            Card(image, "After capture", "", source.Id, true, false, false, false,
                value => { choice = value; wait.Continue = false; });
            Dispatcher.PushFrame(wait);
            if (choice == 5) return null;
            if (choice == 17) return source;
            return Workflow.CardFlow(choice, prefs, source);
        }

        internal static void Result(BitmapSource image, string title, Settings prefs, string text, string file,
                                    Action retryCopy, string verb) {
            Card(image, title, verb, 0, false, file != null, text != null, retryCopy != null, choice => {
                switch (choice) {
                    case 5: return;
                    case 14 when retryCopy != null:
                        try { retryCopy(); }
                        catch (ClipboardBusyException) { Result(image, title, prefs, text, file, retryCopy, verb); return; }
                        Result(image, "Screenshot", prefs, text, file, null, "Copied");
                        return;
                    case 15 when file != null: Workflow.Reveal(file); return;
                    case 16 when text != null: UI.Report(null, "Copied text", text); return;
                }
                var frame = new CaptureFrame(new System.Drawing.Rectangle(0, 0, image.PixelWidth, image.PixelHeight), image);
                if (choice == 2) Workflow.Start("capture-pin", frame, prefs);
                else if (choice == 3) Workflow.Start("capture-save", frame, prefs);
                else Workflow.Start("area", frame, prefs, Workflow.CardFlow(choice, prefs));
            });
        }
    }
}
