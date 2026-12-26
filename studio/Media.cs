using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Rectangle = System.Drawing.Rectangle;

namespace Picarina.Studio {
    static partial class Media {
        const string Videos = "Video and animation|*.mp4;*.mkv;*.mov;*.avi;*.webm;*.gif;*.webp;*.apng;*.m4v;*.wmv;*.mpeg;*.mpg|All files|*.*";
        const string GifFilter = "split[gif_a][gif_b];[gif_a]palettegen=stats_mode=diff[pal];[gif_b][pal]paletteuse=dither=sierra2_4a";
        static readonly string[] Presets = { "ultrafast", "superfast", "veryfast", "faster", "fast", "medium", "slow" };
        internal static string Encoder(Settings settings) {
            if (!string.IsNullOrWhiteSpace(settings.FFmpeg)) {
                string exe = settings.FFmpeg;
                if (Path.IsPathRooted(exe) && File.Exists(exe) && Path.GetFileName(exe).Equals("ffmpeg.exe", StringComparison.OrdinalIgnoreCase))
                    return exe;
            } else {
                var paths = (Environment.GetEnvironmentVariable("PATH") ?? "").Split(';').Select(p => p.Trim('"'));
                foreach (string dir in new[] { UI.Directory }.Concat(paths)) {
                    if (string.IsNullOrWhiteSpace(dir) || !Path.IsPathRooted(dir))
                        continue;
                    string file = Path.Combine(dir, "ffmpeg.exe");
                    if (File.Exists(file))
                        return file;
                }
            }
            throw new FileNotFoundException("FFmpeg is required for recording and video tools. Select ffmpeg.exe in Capture settings under Recording.");
        }
        internal static string[] AudioNames(string log) {
            // FFmpeg writes device discovery to stderr and returns a non-zero
            // status because -list_devices intentionally opens no input.
            var names = new List<string>();
            bool audio = false;
            foreach (var raw in log.Split('\n')) {
                string line = raw.Trim();
                if (line.Contains("DirectShow audio devices")) { audio = true; continue; }
                if (line.Contains("DirectShow video devices")) { audio = false; continue; }
                if (line.Contains("Alternative name") || line.EndsWith("(video)", StringComparison.OrdinalIgnoreCase))
                    continue;
                if (!audio && !line.EndsWith("(audio)", StringComparison.OrdinalIgnoreCase))
                    continue;
                int start = line.IndexOf('"'), end = line.LastIndexOf('"');
                if (start >= 0 && end > start + 1)
                    names.Add(line.Substring(start + 1, end - start - 1));
            }
            return names.Distinct(StringComparer.Ordinal).ToArray();
        }
        internal static async Task<string[]> AudioInputs(Settings settings) {
            string exe = Encoder(settings);
            var info = new ProcessStartInfo(exe, "-hide_banner -nostdin -list_devices true -f dshow -i dummy") {
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardError = true,
                StandardErrorEncoding = Encoding.UTF8,
                WorkingDirectory = Path.GetDirectoryName(exe)
            };
            using var process = Process.Start(info);
            string log = await process.StandardError.ReadToEndAsync();
            await Task.Run(() => process.WaitForExit());
            return AudioNames(log);
        }
        static string Quote(string s) {
            if (s.IndexOfAny(new[] { '"', '\n', '\r', '\0' }) >= 0)
                throw new ArgumentException("Invalid media path or device name.");
            return "\"" + s + "\"";
        }
        static Process Start(string exe, string args) {
            var info = new ProcessStartInfo(exe, "-hide_banner -loglevel error -nostats -y " + args) {
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardError = true,
                RedirectStandardInput = true,
                WorkingDirectory = Path.GetDirectoryName(exe)
            };
            return Process.Start(info);
        }
        static void Check(Process p, string errors) {
            if (p.ExitCode != 0)
                throw new InvalidOperationException("FFmpeg could not finish.\n" +
                (string.IsNullOrWhiteSpace(errors) ? "Check the selected device, codec and file permissions." :
                errors.Trim().Substring(0, Math.Min(900, errors.Trim().Length))));
        }
        internal static async Task Run(string exe, string args, Func<bool> stop = null) {
            using var process = Start(exe, args);
            var errors = process.StandardError.ReadToEndAsync();
            bool closing = false;
            while (!process.HasExited) {
                if (!closing && stop?.Invoke() == true) {
                    closing = true;
                    try { process.StandardInput.WriteLine("q"); } catch (IOException) { }
                }
                await Task.Delay(65);
            }
            await Task.Run(() => process.WaitForExit());
            Check(process, await errors);
        }
        static string Preset(Settings prefs) => Presets.Contains(prefs.FFmpegPreset) ? prefs.FFmpegPreset : "veryfast";
        internal static string CaptureArguments(Rectangle rect, Settings prefs, bool gif, string target) {
            int fps = UI.Clamp(gif ? prefs.GifFps : prefs.Fps, 1, 60);
            bool sound = !gif && !string.IsNullOrWhiteSpace(prefs.Audio);
            string audio = sound ? " -thread_queue_size 512 -f dshow -i " + Quote("audio=" + prefs.Audio) + " -c:a aac -b:a 160k" : " -an";
            return $"-thread_queue_size 32 -f gdigrab -framerate {fps} -draw_mouse {(prefs.CaptureMouse ? 1 : 0)} " +
                $"-offset_x {rect.X} -offset_y {rect.Y} -video_size {rect.Width}x{rect.Height} -i desktop" + audio +
                " -vf \"pad=ceil(iw/2)*2:ceil(ih/2)*2\" -c:v libx264 -pix_fmt yuv420p -preset " + Preset(prefs) +
                " -crf " + (gif ? "12" : "18") + " " + Quote(target);
        }
        static async Task Segment(string exe, string args, SessionBar bar, Stopwatch duration) {
            using var p = Start(exe, args);
            var errors = p.StandardError.ReadToEndAsync();
            duration.Start();
            while (!bar.Stopped && !bar.Paused && !p.HasExited) {
                bar.Say("Recording   " + duration.Elapsed.ToString(@"hh\:mm\:ss"));
                await Task.Delay(100);
            }
            duration.Stop();
            if (!p.HasExited) {
                try { p.StandardInput.WriteLine("q"); } catch (IOException) { }
            }
            await Task.Run(() => p.WaitForExit());
            var log = await errors;
            if (!bar.Cancelled)
                Check(p, log);
        }
        internal static string MergeArguments(string list, string dest, bool gif, int fps) =>
            "-f concat -safe 1 -i " + Quote(list) + (gif ? " -an -filter_complex \"fps=" + UI.Clamp(fps, 1, 30) + "," + GifFilter + "\" -loop 0 "
                : " -c copy -movflags +faststart ") + Quote(dest);
        internal static void Record(Settings prefs, bool gif) {
            using var bar = new SessionBar(gif ? "gif" : "record");
            if (bar.Existing)
                return;
            var exe = Encoder(prefs);
            var frame = Capture.Select(gif ? "gif" : "record");
            if (frame.Override != null) { Workflow.Start("area", frame, prefs); return; }
            var rect = frame.Region;
            if (rect.Width < 8 || rect.Height < 8)
                throw new InvalidOperationException("Select at least 8 by 8 pixels.");
            Directory.CreateDirectory(prefs.Folder);
            string folder = Path.Combine(prefs.Folder, ".picarina-recording-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(folder);
            string ext = gif ? ".gif" : ".mp4", output = Path.Combine(folder, "result" + ext);
            bool discard = false;
            try {
                bar.Run(rect, async () => {
                    for (int i = prefs.PreRoll; i > 0 && !bar.Stopped; --i) {
                        bar.Say("Starting in " + i + " s");
                        await bar.Wait(1000);
                    }
                    var entries = new List<string>();
                    var elapsed = new Stopwatch();
                    while (!bar.Stopped) {
                        if (bar.Paused) {
                            bar.Say("Paused   " + elapsed.Elapsed.ToString(@"hh\:mm\:ss"));
                            await Task.Delay(100);
                            continue;
                        }
                        string name = "part" + entries.Count.ToString("0000") + ".mkv";
                        string part = Path.Combine(folder, name);
                        var endHighlight = prefs.HighlightWhileRecording ? PointerHighlight.Begin(prefs.Pointer, false) : null;
                        try { await Segment(exe, CaptureArguments(rect, prefs, gif, part), bar, elapsed); } finally { endHighlight?.Invoke(); }
                        if (File.Exists(part) && new FileInfo(part).Length > 0)
                            entries.Add("file " + name);
                        if (!bar.Stopped && !bar.Paused)
                            throw new IOException("The recorder exited unexpectedly.");
                    }
                    if (bar.Cancelled || entries.Count == 0)
                        return;
                    var list = Path.Combine(folder, "parts.ffconcat");
                    File.WriteAllLines(list, entries, Encoding.ASCII);
                    await Run(exe, MergeArguments(list, output, gif, prefs.GifFps));
                });
                if (!File.Exists(output)) { discard = true; return; }
                string stem = Store.Name(prefs.Pattern, rect.Width, rect.Height);
                string destination = MoveNew(output, prefs.Folder, stem, ext);
                discard = true;
                Workflow.Toast(frame.Image, Path.GetFileName(destination), prefs, file: destination);
            } catch (OperationCanceledException) { discard = true; throw; } catch (Exception error) {
                if (!Directory.EnumerateFiles(folder, "part*.mkv").Any(p => new FileInfo(p).Length > 0)) { discard = true; throw; }
                throw new IOException(error.Message + "\nRecorded segments remain in " + folder);
            } finally {
                if (discard) {
                    foreach (var part in Directory.EnumerateFiles(folder, "part*.mkv"))
                        File.Delete(part);
                    File.Delete(Path.Combine(folder, "parts.ffconcat"));
                    File.Delete(output);
                    if (!Directory.EnumerateFileSystemEntries(folder).Any())
                        Directory.Delete(folder);
                }
            }
        }
        static string MoveNew(string path, string dir, string name, string ext) {
            for (int i = 1; i <= 10000; ++i) {
                string dest = Path.Combine(dir, name + (i == 1 ? "" : $" ({i})") + ext);
                try { File.Move(path, dest); return dest; } catch (IOException) when (File.Exists(dest)) { }
            }
            throw new IOException("Choose another recording filename.");
        }

        internal static byte[] Animation(IReadOnlyList<BitmapSource> frames, int delayMs, bool loop, IReadOnlyList<int> delays = null, int repetitions = 0) {
            if (frames.Count < 2)
                throw new ArgumentException("Select at least two images.");
            int width = frames.Max(f => f.PixelWidth), height = frames.Max(f => f.PixelHeight);
            if ((long)width * height * frames.Count > 128L * 1024 * 1024)
                throw new ArgumentException("Use fewer frames or smaller images.");
            var gif = new GifBitmapEncoder();
            foreach (var frame in frames) {
                var canvas = Raster.Draw(width, height, dc => {
                    dc.DrawRectangle(Brushes.White, null, new Rect(0, 0, width, height));
                    dc.DrawImage(frame, new Rect((width - frame.PixelWidth) / 2, (height - frame.PixelHeight) / 2, frame.PixelWidth, frame.PixelHeight));
                });
                gif.Frames.Add(BitmapFrame.Create(canvas));
            }
            using var stream = new MemoryStream();
            gif.Save(stream);
            byte[] bytes = stream.ToArray();
            // WIC can discard frame metadata on re-quantization. Rebuild the
            // timing blocks around its image data, walking GIF sub-blocks so
            // a marker inside compressed image data is never misinterpreted.
            int Table(int flags) => (flags & 128) == 0 ? 0 : 3 * (2 << (flags & 7));
            int pos = 13 + Table(bytes[10]);
            bytes[4] = (byte)'9';
            using var timed = new MemoryStream();
            timed.Write(bytes, 0, pos);
            if (loop) {
                byte[] extension = { 0x21, 0xff, 11, 78, 69, 84, 83, 67, 65, 80, 69, 50, 46, 48, 3, 1, 0, 0, 0 };
                extension[16] = (byte)repetitions;
                extension[17] = (byte)(repetitions >> 8);
                timed.Write(extension, 0, extension.Length);
            }
            int frameIndex = 0;
            while (pos < bytes.Length && bytes[pos] != 0x3b) {
                int start = pos;
                bool image = bytes[pos] == 0x2c;
                if (image)
                    pos += 11 + Table(bytes[pos + 9]); // descriptor, palette and LZW minimum code size
                else if (bytes[pos] == 0x21)
                    pos += 2;
                else
                    throw new InvalidDataException("Invalid GIF frame.");
                while (bytes[pos] != 0)
                    pos += 1 + bytes[pos];
                ++pos;
                if (image) {
                    int delay = UI.Clamp((int)Math.Round((delays?[frameIndex] ?? delayMs) / 10.0), 2, 65535);
                    byte[] control = { 0x21, 0xf9, 4, 8, (byte)delay, (byte)(delay >> 8), 0, 0 };
                    ++frameIndex;
                    timed.Write(control, 0, control.Length);
                    timed.Write(bytes, start, pos - start);
                }
            }
            timed.WriteByte(0x3b);
            return timed.ToArray();
        }
        internal static void BeforeAfter(Window owner, BitmapSource before, BitmapSource after, Settings prefs) {
            var delay = UI.Input("800");
            var loop = UI.Check("Loop continuously", true);
            int ms = 800;
            if (!UI.Form(owner, "Before / after GIF", UI.Col(UI.Field("Frame delay (ms)", delay), loop,
                UI.Label("The first frame includes the original image. Check it for sensitive details before sharing.", 12, "Muted")),
                "Save as", () => ms = UI.Number(delay, 20, 600000), height: 288))
                return;
            string file = UI.Save(owner, "Comparison", "GIF|*.gif", prefs.Folder);
            Store.Write(file, Animation(new[] { before, after }, ms, loop.IsChecked == true));
        }
        internal static void MakeGif(Settings prefs) {
            var images = UI.OpenMany();
            var list = new ListBox { Height = 175, ItemsSource = images, SelectedIndex = 0 };
            void Move(int by) {
                int i = list.SelectedIndex, j = i + by;
                if (i < 0 || j < 0 || j >= images.Length)
                    return;
                (images[i], images[j]) = (images[j], images[i]);
                list.Items.Refresh();
                list.SelectedIndex = j;
            }
            var delay = UI.Input("250");
            var loop = UI.Check("Loop continuously", true);
            int ms = 250;
            if (!UI.Form(null, "Animated GIF", UI.Col(list, UI.Wrap(UI.Btn("Up", () => Move(-1), "arrow_up"), UI.Btn("Down", () => Move(1), "arrow_down")),
                UI.Field("Frame delay (ms)", delay), loop), "Save as", () => ms = UI.Number(delay, 20, 600000), width: 642, height: 464))
                return;
            string path = UI.Save(null, "Animation", "GIF|*.gif", prefs.Folder);
            var frames = new List<BitmapSource>();
            long total = 0;
            foreach (var file in images) {
                var image = Raster.Load(file);
                total += (long)image.PixelWidth * image.PixelHeight;
                if (total > 128L * 1024 * 1024)
                    throw new InvalidDataException("Select fewer images.");
                frames.Add(image);
            }
            Store.Write(path, Animation(frames, ms, loop.IsChecked == true));
            Workflow.Toast(frames[0], Path.GetFileName(path), prefs, file: path);
        }
        // An interrupted encode must leave both input and any existing destination intact.
        internal static async Task ExportVideo(string exe, string source, string output, string ext,
                                               Func<string, string> makeArgs, Func<bool> cancelled) {
            if (string.Equals(Path.GetFullPath(output), Path.GetFullPath(source), StringComparison.OrdinalIgnoreCase))
                throw new ArgumentException("Choose a new file for the result.");
            if (!Path.GetExtension(output).Equals("." + ext, StringComparison.OrdinalIgnoreCase))
                throw new ArgumentException("Save this output with a ." + ext + " extension.");
            var temp = Path.Combine(Path.GetDirectoryName(output), "." + Guid.NewGuid().ToString("N") + "." + ext);
            try {
                if (cancelled())
                    return;
                await Run(exe, makeArgs(temp), cancelled);
                if (cancelled())
                    return;
                if (!File.Exists(temp) || new FileInfo(temp).Length == 0)
                    throw new IOException("No frames found in the selected range.");
                if (File.Exists(output))
                    File.Replace(temp, output, null);
                else
                    File.Move(temp, output);
            } finally { File.Delete(temp); }
        }

        static void ExportWithProgress(string exe, string source, string output, string ext, Func<string, string> makeArgs, bool reveal = false) {
            var progress = UI.Window("Processing video", 440, 180);
            bool cancelled = false, done = false;
            Exception error = null;
            progress.Content = UI.Box(UI.Col(UI.Label("Processing " + Path.GetFileName(source), 14, "Ink", true),
                new ProgressBar { Height = 6, IsIndeterminate = true, Margin = new Thickness(4, 14, 4, 14) },
                UI.Btn("Cancel", () => cancelled = true)), "Card", 12, 0);
            progress.Closing += (_, e) => { if (!done) { cancelled = true; e.Cancel = true; } };
            progress.ContentRendered += async (_, __) => {
                try {
                    await ExportVideo(exe, source, output, ext, makeArgs, () => cancelled);
                } catch (Exception ex) { error = ex; } finally { done = true; progress.Close(); }
            };
            progress.ShowDialog();
            if (!cancelled && error != null)
                throw error;
            if (!cancelled && reveal)
                Workflow.Reveal(output);
            else if (!cancelled)
                UI.Report(null, "Video saved", output);
        }
    }
}
