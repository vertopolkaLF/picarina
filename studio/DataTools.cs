using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace Picarina.Studio {
    static class DataTools {
        internal static void GenerateQR(Settings settings) {
            var window = UI.Window("QR code", 604, 698);
            var input = UI.Input("", multiline: true);
            input.MaxHeight = 160;
            var level = UI.Choice(new[] { "Low", "Medium", "Quartile", "High" }, 1);
            var scale = UI.Input("8");
            var preview = new Image { Stretch = Stretch.Uniform, Margin = new Thickness(10) };
            RenderOptions.SetBitmapScalingMode(preview, BitmapScalingMode.NearestNeighbor);
            var status = UI.Label("Enter text to create a QR code.", 12, "Muted");
            BitmapSource code = null;
            void Refresh() {
                code = null;
                preview.Source = null;
                if (string.IsNullOrEmpty(input.Text)) { status.Text = "Enter text to create a QR code."; return; }
                if (!int.TryParse(scale.Text, out var n) || n < 1 || n > 32) { status.Text = "Use 1 to 32 pixels per module."; return; }
                try {
                    code = Recognition.Generate(input.Text, level.SelectedIndex, n);
                    preview.Source = code;
                    status.Text = $"{code.PixelWidth} × {code.PixelHeight} px   ·   {Encoding.UTF8.GetByteCount(input.Text)} bytes";
                } catch (ArgumentException ex) { status.Text = ex.Message; }
            }
            BitmapSource Result() => code ?? throw new InvalidOperationException(status.Text);
            var debounce = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(140) };
            void Schedule() { debounce.Stop(); debounce.Start(); code = null; }
            debounce.Tick += (_, __) => { debounce.Stop(); Refresh(); };
            window.Closed += (_, __) => debounce.Stop();
            input.TextChanged += (_, __) => Schedule();
            level.SelectionChanged += (_, __) => Schedule();
            scale.TextChanged += (_, __) => Schedule();
            var controls = UI.Col(UI.Label("Create QR code", 20, "Ink", true), input, UI.Field("Error correction", level), UI.Field("Module size", scale));
            var buttons = UI.Wrap(UI.Btn("Copy image", () => Raster.Copy(Result()), "copy", true),
                UI.Btn("Save as", () => Store.SaveAs(window, Result(), settings), "save_2"), UI.Btn("Edit", () => Workspace.Edit(settings, new Document(Result()), window), "edit"));
            window.Content = UI.Box(UI.Dock(preview, controls, UI.Col(status, buttons)), "Card", 16, 0);
            window.ShowDialog();
        }

        // Match the CSS output of the native image viewer regardless of the
        // Windows decimal separator. Input may contain a non-opaque alpha.
        internal static readonly string[] Formats = { "HEX", "HEXA", "RGB", "RGBA", "HSL", "OKLCH" };
        internal static string ColorValue(Color c, string format) {
            if (format == "OKLCH") {
                double Linear(byte n) {
                    double v = n / 255.0;
                    return v < .04045 ? v / 12.92 : Math.Pow((v + .055) / 1.055, 2.4);
                }
                double r = Linear(c.R), g = Linear(c.G), b = Linear(c.B);
                double l = Math.Pow(.4122214708 * r + .5363325363 * g + .0514459929 * b, 1.0 / 3);
                double m = Math.Pow(.2119034982 * r + .6806995451 * g + .1073969566 * b, 1.0 / 3);
                double s = Math.Pow(.0883024619 * r + .2817188376 * g + .6299787005 * b, 1.0 / 3);
                double light = .2104542553 * l + .793617785 * m - .0040720468 * s;
                double a = 1.9779984951 * l - 2.428592205 * m + .4505937099 * s;
                double z = .0259040371 * l + .7827717662 * m - .808675766 * s;
                double chroma = Math.Sqrt(a * a + z * z);
                double hue = chroma < 1e-6 ? 0 : (Math.Atan2(z, a) * 180 / Math.PI + 360) % 360;
                return FormattableString.Invariant($"oklch({light * 100:0.00}% {chroma:0.0000} {hue:0.00})");
            }
            var d = System.Drawing.Color.FromArgb(c.R, c.G, c.B);
            return format switch {
                "HEXA" => UI.Hex(c) + c.A.ToString("X2"),
                "RGB" => $"rgb({c.R}, {c.G}, {c.B})",
                "RGBA" => FormattableString.Invariant($"rgba({c.R}, {c.G}, {c.B}, {c.A / 255.0:0.000})"),
                "HSL" => FormattableString.Invariant($"hsl({Math.Round(d.GetHue()) % 360:0}, {d.GetSaturation() * 100:0}%, {d.GetBrightness() * 100:0}%)"),
                _ => UI.Hex(c)
            };
        }
        internal static Color FrameColor(CaptureFrame frame) =>
            frame.Override == "text-color" ? Filters.TextColor(frame.Image) :
            frame.Image.PixelWidth == 1 && frame.Image.PixelHeight == 1 ? Filters.Sample(frame.Image, 0, 0) : Filters.Average(Raster.Pixels(frame.Image));

        internal static void ColorPicker(Settings settings) {
            var w = UI.Window("Color picker", 548, 559);
            var foreground = UI.Input("#1A1D25");
            var background = UI.Input("#FFFFFF");
            var sample = UI.Label("Picarina", 34, "Ink", true);
            sample.HorizontalAlignment = HorizontalAlignment.Center;
            var box = UI.Box(sample, "Panel", 24);
            var output = UI.Input("", multiline: true);
            output.IsReadOnly = true;
            output.MinHeight = 154;
            var format = UI.Choice(Formats, Array.IndexOf(Formats, settings.ColorFormat), 110);
            void Refresh() {
                try {
                    var fg = UI.ParseColor(foreground.Text);
                    var bg = UI.ParseColor(background.Text);
                    if (fg.A != 255 || bg.A != 255)
                        throw new ArgumentException();
                    sample.Foreground = new SolidColorBrush(fg);
                    box.Background = new SolidColorBrush(bg);
                    var contrast = Filters.Contrast(fg, bg);
                    string rating = contrast >= 7 ? "AAA" : contrast >= 4.5 ? "AA" : contrast >= 3 ? "Large text only" : "Low contrast";
                    output.Text = string.Join(Environment.NewLine, Formats.Select(f => ColorValue(fg, f))) +
                        $"\r\nWCAG contrast   {contrast:0.00} : 1    {rating}";
                } catch { output.Text = "Enter opaque colors, for example #213756."; }
            }
            FrameworkElement Field(TextBox entry, string name) {
                entry.TextChanged += (_, __) => Refresh();
                void FromScreen() {
                    Native.Cloak(w, true);
                    try { entry.Text = UI.Hex(FrameColor(Capture.Select("color"))); } finally { Native.Cloak(w, false); w.Activate(); }
                }
                return UI.Field(name, UI.Dock(entry, right: UI.Row(UI.Btn("", FromScreen, "color_picker", tip: "Sample from the screen"),
                    UI.Btn("Choose", () => entry.Text = UI.ChooseColor(entry.Text), "palette"))));
            }
            var body = UI.Col(UI.Heading("Color and contrast"), box, Field(foreground, "Foreground"), Field(background, "Background"), output,
                UI.Wrap(format, UI.Btn("Copy value", () => ClipboardAccess.SetText(ColorValue(UI.ParseColor(foreground.Text), (string)format.SelectedItem)), "copy", true),
                    UI.Btn("Swap", () => { (background.Text, foreground.Text) = (foreground.Text, background.Text); }, "flip_horizontal")));
            Refresh();
            w.Content = UI.Box(UI.Scroll(body), "Card", 15, 0);
            w.ShowDialog();
        }

        internal static string Hash(string path, string algorithm) {
            using HashAlgorithm hash = algorithm switch {
                "SHA-512" => SHA512.Create(),
                "SHA-384" => SHA384.Create(),
                "SHA-1" => SHA1.Create(),
                "MD5" => MD5.Create(),
                _ => SHA256.Create()
            };
            using var file = File.OpenRead(path);
            return BitConverter.ToString(hash.ComputeHash(file)).Replace("-", "").ToLowerInvariant();
        }
        internal static void HashDialog() {
            var files = UI.OpenMany(null, "All files|*.*");
            var mode = UI.Choice(new[] { "SHA-256", "SHA-384", "SHA-512", "SHA-1", "MD5" });
            var expected = UI.Input("");
            if (!UI.Form(null, "Check file hashes", UI.Col(UI.Label($"{files.Length} files", 14, "Tint"), UI.Field("Algorithm", mode),
                UI.Field("Expected (optional)", expected)), "Check", height: 271))
                return;
            string algorithm = (string)mode.SelectedItem;
            string match = expected.Text.Trim().Replace(" ", "").Replace("-", "");
            string report = string.Join("\r\n\r\n", files.Select(path => {
                string digest = Hash(path, algorithm);
                string result = match.Length == 0 ? "" : string.Equals(match, digest, StringComparison.OrdinalIgnoreCase) ? "    Match" : "    Different";
                return Path.GetFileName(path) + result + "\r\n" + digest;
            }));
            UI.Report(null, algorithm, report);
        }

        internal static void Metadata(Settings prefs) {
            string path = UI.Open();
            var f = new FileInfo(path);
            var report = new StringBuilder().AppendLine(f.Name).AppendLine($"{f.Length:N0} bytes")
                .AppendLine($"Modified   {f.LastWriteTime:G}").AppendLine($"Created   {f.CreationTime:G}");
            try {
                using var stream = f.OpenRead();
                var decoder = BitmapDecoder.Create(stream, BitmapCreateOptions.DelayCreation, BitmapCacheOption.OnDemand);
                var frame = decoder.Frames[0];
                report.AppendLine($"{frame.PixelWidth} × {frame.PixelHeight} px     {frame.DpiX:0.#} / {frame.DpiY:0.#} DPI")
                    .AppendLine($"{decoder.Frames.Count} frames     {frame.Format}").AppendLine();
                int count = 0;
                void Read(BitmapMetadata meta, string prefix, int depth) {
                    if (meta == null || depth > 6 || count > 1500)
                        return;
                    foreach (var key in meta) {
                        if (++count > 1500)
                            break;
                        object value;
                        try { value = meta.GetQuery(key); } catch { continue; }
                        if (value is BitmapMetadata inner) { Read(inner, prefix + key, depth + 1); continue; }
                        string text = value is Array list ? string.Join(", ", list.Cast<object>().Take(20)) : value?.ToString();
                        if (!string.IsNullOrEmpty(text))
                            report.AppendLine(prefix + key + "    " + text.Substring(0, Math.Min(1000, text.Length)));
                    }
                }
                Read(frame.Metadata as BitmapMetadata, "", 0);
            } catch (Exception e) when (e is NotSupportedException || e is FileFormatException || e is System.Runtime.InteropServices.COMException) {
                var image = Raster.Load(path);
                report.AppendLine($"{image.PixelWidth} × {image.PixelHeight} px");
                report.AppendLine("Additional tags are unavailable for this codec.");
            }
            var w = UI.Window("Image metadata", 662, 582);
            var output = UI.Input(report.ToString(), multiline: true);
            output.IsReadOnly = true;
            w.Content = UI.Box(UI.Dock(output, UI.Heading("Image metadata"), UI.Wrap(
                UI.Btn("Copy", () => ClipboardAccess.SetText(output.Text), "copy"),
                UI.Btn("Save clean copy", () => Store.SaveAs(w, Raster.Load(path), prefs), "save_2", true,
                    "Re-encode the displayed frame without original metadata"))), "Card", 12, 0);
            w.ShowDialog();
        }

        internal static void ClipboardView(Settings settings) {
            var w = UI.Window("Clipboard viewer", 640, 512);
            var image = new Image { Stretch = Stretch.Uniform, Margin = new Thickness(8) };
            var text = UI.Input("", multiline: true);
            var formats = UI.Label("", 12, "Muted");
            text.IsReadOnly = true;
            var body = new ContentControl { HorizontalContentAlignment = HorizontalAlignment.Stretch, VerticalContentAlignment = VerticalAlignment.Stretch };
            void Refresh() {
                var data = ClipboardAccess.Retry(Clipboard.GetDataObject);
                formats.Text = data == null ? "Empty" : string.Join("   ·   ", data.GetFormats(false));
                image.Source = null;
                text.Clear();
                if (ClipboardAccess.Retry(Clipboard.ContainsImage) || ClipboardAccess.Retry(() => Clipboard.ContainsData("PNG"))) {
                    image.Source = Raster.ClipboardImage();
                    body.Content = image;
                } else {
                    text.Text = ClipboardAccess.Retry(Clipboard.ContainsFileDropList) ? string.Join(Environment.NewLine, ClipboardAccess.Retry(Clipboard.GetFileDropList).Cast<string>()) :
                        ClipboardAccess.Retry(Clipboard.ContainsText) ? ClipboardAccess.Retry(Clipboard.GetText) : "No text, file list or image available.";
                    body.Content = text;
                }
            }
            var buttons = UI.Wrap(UI.Btn("Refresh", Refresh, "restore"),
                UI.Btn("Edit image", () => Workspace.Edit(settings, new Document(Raster.ClipboardImage()), w), "edit"),
                UI.Btn("Save as", () => {
                    if (image.Source is BitmapSource source)
                        Store.SaveAs(w, source, settings);
                    else
                        File.WriteAllText(UI.Save(w, "Clipboard", "Text|*.txt"), text.Text);
                }, "save_2"));
            w.Content = UI.Box(UI.Dock(body, UI.Col(UI.Heading("Clipboard"), formats), buttons), "Card", 12, 0);
            Refresh();
            w.ShowDialog();
        }
    }
}
