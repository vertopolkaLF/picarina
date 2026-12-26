using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    static partial class ImageTools {
        internal static void Analyze(BitmapSource src, Window owner = null) {
            var thumb = Raster.Fit(src, 1024);
            var pixels = Raster.Pixels(thumb);
            var histogram = new Dictionary<int, int>();
            int transparent = 0;
            for (int i = 0; i < pixels.Length; i += 4) {
                if (pixels[i + 3] < 255)
                    ++transparent;
                int quantized = ((pixels[i + 2] & 248) << 16) | ((pixels[i + 1] & 248) << 8) | (pixels[i] & 248);
                if (!histogram.TryGetValue(quantized, out int n))
                    n = 0;
                histogram[quantized] = n + 1;
            }
            var win = UI.Window("Image analysis", 584, 586, owner);
            var content = UI.Col(UI.Label($"{src.PixelWidth} × {src.PixelHeight} px", 20, "Ink", true),
                UI.Label($"Average color   {UI.Hex(Filters.Average(pixels))}     Transparent pixels   {(double)transparent * 400 / pixels.Length:0.0}%", 13, "Muted"),
                UI.Heading("Frequent colors"));
            foreach (var pair in histogram.OrderByDescending(p => p.Value).Take(12)) {
                var hex = $"#{pair.Key:X6}";
                var chip = UI.Box(null);
                chip.Height = 26;
                chip.Width = 74;
                chip.Background = UI.BrushOf(hex);
                var color = UI.ParseColor(hex);
                var ratios = UI.Label($"White   {Filters.Contrast(color, Colors.White):0.00}     Black   {Filters.Contrast(color, Colors.Black):0.00}", 12, "Muted");
                content.Add(UI.Dock(ratios, left: UI.Row(chip, UI.Btn(hex, () => ClipboardAccess.SetText(hex), "copy")),
                    right: UI.Label($"{pair.Value * 400.0 / pixels.Length:0.0}%", 12, "Tint")));
            }
            content.Add(UI.Label("Estimated from a 1,024 px sample grouped by nearby colors. Ratios use WCAG relative luminance.", 12, "Muted"));
            win.Content = UI.Box(UI.Scroll(content), "Card", 16, 0);
            win.ShowDialog();
        }

        internal static Document Arrange(IReadOnlyList<BitmapSource> images, int columns, int gap, int alignment, bool transparent) {
            if (images.Count == 0)
                throw new ArgumentException("Choose at least one image.");
            columns = UI.Clamp(columns, 1, images.Count);
            int rows = (images.Count + columns - 1) / columns;
            int[] colWidth = new int[columns], rowHeight = new int[rows];
            for (int i = 0; i < images.Count; ++i) {
                colWidth[i % columns] = Math.Max(colWidth[i % columns], images[i].PixelWidth);
                rowHeight[i / columns] = Math.Max(rowHeight[i / columns], images[i].PixelHeight);
            }
            int w = checked(colWidth.Sum() + (columns - 1) * gap), h = checked(rowHeight.Sum() + (rows - 1) * gap);
            var result = new Document(Raster.Solid(w, h, transparent ? Colors.Transparent : Colors.White));
            int left = 0, top = 0;
            for (int i = 0; i < images.Count; ++i) {
                int c = i % columns, r = i / columns;
                int x = left + (colWidth[c] - images[i].PixelWidth) * alignment / 2;
                int y = top + (rowHeight[r] - images[i].PixelHeight) * alignment / 2;
                result.Marks.Add(new Mark { Kind = Tool.Image, Asset = images[i], X = x, Y = y, EndX = x + images[i].PixelWidth, EndY = y + images[i].PixelHeight });
                if (c + 1 == columns) { left = 0; top += rowHeight[r] + gap; } else
                    left += colWidth[c] + gap;
            }
            return result;
        }
        internal static void Combine(Settings settings) {
            var files = UI.OpenMany();
            var list = new ListBox { Height = 176, ItemsSource = files, SelectedIndex = 0 };
            void Move(int delta) {
                int i = list.SelectedIndex, j = i + delta;
                if (i < 0 || j < 0 || j >= files.Length)
                    return;
                (files[i], files[j]) = (files[j], files[i]);
                list.Items.Refresh();
                list.SelectedIndex = j;
            }
            var layout = UI.Choice(new[] { "Vertical", "Horizontal", "Grid" });
            var cols = UI.Input("2");
            var spacing = UI.Input("12");
            var align = UI.Choice(new[] { "Start", "Center", "End" }, 1);
            var transparent = UI.Check("Transparent gaps", true);
            var body = UI.Col(list, UI.Row(UI.Btn("Up", () => Move(-1), "arrow_up"), UI.Btn("Down", () => Move(1), "arrow_down")),
                UI.Field("Layout", layout), UI.Field("Grid columns", cols), UI.Field("Spacing", spacing), UI.Field("Alignment", align), transparent);
            int count = 1, gap = 0;
            if (!UI.Form(null, "Combine images", body, "Combine", () => {
                count = layout.SelectedIndex == 0 ? 1 : layout.SelectedIndex == 1 ? files.Length : UI.Number(cols, 1, 256);
                gap = UI.Number(spacing, 0, 2000);
            }, width: 600, height: 570))
                return;
            var images = new List<BitmapSource>();
            long pixels = 0;
            foreach (string file in files) {
                var image = Raster.Load(file);
                pixels += (long)image.PixelWidth * image.PixelHeight;
                if (pixels > Raster.MaxPixels)
                    throw new ArgumentException("Choose fewer or smaller images.");
                images.Add(image);
            }
            Workspace.Edit(settings, Arrange(images, count, gap, align.SelectedIndex, transparent.IsChecked == true));
        }

        internal static IEnumerable<Int32Rect> Tiles(int width, int height, int cols, int rows) {
            if (cols <= 0 || rows <= 0 || cols > width || rows > height || (long)cols * rows > 10000)
                throw new ArgumentException("Choose a grid with up to 10,000 non-empty cells.");
            for (int y = 0; y < rows; ++y)
                for (int x = 0; x < cols; ++x) {
                    int x0 = x * width / cols, y0 = y * height / rows;
                    yield return new Int32Rect(x0, y0, (x + 1) * width / cols - x0, (y + 1) * height / rows - y0);
                }
        }
        internal static void Split(Settings settings) {
            string file = UI.Open();
            var image = Raster.Load(file);
            var cols = UI.Input("2");
            var rows = UI.Input("2");
            int nx = 0, ny = 0;
            if (!UI.Form(null, "Split image", UI.Col(UI.Label($"{image.PixelWidth} × {image.PixelHeight} px", 14, "Tint"),
                UI.Field("Columns", cols), UI.Field("Rows", rows)), "Choose folder", () => {
                    nx = UI.Number(cols, 1, image.PixelWidth);
                    ny = UI.Number(rows, 1, image.PixelHeight);
                    if (nx * ny > 10000)
                        throw new ArgumentException("Choose up to 10,000 pieces.");
                }, height: 282))
                return;
            string dir = UI.Folder(Path.GetDirectoryName(file));
            int index = 0;
            foreach (var r in Tiles(image.PixelWidth, image.PixelHeight, nx, ny)) {
                var data = Raster.Encode(Raster.Crop(image, r), "." + settings.Format, settings.Quality);
                Store.Unique(dir, Path.GetFileNameWithoutExtension(file) + "-" + (++index).ToString("000"), "." + settings.Format, data);
            }
            Workflow.Toast(image, $"{index} tiles saved", settings);
        }
        internal static BitmapSource Difference(BitmapSource a, BitmapSource b, out double different) {
            int width = Math.Max(a.PixelWidth, b.PixelWidth), height = Math.Max(a.PixelHeight, b.PixelHeight);
            var output = new byte[Raster.Size(width, height)];
            var first = Raster.Pixels(a);
            var second = Raster.Pixels(b);
            int changed = 0;
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x) {
                    int i = 4 * (y * width + x);
                    output[i + 3] = 255;
                    if (x >= a.PixelWidth || x >= b.PixelWidth || y >= a.PixelHeight || y >= b.PixelHeight) {
                        if ((x < a.PixelWidth && y < a.PixelHeight) || (x < b.PixelWidth && y < b.PixelHeight)) {
                            output[i + 2] = 255;
                            output[i] = 146;
                            changed++;
                        }
                        continue;
                    }
                    int left = (y * a.PixelWidth + x) * 4, right = (y * b.PixelWidth + x) * 4;
                    int alpha = Math.Abs(first[left + 3] - second[right + 3]);
                    int amount = 0;
                    for (int c = 0; c < 3; ++c) {
                        int diff = Math.Max(alpha, Math.Abs(first[left + c] - second[right + c]));
                        amount += diff;
                        output[i + c] = (byte)Math.Min(255, diff * 4);
                    }
                    if (amount > 0)
                        ++changed;
                }
            different = (double)changed / (width * height);
            return Raster.From(output, width, height);
        }
        internal static void Compare(Settings prefs) {
            string[] files = UI.OpenMany();
            if (files.Length == 1)
                files = new[] { files[0], UI.Open() };
            if (files.Length != 2)
                throw new ArgumentException("Select two images to compare.");
            var a = Raster.Load(files[0]);
            var b = Raster.Load(files[1]);
            var diff = Difference(a, b, out var changed);
            double w = diff.PixelWidth, h = diff.PixelHeight;
            var win = UI.Window("Compare images", 1020, 740);
            var mode = UI.Choice(new[] { "Wipe", "Opacity", "Difference", "Side by side" }, 0, 156);
            var slider = new Slider { Minimum = 0, Maximum = 1, Value = .5, Margin = new Thickness(16, 0, 16, 0), VerticalAlignment = VerticalAlignment.Center };
            var draw = new DrawingGroup();
            var preview = new Image { Source = new DrawingImage(draw), Stretch = Stretch.Uniform };
            void Draw() {
                using var dc = draw.Open();
                dc.DrawRectangle(Brushes.Transparent, null, new Rect(0, 0, mode.SelectedIndex == 3 ? w * 2 : w, h));
                if (mode.SelectedIndex == 2) { dc.DrawImage(diff, new Rect(0, 0, w, h)); return; }
                dc.DrawImage(a, new Rect(0, 0, a.PixelWidth, a.PixelHeight));
                if (mode.SelectedIndex == 0)
                    dc.PushClip(new RectangleGeometry(new Rect(0, 0, w * slider.Value, h)));
                else
                    dc.PushOpacity(mode.SelectedIndex == 1 ? slider.Value : 1);
                dc.DrawImage(b, new Rect(mode.SelectedIndex == 3 ? w : 0, 0, b.PixelWidth, b.PixelHeight));
                dc.Pop();
                if (mode.SelectedIndex == 0)
                    dc.DrawLine(new Pen(UI.B("Accent"), Math.Max(1, w / 650)), new Point(w * slider.Value, 0), new Point(w * slider.Value, h));
            }
            Draw();
            slider.ValueChanged += (_, __) => Draw();
            mode.SelectionChanged += (_, __) => Draw();
            var controls = UI.Dock(slider, left: mode, right: UI.Wrap(
                UI.Btn("Edit overlay", () => {
                    var doc = new Document(a);
                    if (w > a.PixelWidth || h > a.PixelHeight)
                        doc.Extend(0, 0, (int)w - a.PixelWidth, (int)h - a.PixelHeight);
                    doc.Marks.Add(new Mark { Kind = Tool.Image, Asset = b, EndX = b.PixelWidth, EndY = b.PixelHeight, Opacity = slider.Value });
                    Workspace.Edit(prefs, doc, win);
                }, "layers"), UI.Btn("Export GIF", () => Media.BeforeAfter(win, a, b, prefs), "film"),
                UI.Btn("Save difference", () => Store.SaveAs(win, diff, prefs), "save_2")));
            win.Content = UI.Box(UI.Dock(preview, controls, UI.Label(
                $"{Path.GetFileName(files[0])}   /   {Path.GetFileName(files[1])}       {changed:P2} pixels differ", 13, "Tint")), "Base", 14, 0);
            win.ShowDialog();
        }
        internal static void Batch(Settings settings, string command) {
            var files = UI.OpenMany();
            bool thumb = command == "thumbnails", stamp = command == "watermark", icon = command == "icon";
            var watermark = stamp ? Stamp.Configure(files[0]) : null;
            if (stamp && watermark == null)
                return;
            var format = UI.Choice(Raster.Formats, Array.IndexOf(Raster.Formats, icon ? "ico" : thumb ? "jpg" : settings.Format));
            var edge = UI.Input(thumb ? "320" : "0");
            var height = UI.Input("180");
            var pattern = UI.Input("{filename}" + (thumb ? "-thumb" : stamp ? "-marked" : "-converted"));
            var quality = UI.Input(settings.Quality.ToString());
            var effect = UI.Choice(Filters.Names);
            var folder = UI.Input(Path.GetDirectoryName(files[0]));
            var body = UI.Col(UI.Label($"{files.Length} images. Source files are kept.", 13, "Muted"), UI.Field("Format", format),
                UI.Field(thumb ? "Width" : "Max side (0 = full)", edge), thumb ? UI.Field("Height", height) : null,
                UI.Field("Quality", quality), UI.Field("Effect", effect), UI.Field("Name template", pattern),
                UI.Label("Use {filename}, {width}, {height}, {date} or {n}.", 12, "Muted"),
                thumb ? UI.Label("Thumbnails fill the requested size with a centered crop.", 12, "Tint") : null,
                UI.Field("Destination", UI.Dock(folder, right: UI.Btn("Browse", () => folder.Text = UI.Folder(folder.Text)))));
            int side = 0, q = 0, hh = 0;
            if (!UI.Form(null, thumb ? "Create thumbnails" : stamp ? "Watermark images" : icon ? "Create icons" : "Resize and convert",
                body, "Process", () => {
                    side = UI.Number(edge, thumb ? 1 : 0, 65535);
                    q = UI.Number(quality, 1, 100);
                    if (thumb) { hh = UI.Number(height, 1, 65535); Raster.Size(side, hh); }
                    if (!Path.IsPathRooted(folder.Text))
                        throw new ArgumentException("Choose an output folder.");
                }, width: 614, height: 506))
                return;
            string ext = "." + (string)format.SelectedItem;
            int index = 0;
            var errors = new List<string>();
            BitmapSource first = null;
            foreach (string file in files) {
                try {
                    var image = Raster.Load(file);
                    if (thumb)
                        image = FillSize(image, side, hh);
                    else if (side > 0)
                        image = Raster.Fit(image, side);
                    var result = Filters.Apply(image, (string)effect.SelectedItem, 18);
                    if (watermark != null)
                        result = watermark.Apply(result);
                    string name = Store.Name(pattern.Text.Replace("{filename}", Path.GetFileNameWithoutExtension(file)),
                        result.PixelWidth, result.PixelHeight, ++index);
                    Store.Unique(folder.Text, name, ext, Raster.Encode(result, ext, q));
                    first ??= Raster.Fit(result, 128);
                } catch (Exception e) { errors.Add(Path.GetFileName(file) + "   " + e.Message); }
            }
            if (errors.Any())
                UI.Report(null, "Skipped images", string.Join(Environment.NewLine, errors));
            if (first != null)
                Workflow.Toast(first, $"{files.Length - errors.Count} files saved", settings);
        }
    }
}
