using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    static partial class ImageTools {
        internal static BitmapSource FillSize(BitmapSource source, int width, int height) {
            Raster.Size(width, height);
            int w = source.PixelWidth, h = source.PixelHeight;
            double ratio = (double)width / height;
            int cropW = Math.Min(w, Math.Max(1, (int)Math.Round(h * ratio)));
            int cropH = Math.Min(h, Math.Max(1, (int)Math.Round(w / ratio)));
            var crop = Raster.Crop(source, new Int32Rect((w - cropW) / 2, (h - cropH) / 2, cropW, cropH));
            return Raster.Scale(crop, width, height);
        }
        internal static BitmapSource Sheet(IReadOnlyList<BitmapSource> images, IReadOnlyList<string> labels,
                                            int columns, int thumbWidth, int thumbHeight, int gap, bool dark,
                                            int padding = -1, string title = null, bool outlines = false, bool shadows = false) {
            if (images.Count == 0 || columns < 1)
                throw new ArgumentException("Choose at least one image.");
            columns = Math.Min(columns, images.Count);
            int rows = (images.Count + columns - 1) / columns;
            int labelHeight = labels != null ? UI.Clamp(thumbWidth / 10, 24, 50) : 0;
            if (padding < 0)
                padding = gap;
            int heading = string.IsNullOrWhiteSpace(title) ? 0 : 42;
            int width = checked(columns * thumbWidth + (columns - 1) * gap + padding * 2);
            int height = checked(rows * (thumbHeight + labelHeight) + (rows - 1) * gap + padding * 2 + heading);
            var bg = dark ? UI.B("Base") : Brushes.White;
            var fg = dark ? UI.B("Ink") : UI.B("Card");
            return Raster.Draw(width, height, dc => {
                dc.DrawRectangle(bg, null, new Rect(0, 0, width, height));
                if (heading > 0) {
                    var text = new FormattedText(title, CultureInfo.CurrentUICulture, FlowDirection.LeftToRight,
                        new Typeface(UI.Font, FontStyles.Normal, FontWeights.SemiBold, FontStretches.Normal), 18, fg, 1) {
                        MaxTextWidth = width - padding * 2,
                        MaxLineCount = 1,
                        Trimming = TextTrimming.CharacterEllipsis
                    };
                    dc.DrawText(text, new Point(padding, padding + 4));
                }
                for (int i = 0; i < images.Count; ++i) {
                    var source = images[i];
                    int x = padding + (i % columns) * (thumbWidth + gap), y = padding + heading + (i / columns) * (thumbHeight + labelHeight + gap);
                    var box = new Rect(x, y, thumbWidth, thumbHeight);
                    if (shadows) {
                        var shadow = box;
                        shadow.Offset(0, 3);
                        var shade = new SolidColorBrush(Color.FromArgb(dark ? (byte)31 : (byte)13, 0, 0, 0));
                        for (int j = 0; j < 5; ++j) {
                            dc.DrawRoundedRectangle(shade, null, shadow, 6 + j, 6 + j);
                            shadow.Inflate(1, 1);
                        }
                    }
                    dc.DrawRoundedRectangle(dark ? UI.BrushOf("#1D2431") : UI.BrushOf("#EFF2F7"), null, box, 6, 6);
                    double factor = Math.Min((double)thumbWidth / source.PixelWidth, (double)thumbHeight / source.PixelHeight);
                    int w = Math.Max(1, (int)Math.Round(source.PixelWidth * factor)), h = Math.Max(1, (int)Math.Round(source.PixelHeight * factor));
                    dc.PushClip(new RectangleGeometry(box, 6, 6));
                    dc.DrawImage(source, new Rect(x + (thumbWidth - w) / 2, y + (thumbHeight - h) / 2, w, h));
                    dc.Pop();
                    if (outlines)
                        dc.DrawRoundedRectangle(null, new Pen(dark ? UI.B("Rim") : UI.BrushOf("#C0C8D3"), 1), box, 6, 6);
                    if (labels == null)
                        continue;
                    var label = new FormattedText(labels[i], CultureInfo.CurrentUICulture, FlowDirection.LeftToRight,
                        new Typeface(UI.Font, FontStyles.Normal, FontWeights.Medium, FontStretches.Normal),
                        UI.Clamp(labelHeight * .48, 12, 22), fg, 1) {
                        MaxTextWidth = thumbWidth,
                        MaxLineCount = 1,
                        TextAlignment = TextAlignment.Center,
                        Trimming = TextTrimming.CharacterEllipsis
                    };
                    dc.DrawText(label, new Point(x, y + thumbHeight + (labelHeight - label.Height) / 2 + 2));
                }
            });
        }
        internal static void ContactSheet(Settings settings) {
            string[] files = UI.OpenMany();
            var cols = UI.Input(Math.Ceiling(Math.Sqrt(files.Length)).ToString());
            var width = UI.Input("320");
            var height = UI.Input("200");
            var gap = UI.Input("16");
            var labels = UI.Choice(new[] { "File names", "Number and filename", "Numbers", "None" });
            var dark = UI.Check("Dark background", true);
            var padding = UI.Input("16");
            var title = UI.Input("");
            var outlines = UI.Check("Tile borders");
            var shadows = UI.Check("Tile shadows");
            int nx = 0, w = 0, h = 0, space = 0, outer = 0;
            var form = UI.Col(UI.Label($"{files.Length} files in one labeled grid, in the order selected.", 13, "Muted"),
                UI.Field("Columns", cols), UI.Field("Tile width", width), UI.Field("Tile height", height), UI.Field("Gap", gap),
                UI.Field("Outer padding", padding), UI.Field("Title", title), UI.Field("Captions", labels), UI.Wrap(dark, outlines, shadows));
            if (!UI.Form(null, "Image contact sheet", form, "Create", () => {
                nx = UI.Number(cols, 1, 256);
                w = UI.Number(width, 32, 4096);
                h = UI.Number(height, 32, 4096);
                space = UI.Number(gap, 0, 256);
                outer = UI.Number(padding, 0, 512);
                int rows = (files.Length + nx - 1) / nx;
                Raster.Size(checked(Math.Min(files.Length, nx) * (w + space) - space + outer * 2),
                    checked(rows * (h + space + (labels.SelectedIndex == 3 ? 0 : UI.Clamp(w / 10, 24, 50))) - space + outer * 2 + (title.Text.Trim().Length > 0 ? 42 : 0)));
            }, width: 540, height: 534))
                return;
            var sources = new List<BitmapSource>();
            var names = new List<string>();
            foreach (string path in files) {
                var source = Raster.Load(path);
                int edge = Math.Max(1, (int)Math.Ceiling(Math.Max(source.PixelWidth, source.PixelHeight) *
                    Math.Min((double)w / source.PixelWidth, (double)h / source.PixelHeight)));
                sources.Add(Raster.Fit(source, edge));
                string number = sources.Count.ToString("00");
                names.Add(labels.SelectedIndex switch { 1 => number + "  " + Path.GetFileName(path), 2 => number, _ => Path.GetFileName(path) });
            }
            var sheet = Sheet(sources, labels.SelectedIndex == 3 ? null : names, nx, w, h, space, dark.IsChecked == true,
                outer, title.Text.Trim(), outlines.IsChecked == true, shadows.IsChecked == true);
            Workspace.Edit(settings, new Document(sheet));
        }
        internal static void Strip(Settings prefs) {
            string[] paths = UI.OpenMany();
            string dir = UI.Folder(Path.GetDirectoryName(paths[0]));
            var errors = new List<string>();
            int saved = 0;
            foreach (var path in paths) {
                try {
                    var src = Raster.Load(path);
                    Store.Unique(dir, Path.GetFileNameWithoutExtension(path) + "-clean", ".png", Raster.Encode(src, ".png"));
                    ++saved;
                } catch (Exception ex) { errors.Add(Path.GetFileName(path) + "   " + ex.Message); }
            }
            UI.Report(null, "Remove metadata", $"Saved {saved} clean PNG copies in {dir}.\r\nOnly the first frame of each image is exported.\r\n" +
                string.Join(Environment.NewLine, errors));
        }
    }
}
