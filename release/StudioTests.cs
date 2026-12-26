using System;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    static class Tests {
        static void Check(bool ok, string message) {
            if (!ok)
                throw new InvalidOperationException(message);
        }

        static void RasterTests() {
            var sample = Raster.Solid(48, 32, Colors.Coral);
            Check(DataTools.ColorValue(Colors.Red, "OKLCH") == "oklch(62.80% 0.2577 29.23)", "OKLCH stable CSS format");
            Check(DataTools.ColorValue(Color.FromArgb(128, 1, 2, 3), "RGBA") == "rgba(1, 2, 3, 0.502)", "CSS alpha");
            Check(DataTools.ColorValue(Colors.Blue, "HSL") == "hsl(240, 100%, 50%)", "HSL output");
            var stripe = Raster.From(new byte[] { 0, 0, 0, 255, 254, 254, 254, 255 }, 1, 2);
            var column = new CaptureFrame(new System.Drawing.Rectangle(0, 0, 1, 2), stripe);
            Check(DataTools.FrameColor(column).R == 127, "Average color of a one-pixel-wide selection");
            var small = Raster.Fit(sample, 24);
            Check(small.PixelWidth == 24 && small.PixelHeight == 16, "Thumbnail");
            var rotated = Raster.Rotate(sample, -90);
            Check(rotated.PixelWidth == 32 && rotated.PixelHeight == 48, "Rotate");
            foreach (var format in Raster.Formats) {
                var bytes = Raster.Encode(sample, "." + format);
                Check(bytes.Length > 16, "Encode " + format);
                if (format == "png" || format == "bmp" || format == "jpg") {
                    using var input = new MemoryStream(bytes);
                    var decoded = Raster.Decode(input);
                    Check(decoded.PixelWidth == 48 && decoded.PixelHeight == 32, format);
                }
            }
            var qr = Recognition.Generate("Picarina: Мир");
            Check(Recognition.QR(qr) == "Picarina: Мир", "Unicode QR round trip");
        }

        static void DocumentTests() {
            var model = new Timeline(new Document(Raster.Solid(120, 80, Colors.White)));
            var image = new Mark { Kind = Tool.Image, X = 10, Y = 15, EndX = 90, EndY = 70, Asset = Raster.Solid(10, 10, Colors.Blue) };
            var copy = new Mark { Kind = Tool.Redact, X = 20, Y = 25, EndX = 70, EndY = 56, Color = "#000000", Opacity = .1 };
            model.Edit(d => { d.Marks.Add(image); d.Marks.Add(copy); });
            var result = model.Current.Render();
            Check(Filters.Sample(result, 30, 40) == Colors.Black && Filters.Sample(result, 15, 20) == Colors.Blue, "Redaction covers overlays");
            using var png = new MemoryStream(Raster.Encode(result, ".png"));
            Check(Filters.Sample(Raster.Decode(png), 30, 40) == Colors.Black, "Redaction flattened in export");
            // Exercise the alternate compositor on a project saved by an older editor.
            var styled = model.Current.Clone();
            var cover = styled.Marks[1];
            cover.X = 20.3;
            cover.Y = 25.6;
            cover.EndX = 69.4;
            cover.EndY = 55.2;
            cover.Color = "#00000000";
            cover.Style = new LayerStyle { Effect = "Blur", Amount = 22, Blend = "Screen", Adjustment = true, Clip = true, UseOverlay = true };
            cover.Mask = Raster.Solid(4, 4, Colors.Transparent);
            var reopened = History.Unpack(History.Project(styled));
            using var styledPng = new MemoryStream(Raster.Encode(reopened.Render(), ".png"));
            var flattened = Raster.Decode(styledPng);
            for (int y = 25; y < 56; ++y)
                for (int x = 20; x < 70; ++x)
                    Check(Filters.Sample(flattened, x, y) == Colors.Black, "Redaction resists filters, masks, alpha and blend modes");
            Check(Filters.Sample(flattened, 19, 25) == Colors.Blue, "Outside the redaction");
            model.Edit(d => d.Rotate(true));
            Check(model.Current.W == 80 && Filters.Sample(model.Current.Render(), 40, 30) == Colors.Black, "Rotate layers");
            Check(model.Step(false) && model.Current.W == 120 && model.Step(true) && model.Current.W == 80, "Undo and redo");
            model.Edit(d => d.Rotate(false));
            model.Edit(d => d.Cut(new Rect(10, 10, 20, 20), false));
            Check(model.Current.H == 60 && model.Current.Marks.Count == 0 && model.Step(false), "Cut out");
            var file = History.Save(model.Current, 2);
            var restored = History.Read(file);
            Check(restored.Marks.Count == 2 && restored.Marks[0].Asset != null, "Restore layered project");
            restored.Marks[1].Move(50, 0);
            Check(Filters.Sample(restored.Render(), 30, 40) == Colors.Blue, "Restored layer moves");
            var frame = new Backdrop { Mode = 3, Padding = 16, Margin = 2, Radius = 12, Shadow = 8 };
            var withFrame = Renderer.Frame(result, frame);
            Check(withFrame.PixelWidth == 156 && withFrame.PixelHeight == 116 && Filters.Sample(withFrame, 0, 0).A == 0, "Transparent margin");
            var settings = new Settings { Folder = Store.Root, Pattern = "same" };
            Check(!settings.HasWorkflow, "Clipboard-only default");
            settings.Flows[0].Editor = true;
            settings.Save();
            Check(Settings.Load().HasWorkflow && Store.Get("Workflow") == "1", "Preferences and native switch");
            string first = Store.Save(result, settings), second = Store.Save(result, settings);
            Check(first != second && File.Exists(first) && File.Exists(second), "Collision-safe save");
            Check(Store.Name("{yyyy}-{MM}-{dd}_{width}_{height}_{n}", 80, 42, 7, new DateTime(2025, 12, 2)) == "2025-12-02_80_42_007", "Template");
            Check(!Store.Name("../x", 10, 10).Contains("/") && Store.Name("NUL", 1, 1) == "_NUL", "Filename sanitization");
            foreach (var effect in Filters.Names)
                Check(Filters.Apply(result, effect, 14).PixelWidth >= 1, effect);
            foreach (Tool kind in Enum.GetValues(typeof(Tool))) {
                var d = new Document(result);
                var layer = new Mark { Kind = kind, Text = "Hello", X = 10, Y = 10, EndX = 100, EndY = 60, Number = 5, Asset = image.Asset };
                if (kind == Tool.Pen) { layer.AddPoint(new Point(1, 1)); layer.AddPoint(new Point(20, 20)); }
                d.Marks.Add(layer);
                Check(d.Render().PixelWidth == 120, "Render " + kind);
            }
        }

        static void CaptureTests() {
            const int width = 88, height = 112, sticky = 8;
            var all = new byte[width * 300 * 4];
            new Random(492).NextBytes(all);
            for (int i = 3; i < all.Length; i += 4)
                all[i] = 255;
            byte[] Page(int offset) {
                var frame = new byte[width * height * 4];
                Buffer.BlockCopy(all, offset * width * 4, frame, 0, frame.Length);
                Buffer.BlockCopy(all, 0, frame, 0, sticky * width * 4);
                Buffer.BlockCopy(all, 230 * width * 4, frame, (height - sticky) * width * 4, sticky * width * 4);
                return frame;
            }
            using var stitch = new Stitcher(Page(0), width, height, 500);
            Check(stitch.Append(Page(0)) == Stitch.Still, "Unchanged viewport");
            Check(stitch.Append(Page(44)) == Stitch.Appended && stitch.Append(Page(64)) == Stitch.Appended, "Match pages");
            Check(stitch.Height == height + 64 && stitch.Frames == 3, "Scroll height");
            var result = Raster.Pixels(stitch.Build());
            var expected = all.Take((height + 64 - sticky) * width * 4).Concat(all.Skip(230 * width * 4).Take(sticky * width * 4));
            Check(result.SequenceEqual(expected), "Sticky header and footer exactly once");
            using var reverse = new Stitcher(Page(64), width, height, 500, true);
            Check(reverse.Append(Page(0)) == Stitch.Appended && Raster.Pixels(reverse.Build()).SequenceEqual(result), "Reverse scroll");
            Check(stitch.Append(Page(165)) == Stitch.Mismatch, "No fabricated overlap");
            using var pipe = new MemoryStream();
            using var writer = new BinaryWriter(pipe);
            foreach (int i in new[] { -490, 120, 2, 1, 3 })
                writer.Write(i);
            writer.Write(new byte[] { 1, 2, 3, 0, 4, 5, 6, 200 });
            pipe.Position = 0;
            var capture = Capture.Parse(pipe);
            Check(capture.Region.Left == -490 && capture.Override == "ocr" && Raster.Pixels(capture.Image)[3] == 255, "Capture transport");
            var a = Raster.Solid(64, 64, Colors.Red);
            var b = Raster.Solid(64, 64, Colors.Blue);
            byte[] gif = Media.Animation(new[] { a, b }, 200, true);
            using var input = new MemoryStream(gif);
            var decoder = new GifBitmapDecoder(input, BitmapCreateOptions.None, BitmapCacheOption.OnLoad);
            Check(decoder.Frames.Count == 2 && (ushort)((BitmapMetadata)decoder.Frames[0].Metadata).GetQuery("/grctlext/Delay") == 20, "GIF timing");
            string devices = "[dshow] \"Camera\" (video)\n[dshow] \"Микрофон USB\" (audio)\n[dshow] Alternative name \"@dev_123\"\n[dshow] \"Line in\" (audio)";
            Check(Media.AudioNames(devices).SequenceEqual(new[] { "Микрофон USB", "Line in" }), "Select only DirectShow audio devices");
            var audible = new Settings { Audio = "Микрофон USB" };
            var area = new System.Drawing.Rectangle(0, 0, 320, 180);
            Check(Media.CaptureArguments(area, audible, false, "test.mkv").Contains("\"audio=Микрофон USB\""), "Optional recording input");
            Check(!Media.CaptureArguments(area, audible, true, "test.mkv").Contains("dshow"), "GIF stays silent");
            string args = Media.CaptureArguments(new System.Drawing.Rectangle(-200, 16, 123, 99), new Settings(), false, "test.mkv");
            Check(args.Contains("-offset_x -200") && args.Contains("-an") && args.Contains("123x99"), "Screen recorder command");
            if (Environment.GetEnvironmentVariable("PICARINA_TEST_OCR") == "1") {
                string saved = Environment.GetEnvironmentVariable("LOCALAPPDATA");
                try {
                    Environment.SetEnvironmentVariable("LOCALAPPDATA", Store.Root);
                    var sample = Raster.Draw(620, 150, dc => {
                        dc.DrawRectangle(Brushes.White, null, new Rect(0, 0, 620, 150));
                        dc.DrawText(new FormattedText("Picarina Copy Text", System.Globalization.CultureInfo.InvariantCulture,
                            FlowDirection.LeftToRight, new Typeface("Arial"), 42, Brushes.Black, 1), new Point(20, 14));
                        dc.DrawText(new FormattedText("Привет мир 123", System.Globalization.CultureInfo.InvariantCulture,
                            FlowDirection.LeftToRight, new Typeface("Arial"), 42, Brushes.Black, 1), new Point(20, 75));
                    });
                    var boxes = new System.Collections.Generic.List<Rect>();
                    var text = Recognition.Text(sample, false, boxes);
                    Check(text.Contains("Picarina") && text.Contains("Привет") && boxes.Count >= 5 && boxes.All(b => b.Width < 250), "Studio bilingual OCR regions");
                    Check(!Recognition.Text(sample, true).Contains("\n"), "Join OCR lines");
                    var english = Recognition.Text(sample, false, null, "en-US", 2);
                    var russian = Recognition.Text(sample, false, null, "ru-RU", 3);
                    Check(english.Contains("Picarina") && russian.Contains("Привет"), "Explicit English and Russian recognizers with manual scale");
                    var marked = Raster.Draw(620, 150, dc => {
                        dc.DrawImage(sample, new Rect(0, 0, 620, 150));
                        dc.DrawRectangle(Brushes.Red, null, new Rect(585, 8, 17, 38));
                    });
                    foreach (var effectName in new[] { "Blur", "Pixelate" }) {
                        var obscured = Filters.Obscure(marked, effectName, 16, true);
                        Check(Filters.Sample(obscured, 585, 8) == Colors.Red && !Raster.Pixels(obscured).SequenceEqual(Raster.Pixels(marked)), "Text only " + effectName);
                    }
                    var erased = Filters.Erase(sample, new Int32Rect(0, 0, 620, 150), true);
                    Check(Raster.Pixels(erased).Count(b => b < 127) < Raster.Pixels(sample).Count(b => b < 127) / 4, "Text-only smart eraser");
                    Console.WriteLine("Bilingual OCR, text-only erasing and line joining passed");
                } finally { Environment.SetEnvironmentVariable("LOCALAPPDATA", saved); }
            }
            var sequence = new GifSequence(Media.Animation(new[] { a, b, a }, 100, true, new[] { 160, 240, 380 }));
            var finite = new GifSequence(Media.Animation(new[] { a, b, a }, 150, true, repetitions: 9));
            Check(new GifSequence(finite.Reencode(0, 1)).RepeatCount == 9, "Keep finite GIF loop count");
            var intervals = new long[] { 0, 160, 400, 780 };
            Check(GifTrim.NearestBoundary(intervals, .101) == 1 && GifTrim.NearestBoundary(intervals, .31) == 2 &&
                GifTrim.NearestBoundary(intervals, 37) == 3, "Snap GIF cuts to frame boundaries");
            var trimmed = new GifSequence(sequence.Trim(1, 2));
            Check(trimmed.Frames.Count == 2 && trimmed.Frames[0].Delay == 240 && trimmed.Frames[1].Delay == 380, "Lossless GIF trim");
            Check(Filters.Sample(trimmed.At(0), 10, 10).B > 200, "First trimmed frame");
            var recoded = new GifSequence(sequence.Reencode(0, 1));
            Check(recoded.Frames.Count == 2 && recoded.Frames[0].Delay == 160 && recoded.Frames[1].Delay == 240, "GIF re-encode timing");
            MediaTests();
        }

        static void CaptureDefaultsTest() {
            // The native form must agree with the editor on first-run defaults.
            using var stream = typeof(Tests).Assembly.GetManifestResourceStream("capture_defaults.json");
            using var reader = new StreamReader(stream);
            var json = Store.Json();
            var native = json.Deserialize<Settings>(reader.ReadToEnd());
            var original = new Settings { Folder = "" };
            for (int i = 0; i < 4; i++)
                native.Flows[i].Id = i;
            Check(json.Serialize(native) == json.Serialize(original), "Native capture defaults match Studio");
        }

        static void EditorTests(string folder) {
            var doc = new Document(Raster.Solid(640, 350, Color.FromRgb(48, 96, 164)));
            if (folder != null) {
                Directory.CreateDirectory(folder);
                var sample = Path.Combine(folder, "sample.png");
                if (File.Exists(sample))
                    doc.Source = Raster.Load(sample);
            }
            if (folder != null) {
                var samples = new[] { doc.Clone(), doc.Clone(), doc.Clone(), doc.Clone() };
                samples[1].Marks.Add(new Mark { Kind = Tool.Arrow, X = 405, Y = 219, EndX = 268, EndY = 241, Bend = 30, Width = 6 });
                samples[2].Marks.Add(new Mark { Kind = Tool.Highlight, X = 55, Y = 128, EndX = 382, EndY = 160, Opacity = .46, Color = "#FFCD21" });
                samples[3].Marks.Add(new Mark { Kind = Tool.Pixelate, X = 55, Y = 128, EndX = 382, EndY = 160, Width = 7 });
                var tile = ImageTools.Sheet(samples.Select(d => d.Render()).ToArray(),
                    new[] { "01   Оригинал", "02   Стрелка", "03   Подсветка", "04   Пикселизация" }, 2, 420, 230, 20, true);
                Store.Write(Path.Combine(folder, "contact-sheet.png"), Raster.Encode(tile, ".png"));
            }
            var editor = new Editor(doc, new Settings { ConfirmExit = false }, _ => { });
            try {
                var root = (FrameworkElement)editor.Content;
                void Paint(string name, int width, int height) {
                    root.Measure(new Size(width, height));
                    root.Arrange(new Rect(0, 0, width, height));
                    root.UpdateLayout();
                    var bmp = new RenderTargetBitmap(width, height, 96, 96, PixelFormats.Pbgra32);
                    bmp.Render(root);
                    var pixels = Raster.Pixels(bmp);
                    int opaque = 0, source = 0;
                    for (int i = 0; i < pixels.Length; i += 4) {
                        if (pixels[i + 3] == 255)
                            ++opaque;
                        if (pixels[i] == 164 && pixels[i + 1] == 96 && pixels[i + 2] == 48)
                            ++source;
                    }
                    if (folder != null)
                        File.WriteAllBytes(Path.Combine(folder, name + ".png"), Raster.Encode(bmp, ".png"));
                    Check(opaque > width * height * .98 && source > 100, "Editor framebuffer " + name);
                }
                Paint("editor", 1242, 792);
                foreach (var tool in Editor.Tools) {
                    editor.Use(tool.tool);
                    Check(editor.NewMark(tool.tool).Kind == tool.tool, "Tool " + tool.title);
                }
                editor.Use(Tool.Select);
                editor.Shortcut(Key.Left, false, false);
                Check(editor.Doc.Marks.Count == 0, "Ruler preview does not alter the image");
                editor.Shortcut(Key.Enter, false, false);
                Check(editor.Doc.Marks.Count == 1 && editor.Doc.Marks[0].Kind == Tool.Measure, "Imprint ruler");
                editor.Shortcut(Key.Enter, true, false);
                Check(editor.Doc.Marks[0].Kind == Tool.Arrow && editor.Doc.Marks[0].DoubleArrow, "Convert ruler to arrow");
                editor.Shortcut(Key.Delete, false, false);
                editor.Use(Tool.Arrow);
                editor.Put(new Mark { Kind = Tool.Arrow, X = 395, Y = 245, EndX = 265, EndY = 240, Width = 6, Bend = 45 });
                Check(editor.Doc.Marks.Count == 1 && editor.Shortcut(Key.D, true, false) && editor.Doc.Marks.Count == 2, "Duplicate");
                editor.Shortcut(Key.Z, true, false);
                Check(editor.Doc.Marks.Count == 1, "Editor undo");
                editor.Select(0);
                Paint("arrow", 1242, 792);
                Paint("compact", 740, 480);
                var multi = new Editor(new Document(doc.Source), new Settings { ConfirmExit = false });
                try {
                    multi.Put(new Mark { Kind = Tool.Rectangle, X = 4, Y = 4, EndX = 22, EndY = 14 });
                    multi.OpenTab(new Document(Raster.Solid(48, 55, Colors.Gray)), "Another");
                    Check(multi.TabCount == 2 && multi.Doc.W == 48 && multi.Doc.Marks.Count == 0, "Open second document");
                    multi.Shortcut(Key.Tab, true, false);
                    Check(multi.Doc.W == 640 && multi.Doc.Marks.Count == 1, "Switch documents");
                    multi.Shortcut(Key.Z, true, false);
                    Check(multi.Doc.Marks.Count == 0, "Undo is per document");
                    multi.Shortcut(Key.W, true, false);
                    Check(multi.TabCount == 1 && multi.Doc.W == 48, "Close one document");
                    History.Save(new Document(Raster.Solid(52, 48, Colors.Red)), 10);
                    History.Save(new Document(Raster.Solid(88, 42, Colors.Blue)), 10);
                    multi.NavigateHistory(false);
                    Check(multi.TabCount == 2 && multi.Doc.W == 88, "Restore newest capture");
                    multi.NavigateHistory(false);
                    Check(multi.TabCount == 2 && multi.Doc.W == 52, "Browse older without adding redundant tabs");
                    multi.Put(new Mark { Kind = Tool.Rectangle, X = 1, Y = 1, EndX = 20, EndY = 22 });
                    multi.NavigateHistory(true);
                    Check(multi.TabCount == 3 && multi.Doc.W == 88, "Preserve unsaved older capture");
                    multi.NavigateHistory(false);
                    Check(multi.TabCount == 3 && multi.Doc.Marks.Count == 1, "Find the open modified capture");
                } finally { multi.Close(); }
            } finally { editor.Close(); }
        }

        static void MediaTests() {
            string ff;
            try { ff = Media.Encoder(new Settings()); } catch (FileNotFoundException) { Console.WriteLine("FFmpeg missing. Skipped media integration."); return; }
            void Run(string args) => System.Threading.Tasks.Task.Run(() => Media.Run(ff, args)).GetAwaiter().GetResult();
            string temp = Store.Root;
            string src = Path.Combine(temp, "test source with spaces.mkv");
            // Synthetic frames only. Never start the real desktop or sound input.
            Run("-f lavfi -i testsrc2=size=96x64:rate=24:duration=1 -c:v libx264 -pix_fmt yuv420p \"" + src + "\"");
            Check(Media.ReadTime("01:02:03.045", out var time) && Media.Timestamp(time) == "01:02:03.045" &&
                Media.ReadTime("2,50", out var number) && number == 2.5 && !Media.ReadTime("00:64:00", out _)
                && !Media.ReadTime("NaN", out _) && !Media.ReadTime("-1", out _), "Parse timeline fields");
            Check(Math.Abs(Media.StepPosition(.5, 24, 1, 4) - 13.0 / 24) < .0001 && Media.StepPosition(0, 24, -1, 4) == 0, "Single frame navigation");
            string sub = Path.Combine(temp, "captions.srt"), mux = Path.Combine(temp, "tracks.mkv");
            File.WriteAllText(sub, "1\r\n00:00:00,000 --> 00:00:01,800\r\nCaption 1\r\n");
            Run($"-f lavfi -i testsrc2=size=160x96:rate=24:duration=2 -f lavfi -i anullsrc=r=48000:cl=stereo -i \"{sub}\" " +
                $"-map 0:v -map 1:a -map 2:s -c:v libx264 -g 12 -bf 0 -pix_fmt yuv420p -c:a aac -c:s srt -t 2 \"{mux}\"");
            void Export(string output, bool lossless, Func<bool> stopped) =>
                System.Threading.Tasks.Task.Run(() => Media.ExportVideo(ff, mux, output, lossless ? "mkv" : "mp4",
                    path => Media.TrimArguments(mux, path, lossless ? 0 : .375, lossless ? 2.5 : 1.125, lossless), stopped)).GetAwaiter().GetResult();
            string losslessPath = Path.Combine(temp, "cut preserve.mkv"), accurate = Path.Combine(temp, "cut precise.mp4");
            Export(losslessPath, true, () => false);
            Run($"-i \"{losslessPath}\" -map 0:v:0 -map 0:a:0 -map 0:s:0 -c copy -f null NUL");
            string VideoHash(string input) {
                var digest = input + ".sha256";
                Run($"-i \"{input}\" -map 0:v:0 -c:v copy -f hash -hash sha256 \"{digest}\"");
                return File.ReadAllText(digest);
            }
            Check(VideoHash(mux) == VideoHash(losslessPath), "Video packet data preserved");
            Export(accurate, false, () => false);
            double seconds = System.Threading.Tasks.Task.Run(() => Media.ProbeLength(ff, accurate)).GetAwaiter().GetResult();
            Check(Math.Abs(seconds - .75) < .065, "Frame-accurate trim duration");
            double fps = System.Threading.Tasks.Task.Run(() => Media.FrameRate(accurate)).GetAwaiter().GetResult();
            Check(fps >= 1 && fps <= 1000, "Read video frame rate");
            var previous = File.ReadAllBytes(accurate);
            int probes = 0;
            Export(accurate, false, () => ++probes > 1);
            Check(probes > 1 && File.ReadAllBytes(accurate).SequenceEqual(previous), "Cancel preserves existing video");
            bool rejected = false;
            try { Export(mux, true, () => false); } catch (ArgumentException) { rejected = true; }
            Check(rejected, "Cannot replace original video");
            Console.WriteLine($"Video stream copy, subtitles, audio, exact trim, cancellation and {fps} fps playback metadata passed");
            var tiles = System.Threading.Tasks.Task.Run(() => Media.Samples(ff, src, 0, 0, 96, 4, () => false, _ => { })).GetAwaiter().GetResult();
            Check(tiles.frames.Count == 4 && tiles.labels[1] == "00:00:00.250" && tiles.labels[3] == "00:00:00.750", "Even timestamp sampling");
            var inner = System.Threading.Tasks.Task.Run(() => Media.Samples(ff, src, 0, 1, 0, 3, () => false, i => { }, 1)).GetAwaiter().GetResult();
            Check(inner.frames[1].PixelWidth == 96 && inner.labels[0] == "00:00:00.250" && inner.labels[2] == "00:00:00.750", "Full-size evenly spaced contact sheet samples");
            var sampled = System.Threading.Tasks.Task.Run(() => Media.Samples(ff, src, 0, .7, 64, 2, () => false, i => { }, 2,
                (bitmap, i) => Store.Unique(temp, "frame-" + i, ".png", Raster.Encode(bitmap, ".png")), false)).GetAwaiter().GetResult();
            Check(sampled.labels.Count == 2 && sampled.frames.Count == 0 && File.Exists(Path.Combine(temp, "frame-2.png")), "Independent random frames");
            string list = Path.Combine(temp, "parts.ffconcat");
            File.Copy(src, Path.Combine(temp, "part0000.mkv"));
            File.WriteAllLines(list, new[] { "file part0000.mkv", "file part0000.mkv" });
            foreach (bool gif in new[] { false, true }) {
                string joined = Path.Combine(temp, gif ? "joined.gif" : "joined.mp4");
                Run(Media.MergeArguments(list, joined, gif, 12));
                Check(new FileInfo(joined).Length > 100, "Merge recording");
                if (gif) {
                    using var input = File.OpenRead(joined);
                    var decoder = new GifBitmapDecoder(input, BitmapCreateOptions.None, BitmapCacheOption.OnLoad);
                    Check(decoder.Frames.Count >= 22 && decoder.Frames.Count <= 26, "Recorded GIF duration");
                }
            }
            foreach (string format in new[] { "mp4", "webm", "gif", "mkv", "webp", "png" }) {
                string output = Path.Combine(temp, "convert." + format);
                Run(Media.ConvertArgs(src, output, format, 0.1, 0.6, 80, 10, 22));
                Check(File.Exists(output) && new FileInfo(output).Length > 0, "Video conversion to " + format);
            }
            foreach (var option in Media.Encoders) {
                string output = Path.Combine(temp, option.codec + "." + option.ext);
                var args = Media.ConvertArgs(src, output, option.ext, 0, .45, 96, 10, 22, option.codec);
                bool hardware = option.codec.Contains("_nvenc") || option.codec.Contains("_qsv") || option.codec.Contains("_amf");
                if (option.codec != "gif" && option.codec != "libwebp_anim" && option.codec != "apng") {
                    Check(args.Contains("-c:v " + option.codec), "Use requested encoder");
                    Check(Media.ConvertArgs(src, output, option.ext, 0, .5, 96, 12, 18, option.codec, 4200, true).Contains("-b:v 4200k"), "Target bitrate");
                }
                if (!hardware && !File.Exists(output)) {
                    Run(args);
                    Check(new FileInfo(output).Length > 0, "Video encoding " + option.codec);
                }
            }
            Console.WriteLine("Synthetic video, trim, software encoders, thumbnails, recording segments and GIF tests passed");
        }

        static void LayerTests() {
            var data = Raster.Draw(32, 32, dc => {
                dc.DrawRectangle(Brushes.Blue, null, new Rect(0, 0, 32, 32));
                dc.DrawRectangle(Brushes.Red, null, new Rect(3, 3, 8, 9));
                dc.DrawRectangle(Brushes.Red, null, new Rect(18, 18, 9, 11));
            });
            if (Environment.GetEnvironmentVariable("PICARINA_TEST_WINML") == "1") {
                // A self-contained ONNX opset 11 ReduceMean(rgb, axes=[1]) graph.
                // Input 1x3x16x16, output 1x1x16x16. No external weights or network.
                string pathToModel = Path.Combine(Store.Root, "Mean mask.onnx");
                File.WriteAllBytes(pathToModel, Convert.FromBase64String(
                    "CAc6awokCgNyZ2ISBG1hc2siClJlZHVjZU1lYW4qCwoEYXhlc0ABoAEHEgR0ZXN0Wh0KA3JnYhIWChQIARIQCgIIAQoCCAMKAggQCgIIEGIeCgRtYXNrEhYKFAgBEhAKAggBCgIIAQoCCBAKAggQQgIQCw=="));
                var sample = Raster.Draw(64, 48, dc => {
                    dc.DrawRectangle(Brushes.Black, null, new Rect(0, 0, 64, 48));
                    dc.DrawRectangle(Brushes.White, null, new Rect(16, 12, 32, 24));
                });
                var fg = Segmentation.Remove(sample, pathToModel, 1);
                Check(fg.PixelWidth == 64 && fg.PixelHeight == 48 && Filters.Sample(fg, 30, 24).A >= 254 &&
                    Filters.Sample(fg, 2, 2).A == 0, "WinML local CPU model and matte scaling");
                Console.WriteLine("Local WinML inference passed");
            }
            var wand = Masks.Wand(data, new Point(5, 5), 10, true);
            var range = Masks.Wand(data, new Point(5, 5), 10, false);
            Check(Filters.Sample(wand, 6, 6).A == 255 && Filters.Sample(wand, 20, 20).A == 0, "Connected wand");
            Check(Filters.Sample(range, 20, 20).A == 255, "Color range");
            Check(Filters.Sample(Masks.Change(wand, "Expand", 2), 1, 1).A == 255, "Grow mask");
            Check(Filters.Sample(Masks.Change(wand, "Contract", 2), 3, 3).A == 0, "Shrink mask");
            var doc = new Document(data);
            var mask = new Mark { Kind = Tool.Image, Asset = Raster.Solid(32, 32, Colors.Yellow), EndX = 32, EndY = 32, Mask = wand };
            mask.Style.Group = "Group 1";
            mask.Style.Linked = true;
            doc.Marks.Add(mask);
            var layer = new Mark { Kind = Tool.Image, EndX = 32, EndY = 32, Mask = Masks.Change(wand, "Invert") };
            layer.Style.Adjustment = true;
            layer.Style.Effect = "Invert";
            layer.Style.Amount = 10;
            doc.Marks.Add(layer);
            var flat = doc.Render();
            Check(Filters.Sample(flat, 7, 7) == Colors.Yellow && Filters.Sample(flat, 20, 20) == Colors.Cyan, "Masked adjustment");
            string path = Path.Combine(Store.Root, "Layered.picarina");
            Store.Write(path, History.Project(doc));
            var read = History.Read(path, true);
            Check(Raster.Pixels(flat).SequenceEqual(Raster.Pixels(read.Render())) && read.Marks[0].Style.Group == "Group 1", "Portable project");
            read.Marks[0].Style.Hidden = true;
            Check(Filters.Sample(read.Render(), 7, 7) == Colors.Red, "Hide layer");
            foreach (string blend in LayerRenderer.Blends) {
                layer.Style.Blend = blend;
                Check(doc.Render().PixelWidth == 32, "Blend " + blend);
            }
            mask.Style.Glow = 5;
            mask.Style.Shadow = 4;
            mask.Style.Outline = 2;
            mask.Style.InnerShadow = 2;
            Check(doc.Render().PixelWidth == 32, "Layer styles");
            Check(ImageTools.Tiles(123, 97, 4, 7).Sum(r => r.Width * r.Height) == 123 * 97, "No missing pixels across tiles");
            var sheet = ImageTools.Sheet(new[] { flat, flat, flat }, null, 2, 64, 48, 10, false);
            Check(sheet.PixelWidth == 158 && sheet.PixelHeight == 126, "Contact sheet dimensions");
            var titled = ImageTools.Sheet(new[] { flat, flat, flat }, null, 2, 64, 48, 10, false, 15, "Test sheet", true, true);
            Check(titled.PixelWidth == 168 && titled.PixelHeight == 178, "Title, outline, shadows and separate outer padding");
            var grid = ImageTools.Arrange(new[] { flat, flat, flat }, 2, 4, 1, true);
            Check(grid.W == 68 && grid.H == 68 && grid.Marks.Count == 3, "Image grid");
            ImageTools.Difference(flat, flat, out double difference);
            Check(difference == 0, "Identical images");
        }

        // Simulate a reader taking the clipboard as soon as the writer closes
        // it. Any second open would fail, although the reader can already paste.
        sealed class ClipboardReader : ClipboardAccess.IClipboard {
            [DllImport("kernel32.dll")] static extern IntPtr GlobalLock(IntPtr mem);
            [DllImport("kernel32.dll")] static extern bool GlobalUnlock(IntPtr mem);
            [DllImport("kernel32.dll")] static extern IntPtr GlobalFree(IntPtr mem);
            [DllImport("kernel32.dll")] static extern UIntPtr GlobalSize(IntPtr mem);
            internal int Opens, Clears, Closes, BusyAttempts;
            internal bool RejectDib;
            internal byte[] Png, Dib, Text, Drop;
            public bool Open(IntPtr owner) {
                Check(owner != IntPtr.Zero && Closes == 0, "Do not reopen the clipboard after publishing");
                return ++Opens > BusyAttempts;
            }
            public bool Empty() => ++Clears == 1;
            public IntPtr Set(uint format, IntPtr data) {
                Check(Clears == 1 && Closes == 0, "Write while holding the clipboard");
                if (RejectDib && format == 8) return IntPtr.Zero;
                var bytes = new byte[GlobalSize(data).ToUInt32()];
                Marshal.Copy(GlobalLock(data), bytes, 0, bytes.Length);
                GlobalUnlock(data);
                GlobalFree(data);
                if (format == 8) Dib = bytes;
                else if (format == 13) Text = bytes;
                else if (format == 15) Drop = bytes;
                else Png = bytes;
                return data;
            }
            public void Close() => Closes++;
        }

        static void ClipboardTests() {
            var image = Raster.Solid(61, 37, Colors.Orange);
            var reader = new ClipboardReader { BusyAttempts = 2 };
            ClipboardAccess.SetImage(image, reader);
            Check(reader.Opens == 3 && reader.Clears == 1 && reader.Closes == 1, "Only retry before publication");
            Check(Raster.Pixels(Raster.Decode(new MemoryStream(reader.Png))).SequenceEqual(Raster.Pixels(image)), "Lossless PNG paste");
            Check(BitConverter.ToInt32(reader.Dib, 0) >= 40 && BitConverter.ToInt32(reader.Dib, 4) == 61 &&
                  BitConverter.ToInt32(reader.Dib, 8) == 37, "DIB starts at bitmap header");
            reader = new ClipboardReader { RejectDib = true };
            ClipboardAccess.SetImage(image, reader);
            Check(reader.Png != null && reader.Closes == 1, "Successful PNG publication survives failure of a fallback format");
            reader = new ClipboardReader { BusyAttempts = 100 };
            try {
                ClipboardAccess.SetImage(image, reader);
                Check(false, "Reject an unavailable clipboard");
            } catch (ClipboardBusyException) {
                Check(reader.Clears == 0 && reader.Closes == 0, "Never clear or close another owner's clipboard");
            }
            reader = new ClipboardReader();
            ClipboardAccess.SetText("Привет", reader);
            Check(System.Text.Encoding.Unicode.GetString(reader.Text, 0, 14) == "Привет\0", "Unicode clipboard text");
            reader = new ClipboardReader();
            const string file = @"C:\Фото\1.png";
            ClipboardAccess.SetFile(file, reader);
            Check(reader.Drop[0] == 20 && reader.Drop[16] == 1 &&
                  System.Text.Encoding.Unicode.GetString(reader.Drop, 20, 2 * (file.Length + 2)) == file + "\0\0", "Unicode DROPFILES");

            const int busy = unchecked((int)0x800401D0);
            int attempts = 0;
            var result = ClipboardAccess.Retry(() => {
                if (++attempts <= 2) throw new COMException("OpenClipboard Failed", busy);
                return "copied";
            });
            Check(result == "copied" && attempts == 3, "Recover from temporary clipboard contention");
            attempts = 0;
            try {
                ClipboardAccess.Retry(() => {
                    ++attempts;
                    throw new COMException("OpenClipboard Failed", busy);
                });
                Check(false, "Persistent contention cannot report success");
            } catch (ClipboardBusyException) {
                Check(attempts > 1 && attempts <= 6, "Bound clipboard retries");
            }
            attempts = 0;
            var other = new COMException("Unrelated failure", unchecked((int)0x80004005));
            try {
                ClipboardAccess.Retry(() => { ++attempts; throw other; });
                Check(false, "Unrelated COM failure cannot report success");
            } catch (COMException e) {
                Check(e == other && attempts == 1, "Do not retry unrelated failures");
            }
        }

        static void WorkflowTests() {
            var cmd = CaptureCommand.Parse("picarina://grab/delayed=4?then=edit,copy,pin,save");
            Check(cmd.Delay == 4 && cmd.Task == "area" && cmd.Then.Editor && cmd.Then.Pin && cmd.Then.Save && cmd.Then.Clipboard == "Image", "Command actions");
            Check(CaptureCommand.Parse("picarina://load/clipboard").Task == "clipboard", "Local clipboard command");
            foreach (string url in new[] { "https://example.org", "picarina://grab/random", "picarina://grab/area?then=upload", "picarina://load/file?filename=outside", "picarina://grab/delayed=0" }) {
                bool rejected = false;
                try { CaptureCommand.Parse(url); } catch (ArgumentException) { rejected = true; }
                Check(rejected, "Reject unrecognized command " + url);
            }
            var settings = new Settings { Folder = Path.Combine(Store.Root, "Workflow"), Pattern = "Frame-{width}-{height}" };
            settings.Recipes.Add(new Recipe {
                Name = "Turn",
                Steps = new System.Collections.Generic.List<EffectStep>{
                new EffectStep {Name="Rotate clockwise"},new EffectStep{Name="White padding",Amount=3}}
            });
            var flow = new Flow { Clipboard = "None", Save = true, Thumbnail = true, ThumbnailSize = 18, History = true, Notify = false, Recipe = "Turn" };
            var d = new Document(Raster.Solid(54, 72, Colors.Orange));
            Workflow.Prepare(d, flow, settings);
            string file = Workflow.Finish(d, settings, flow);
            Check(Path.GetFileName(file) == "Frame-78-60.png" && Raster.Load(file).PixelWidth == 78, "Workflow output pattern");
            Check(Raster.Load(Path.Combine(settings.Folder, "Frame-78-60-thumb.png")).PixelWidth == 18, "Workflow thumbnail");
            Check(History.Read(History.Files().First()).W == 78, "Workflow history");
            var own = settings.CreateFlow(flow);
            own.Source = "Active window";
            own.Name = "Фото & Art";
            own.Pattern = "Custom {width}";
            own.Folder = Path.Combine(Store.Root, "Custom");
            own.Format = "jpg";
            settings.Save();
            var saved = Settings.Load();
            var profile = saved.FindFlow(own.Id);
            Check(profile.Id == 4 && profile.Name == own.Name && Workflow.SourceCommand(profile.Source) == "window", "Restore custom profile");
            Check(File.ReadAllText(Path.Combine(Store.Root, "Workflows.ini")).Contains("4=Фото & Art"), "Native workflow names");
            Check(Workflow.Finish(d, saved, profile) == Path.Combine(own.Folder, "Custom 78.jpg"), "Per-workflow filename, folder and format");
            Check(saved.Format == "png" && saved.Pattern == settings.Pattern && saved.Folder == settings.Folder, "No capture default changed");
            profile.Quick = true;
            saved.FindFlow(0).Quick = true;
            var editCard = Workflow.CardFlow(1, saved);
            Check(editCard.Editor && !editCard.Quick && saved.FindFlow(0).Quick, "Compact Edit bypasses the chooser");
            var card = Workflow.CardFlow(1004, saved);
            Check(!card.Quick && profile.Quick && card.Id == 4 && card.Pattern == own.Pattern, "Card runs a detached workflow without prompting again");
            var once = Workflow.CardFlow(65536 | (1 << 14) | (1 << 11) | 4 | 16 | 1024, saved);
            Check(!once.Quick && once.Save && !once.SaveAs && once.Clipboard == "None" && once.Pin && once.History &&
                  !once.RunApp && !once.Notify && !saved.FindFlow(0).Pin, "One-shot options cannot enable an unconfigured program or edit defaults");
            Check(Workflow.CardFlow(7, saved).Editor && Workflow.CardFlow(9, saved).SaveAs &&
                  Workflow.CardFlow(12, saved).Clipboard == "OCR text" && Workflow.CardFlow(13, saved).Clipboard == "QR contents", "Card actions");
            saved.FindFlow(0).Quick = false;
            saved.Flows.Remove(profile);
            saved.Save();
            var updated = Settings.Load();
            Check(updated.CreateFlow().Id == 5, "Never reuse a deleted workflow shortcut");
            bool missing = false;
            try { updated.FindFlow(4); } catch (InvalidOperationException) { missing = true; }
            Check(missing, "Reject stale workflow shortcut");
            missing = false;
            try { Workflow.CardFlow(1004, updated); } catch (InvalidOperationException) { missing = true; }
            Check(missing, "Reject stale card workflow");
            var stamp = new Stamp { Text = "Review", Size = 16, Margin = 0 };
            Check(!Raster.Pixels(stamp.Apply(d.Source)).SequenceEqual(Raster.Pixels(d.Source)), "Watermark");
            var fill = ImageTools.FillSize(d.Source, 50, 30);
            Check(fill.PixelWidth == 50 && fill.PixelHeight == 30, "Exact center crop");
            var sub = Directory.CreateDirectory(Path.Combine(settings.Folder, "Second & third"));
            File.WriteAllText(Path.Combine(sub.FullName, "test.txt"), "abc");
            foreach (var format in new[] { "Text", "HTML", "XML", "JSON" }) {
                var opts = new DirectoryIndex.Options { Format = format };
                var output = DirectoryIndex.Format(DirectoryIndex.Scan(settings.Folder, opts), opts);
                Check(output.Contains("test.txt"), "Index " + format);
                if (format == "HTML")
                    Check(output.Contains("Second &amp; third"), "HTML escaping");
                if (format == "XML")
                    System.Xml.Linq.XElement.Parse(output);
                if (format == "JSON")
                    Store.Json().DeserializeObject(output);
            }
        }

        [STAThread]
        static int Main(string[] args) {
            if (args.Length == 2 && args[0] == "--live-test")
                return LiveTests.Run(args[1]);
            try {
                var app = new Application { ShutdownMode = ShutdownMode.OnExplicitShutdown };
                UI.Initialize(app);
                var panel = UI.Box(UI.Col(UI.Label("Picarina"), UI.Btn("Save", () => { }, "save_2"),
                    UI.Check("Copy", true), UI.Choice(new[] { "PNG", "JPEG" }), UI.Input("Image")));
                panel.Measure(new Size(440, 280));
                panel.Arrange(new Rect(0, 0, 440, 280));
                panel.UpdateLayout();
                var bitmap = new RenderTargetBitmap(440, 280, 96, 96, PixelFormats.Pbgra32);
                bitmap.Render(panel);
                Check(panel.ActualHeight == 280, "Offscreen theme");
                RasterTests();
                Store.Root = Path.Combine(Path.GetTempPath(), "Picarina Studio tests " + Guid.NewGuid().ToString("N"));
                Directory.CreateDirectory(Store.Root);
                try { DocumentTests(); CaptureTests(); LayerTests(); ClipboardTests(); WorkflowTests(); CaptureDefaultsTest(); EditorTests(args.FirstOrDefault()); } finally { Directory.Delete(Store.Root, true); }
                Console.WriteLine("Studio tests passed");
                return 0;
            } catch (Exception ex) {
                Console.Error.WriteLine(ex);
                return 1;
            }
        }
    }
}
