using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    static partial class Media {
        internal static async Task<double> ProbeLength(string encoder, string path) {
            // FFmpeg itself supplies duration. A separate ffprobe installation
            // is not needed, including in portable builds.
            using var app = Start(encoder, "-loglevel info -protocol_whitelist file,pipe -i " + Quote(path));
            string report = await app.StandardError.ReadToEndAsync();
            await Task.Run(() => app.WaitForExit());
            var m = Regex.Match(report, @"Duration:\s*(\d+):(\d+):(\d+(?:\.\d+)?)");
            if (!m.Success)
                throw new InvalidDataException("Unable to determine the video length. Enter a clip length.");
            double Part(int i) => double.Parse(m.Groups[i].Value, CultureInfo.InvariantCulture);
            return Part(1) * 3600 + Part(2) * 60 + Part(3);
        }
        static async Task<BitmapSource> FrameAt(string exe, string path, double seconds, int width, int maxHeight = 0) {
            string scale = width == 0 ? "null" : maxHeight > 0 ? $"scale={width}:{maxHeight}:force_original_aspect_ratio=decrease" : $"scale={width}:-2";
            var args = "-v error -nostdin -protocol_whitelist file,pipe -ss " + seconds.ToString("0.000", CultureInfo.InvariantCulture) +
                " -i " + Quote(path) + " -frames:v 1 -vf \"" + scale + "\" -an -f image2pipe -vcodec png pipe:1";
            using var p = Process.Start(new ProcessStartInfo(exe, args) {
                UseShellExecute = false,
                CreateNoWindow = true,
                WorkingDirectory = Path.GetDirectoryName(exe),
                RedirectStandardOutput = true,
                RedirectStandardError = true
            });
            using var buffer = new MemoryStream();
            var errors = p.StandardError.ReadToEndAsync();
            await p.StandardOutput.BaseStream.CopyToAsync(buffer);
            await Task.Run(() => p.WaitForExit());
            Check(p, await errors);
            if (buffer.Length == 0)
                return null;
            buffer.Position = 0;
            return Raster.Decode(buffer);
        }
        internal static async Task<(List<BitmapSource> frames, List<string> labels)> Samples(
            string exe, string file, double start, double duration, int width, int count, Func<bool> cancel, Action<int> progress,
            int distribution = 0, Action<BitmapSource, int> save = null, bool collect = true) {
            if (duration <= 0)
                duration = await ProbeLength(exe, file) - start;
            if (duration <= 0)
                throw new ArgumentException("The start point is outside the video.");
            var frames = new List<BitmapSource>();
            var labels = new List<string>();
            long pixels = 0;
            var random = new Random();
            for (int i = 0; i < count; ++i) {
                if (cancel())
                    throw new OperationCanceledException();
                double fraction = distribution switch {
                    1 => (double)(i + 1) / (count + 1),
                    2 => (i + random.NextDouble()) / count,
                    _ => (double)i / count
                };
                double seconds = start + duration * fraction;
                progress(i + 1);
                var frame = await FrameAt(exe, file, seconds, width);
                if (frame == null)
                    break;
                if (cancel())
                    throw new OperationCanceledException();
                if (collect) {
                    pixels += (long)frame.PixelWidth * frame.PixelHeight;
                    if (pixels > Raster.MaxPixels)
                        throw new InvalidOperationException("Choose a smaller grid or tile width.");
                    frames.Add(frame);
                }
                if (save != null) {
                    int index = i + 1;
                    await Task.Run(() => save(frame, index));
                }
                var span = TimeSpan.FromSeconds(seconds);
                labels.Add($"{(int)span.TotalHours:00}:{span.Minutes:00}:{span.Seconds:00}.{span.Milliseconds:000}");
            }
            if (!labels.Any())
                throw new InvalidOperationException("No frames found in this clip.");
            return (frames, labels);
        }
        internal static void VideoSheet(Settings prefs) {
            string exe = Encoder(prefs), file = UI.Open(null, Videos);
            var start = UI.Input("0");
            var length = UI.Input("0");
            var width = UI.Input("320");
            var columns = UI.Input("4");
            var rows = UI.Input("3");
            var show = UI.Check("Show timestamps", true);
            var dark = UI.Check("Dark background", true);
            var sampling = UI.Choice(new[] { "From start", "Evenly spaced", "Random per interval" }, 1);
            var destination = UI.Choice(new[] { "Contact sheet", "Individual frames", "Sheet and individual frames" });
            var format = UI.Choice(Raster.Formats, Array.IndexOf(Raster.Formats, prefs.Format));
            var suffix = UI.Input("-frame");
            var gap = UI.Input("14");
            var padding = UI.Input("18");
            var metadata = UI.Check("Video details", true);
            var border = UI.Check("Borders");
            var shadow = UI.Check("Shadows");
            var reveal = UI.Check("Show first saved frame in Explorer");
            void Options() {
                bool export = destination.SelectedIndex != 0, grid = destination.SelectedIndex != 1;
                format.IsEnabled = suffix.IsEnabled = reveal.IsEnabled = export;
                gap.IsEnabled = padding.IsEnabled = metadata.IsEnabled = border.IsEnabled = shadow.IsEnabled = show.IsEnabled = dark.IsEnabled = grid;
            }
            destination.SelectionChanged += (_, __) => Options();
            Options();
            int cols = 0, count = 0, tile = 0, space = 0, outer = 0;
            double from = 0, seconds = 0;
            var form = UI.Col(UI.Label(Path.GetFileName(file), 13, "Tint"), UI.Field("Columns", columns), UI.Field("Rows", rows),
                UI.Field("Width (0 = source)", width), UI.Field("Start", start), UI.Field("Length (0 = all)", length),
                UI.Field("Sampling", sampling), UI.Field("Output", destination), UI.Field("Image format", format),
                UI.Field("Name suffix", suffix), reveal, UI.Field("Tile gap", gap), UI.Field("Outer padding", padding),
                UI.Wrap(show, metadata, dark, border, shadow),
                UI.Label("Rows times columns sets the number of frames. Cancelling keeps completed files.", 12, "Muted"));
            if (!UI.Form(null, "Video contact sheet", form, "Create", () => {
                cols = UI.Number(columns, 1, 12);
                count = cols * UI.Number(rows, 1, 12);
                tile = UI.Number(width, 0, 4096);
                if (tile > 0 && tile < 32)
                    throw new ArgumentException("Use at least 32 pixels or 0 for the source width.");
                space = UI.Number(gap, 0, 256);
                outer = UI.Number(padding, 0, 512);
                if (!ReadTime(start.Text, out from) || !ReadTime(length.Text, out seconds))
                    throw new ArgumentException("Enter non-negative times in seconds or hh:mm:ss.fff.");
            }, width: 606, height: 738))
                return;
            var folder = destination.SelectedIndex != 0 ? UI.Folder(Path.GetDirectoryName(file)) : null;
            string ext = "." + (string)format.SelectedItem;
            string stem = Store.Name(Path.GetFileNameWithoutExtension(file) + suffix.Text, tile, 0);
            string first = null;
            bool combine = destination.SelectedIndex != 1;
            void Save(BitmapSource image, int i) {
                var path = Store.Unique(folder, stem + "-" + i.ToString("000"), ext, Raster.Encode(image, ext, prefs.Quality));
                if (i == 1)
                    first = path;
            }
            var win = UI.Window("Video contact sheet", 422, 200);
            var label = UI.Label("Reading video", 15, "Ink", true);
            var progress = new System.Windows.Controls.ProgressBar { Minimum = 0, Maximum = count, Height = 6, Margin = new System.Windows.Thickness(4, 12, 4, 12) };
            bool cancel = false, done = false;
            Exception error = null;
            BitmapSource result = null;
            win.Content = UI.Box(UI.Col(label, progress, UI.Btn("Cancel", () => cancel = true)), "Card", 16, 0);
            win.Closing += (_, e) => { if (!done) { cancel = true; e.Cancel = true; } };
            win.ContentRendered += async (_, __) => {
                try {
                    var data = await Samples(exe, file, from, seconds, tile, count, () => cancel, i => {
                        label.Text = $"Reading frame {i} of {count}";
                        progress.Value = i;
                    }, sampling.SelectedIndex, folder == null ? null : (Action<BitmapSource, int>)Save, combine);
                    if (combine && !cancel) {
                        string title = metadata.IsChecked == true ? $"{Path.GetFileName(file)}     {new FileInfo(file).Length / 1048576.0:0.##} MB     {data.frames.Count} frames" : null;
                        result = ImageTools.Sheet(data.frames, show.IsChecked == true ? data.labels : null, cols,
                            data.frames.Max(f => f.PixelWidth), data.frames.Max(f => f.PixelHeight), space, dark.IsChecked == true,
                            outer, title, border.IsChecked == true, shadow.IsChecked == true);
                    }
                } catch (Exception ex) { error = ex; } finally { done = true; win.Close(); }
            };
            win.ShowDialog();
            if (cancel)
                return;
            if (error != null)
                throw error;
            if (first != null && reveal.IsChecked == true)
                Workflow.Reveal(first);
            if (result != null)
                Workspace.Edit(prefs, new Document(result));
            else if (first != null && reveal.IsChecked != true)
                UI.Report(null, "Frames saved", folder);
        }
    }
}
