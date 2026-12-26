using System;
using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    sealed class Stamp {
        internal string Text = "", Color = "#FFFFFF";
        internal BitmapSource Logo;
        internal int Size = 24, Scale = 25, Margin = 20, Rotation, Position = 8, Opacity = 80;

        internal BitmapSource Apply(BitmapSource src, double scale = 1) {
            int w = src.PixelWidth, h = src.PixelHeight;
            double size = Math.Max(1, Size * scale);
            var text = new FormattedText(Text, CultureInfo.CurrentUICulture, FlowDirection.LeftToRight,
                new Typeface(UI.Font, FontStyles.Normal, FontWeights.Bold, FontStretches.Normal), size, UI.BrushOf(Color), 1);
            double width = Logo == null ? text.Width : w * Scale / 100.0;
            double height = Logo == null ? text.Height : Logo.PixelHeight * width / Logo.PixelWidth;
            double angle = Math.PI * Rotation / 180;
            double a = Math.Abs(Math.Cos(angle)), b = Math.Abs(Math.Sin(angle));
            double outerWidth = width * a + height * b, outerHeight = height * a + width * b;
            double x = (Position % 3) switch { 0 => Margin * scale + outerWidth / 2, 1 => w / 2.0, _ => w - Margin * scale - outerWidth / 2 };
            double y = (Position / 3) switch { 0 => Margin * scale + outerHeight / 2, 1 => h / 2.0, _ => h - Margin * scale - outerHeight / 2 };
            return Raster.Draw(w, h, dc => {
                dc.DrawImage(src, new Rect(0, 0, w, h));
                dc.PushTransform(new TranslateTransform(x, y));
                dc.PushTransform(new RotateTransform(Rotation));
                dc.PushOpacity(Opacity / 100.0);
                if (Logo != null)
                    dc.DrawImage(Logo, new Rect(-width / 2, -height / 2, width, height));
                else {
                    var anchor = new Point(-width / 2, -height / 2);
                    var shape = text.BuildGeometry(anchor);
                    dc.DrawGeometry(UI.BrushOf(Color), new Pen(UI.BrushOf("#55000000"), size * .06), shape);
                }
                dc.Pop();
                dc.Pop();
                dc.Pop();
            });
        }
        internal static Stamp Configure(string path) {
            var source = Raster.Load(path);
            var thumb = Raster.Fit(source, 440);
            var sample = new Image { Height = 210, Source = thumb, Stretch = Stretch.Uniform };
            var mark = new Stamp { Text = "Picarina", Size = UI.Clamp(source.PixelWidth / 22, 10, 160) };
            var text = UI.Input(mark.Text);
            var kind = UI.Choice(new[] { "Text", "Image" });
            var pick = UI.Input("");
            var size = UI.Input(mark.Size.ToString());
            var scale = UI.Input("25");
            var margin = UI.Input(mark.Margin.ToString());
            var rotation = UI.Input("0");
            var opacity = UI.Input("80");
            var position = UI.Choice(new[] { "Top left", "Top center", "Top right", "Middle left", "Center", "Middle right", "Bottom left", "Bottom center", "Bottom right" }, 8);
            void Read() {
                mark.Text = text.Text;
                if (kind.SelectedIndex == 0 && string.IsNullOrWhiteSpace(mark.Text))
                    throw new ArgumentException("Enter watermark text.");
                mark.Logo = kind.SelectedIndex == 1 ? Raster.Load(pick.Text) : null;
                mark.Size = UI.Number(size, 1, 1024);
                mark.Margin = UI.Number(margin, 0, 4096);
                mark.Rotation = UI.Number(rotation, -360, 360);
                mark.Opacity = UI.Number(opacity, 1, 100);
                mark.Scale = UI.Number(scale, 1, 100);
                mark.Position = position.SelectedIndex;
            }
            void Update() {
                Read();
                sample.Source = mark.Apply(thumb, (double)thumb.PixelWidth / source.PixelWidth);
            }
            var color = UI.Btn("Color", () => { mark.Color = UI.ChooseColor(mark.Color); Update(); }, "palette");
            var panel = UI.Col(sample, UI.Field("Source", kind), UI.Field("Text", UI.Dock(text, right: color)), UI.Field("Text size", size),
                UI.Field("Logo", UI.Dock(pick, right: UI.Btn("Browse", () => { pick.Text = UI.Open(); kind.SelectedIndex = 1; Update(); }))),
                UI.Field("Logo width (%)", scale), UI.Field("Anchor", position), UI.Field("Margin (px)", margin),
                UI.Field("Angle", rotation), UI.Field("Opacity (%)", opacity), UI.Btn("Refresh preview", Update, "restore"));
            Update();
            position.SelectionChanged += (_, __) => UI.Try(Update);
            return UI.Form(null, "Watermark", panel, "Choose export", Read, width: 540, height: 768) ? mark : null;
        }
    }
}
