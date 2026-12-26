using System;
using System.Linq;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    sealed class LayerStyle {
        public string Name = "", Group = "", Blend = "Normal", Effect = "Original", Overlay = "#FF535F";
        public int Amount = 20, Shadow, Glow, Outline, InnerShadow;
        public bool Hidden, Locked, Linked, Clip, Adjustment, InvertMask, UseOverlay;
        internal bool Enabled => Hidden || Clip || Adjustment || Effect != "Original" ||
            Blend != "Normal" || Shadow > 0 || Glow > 0 || Outline > 0 || InnerShadow > 0 || UseOverlay;
        internal LayerStyle Clone() => (LayerStyle)MemberwiseClone();
    }

    static class LayerRenderer {
        internal static readonly string[] Blends ={
            "Normal","Multiply","Screen","Overlay","Darken","Lighten","Difference","Add","Subtract",
            "Hard light","Soft light","Exclusion","Color burn","Color dodge"
        };
        static double Blend(string op, double b, double t) => op switch {
            "Multiply" => b * t,
            "Screen" => 1 - (1 - b) * (1 - t),
            "Overlay" => b <= .5 ? 2 * b * t : 1 - 2 * (1 - b) * (1 - t),
            "Darken" => Math.Min(t, b),
            "Lighten" => Math.Max(t, b),
            "Difference" => Math.Abs(t - b),
            "Add" => Math.Min(1, t + b),
            "Subtract" => Math.Max(0, b - t),
            "Hard light" => t <= .5 ? 2 * b * t : 1 - 2 * (1 - b) * (1 - t),
            "Soft light" => t <= .5 ? b - (1 - 2 * t) * b * (1 - b) : b + (2 * t - 1) * ((b <= .25 ? ((16 * b - 12) * b + 4) * b : Math.Sqrt(b)) - b),
            "Exclusion" => t + b - 2 * t * b,
            "Color burn" => b >= 1 ? 1 : t <= 0 ? 0 : 1 - Math.Min(1, (1 - b) / t),
            "Color dodge" => b <= 0 ? 0 : t >= 1 ? 1 : Math.Min(1, b / (1 - t)),
            _ => t
        };
        internal static BitmapSource Composite(BitmapSource bottom, BitmapSource top, string operation) {
            int w = bottom.PixelWidth, h = bottom.PixelHeight;
            if (top.PixelWidth != w || top.PixelHeight != h)
                throw new ArgumentException("Layer size mismatch.");
            var data = Raster.Pixels(bottom);
            var layer = Raster.Pixels(top);
            for (int i = 0; i < data.Length; i += 4) {
                if (layer[i + 3] == 0)
                    continue;
                double a = layer[i + 3] / 255.0, b = data[i + 3] / 255.0;
                double alpha = a + b * (1 - a);
                for (int c = 0; c < 3; ++c) {
                    double lower = data[i + c] / 255.0, upper = layer[i + c] / 255.0;
                    double value = (1 - a) * b * lower + a * ((1 - b) * upper + b * Blend(operation, lower, upper));
                    data[i + c] = (byte)UI.Clamp(Math.Round(255 * value / alpha), 0, 255);
                }
                data[i + 3] = (byte)Math.Round(255 * alpha);
            }
            return Raster.From(data, w, h);
        }
        static BitmapSource AlphaEffects(BitmapSource layer, Mark mark, BitmapSource clip) {
            var style = mark.Style;
            int w = layer.PixelWidth, h = layer.PixelHeight;
            var pixels = Raster.Pixels(layer);
            var bounds = mark.Bounds;
            var mask = mark.Mask == null ? null : Raster.Pixels(Raster.Draw(w, h, dc => dc.DrawImage(mark.Mask, bounds)));
            var under = clip == null ? null : Raster.Pixels(clip);
            var tint = UI.ParseColor(style.Overlay);
            double opacity = UI.Clamp(mark.Opacity, 0, 1);
            for (int i = 0; i < pixels.Length; i += 4) {
                if (style.UseOverlay) { pixels[i] = tint.B; pixels[i + 1] = tint.G; pixels[i + 2] = tint.R; }
                double value = opacity * pixels[i + 3];
                if (mask != null)
                    value *= (style.InvertMask ? 255 - mask[i + 3] : mask[i + 3]) / 255.0;
                if (under != null)
                    value *= under[i + 3] / 255.0;
                pixels[i + 3] = (byte)Math.Round(value);
                if (pixels[i + 3] == 0)
                    pixels[i] = pixels[i + 1] = pixels[i + 2] = 0;
            }
            var subject = Raster.From(pixels, w, h);
            if (style.Shadow <= 0 && style.Glow <= 0 && style.Outline <= 0 && style.InnerShadow <= 0)
                return subject;
            byte[] Soft(int radius) => Raster.Pixels(Filters.Apply(subject, "Blur", UI.Clamp(radius, 1, 100)));
            var shadow = style.Shadow > 0 ? Soft(style.Shadow) : null;
            var glow = style.Glow > 0 ? Soft(style.Glow) : null;
            var inner = style.InnerShadow > 0 ? Soft(style.InnerShadow) : null;
            var edge = style.Outline > 0 ? Masks.Grow(pixels, w, h, UI.Clamp(style.Outline, 1, 100), false) : null;
            var output = new byte[pixels.Length];
            int offset = UI.Clamp(style.Shadow, 0, 100) / 2;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    int i = 4 * (y * w + x);
                    if (shadow != null && y >= offset)
                        output[i + 3] = (byte)(shadow[i - 4 * offset * w + 3] * .6);
                    if (glow != null || edge != null) {
                        int v = Math.Max(glow == null ? 0 : Math.Min(255, glow[i + 3] * 2), edge == null ? 0 : edge[i + 3]);
                        if (v > output[i + 3]) {
                            output[i] = tint.B;
                            output[i + 1] = tint.G;
                            output[i + 2] = tint.R;
                            output[i + 3] = (byte)v;
                        }
                    }
                    if (inner != null) {
                        double f = .5 + .5 * inner[i + 3] / 255.0;
                        for (int c = 0; c < 3; ++c)
                            pixels[i + c] = (byte)Math.Round(f * pixels[i + c]);
                    }
                }
            var fx = Raster.From(output, w, h);
            if (inner != null)
                subject = Raster.From(pixels, w, h);
            return Raster.Draw(w, h, dc => {
                var r = new Rect(0, 0, w, h);
                dc.DrawImage(fx, r);
                dc.DrawImage(subject, r);
            });
        }
        internal static BitmapSource Layer(Document d, Mark m, BitmapSource below, BitmapSource clip = null) {
            // Even imported projects must not turn a solid cover into a
            // translucent or source-dependent effect.
            if (m.Kind == Tool.Redact)
                return Raster.Draw(d.W, d.H, dc => Renderer.DrawMark(dc, m, d.Bounds));
            var mark = m.Clone();
            mark.Opacity = 1;
            var style = mark.Style;
            var adjusted = style.Adjustment ? Filters.Apply(below, style.Effect, style.Amount) : null;
            var layer = Raster.Draw(d.W, d.H, dc => {
                if (style.Adjustment) {
                    dc.PushClip(new RectangleGeometry(mark.Bounds));
                    dc.DrawImage(adjusted, d.Bounds);
                    dc.Pop();
                } else if (mark.Filter)
                    Renderer.Filter(dc, d, below, mark);
                else
                    Renderer.DrawMark(dc, mark, d.Bounds);
            });
            if (!style.Adjustment && style.Effect != "Original") {
                if (style.Effect == "Trim borders")
                    throw new ArgumentException("Trim the document in Effects instead.");
                layer = Filters.Apply(layer, style.Effect, style.Amount);
            }
            return AlphaEffects(layer, m, style.Clip ? clip : null);
        }
        internal static BitmapSource Render(Document doc, bool backdrop) {
            BitmapSource below = doc.Source, last = doc.Source;
            for (int i = 0; i < doc.Marks.Count; ++i) {
                Mark m = doc.Marks[i];
                if (m.Style.Hidden)
                    continue;
                if (!m.Style.Enabled && m.Mask == null && (i + 1 >= doc.Marks.Count || !doc.Marks[i + 1].Style.Clip)) {
                    int first = i;
                    while (i + 1 < doc.Marks.Count && !doc.Marks[i + 1].Style.Enabled && doc.Marks[i + 1].Mask == null &&
                           (i + 2 >= doc.Marks.Count || !doc.Marks[i + 2].Style.Clip))
                        ++i;
                    var part = new Document(below) { Marks = doc.Marks.GetRange(first, i - first + 1) };
                    below = Renderer.Render(part, false);
                    last = below;
                    continue;
                }
                var layer = Layer(doc, m, below, last);
                if (m.Kind == Tool.Redact || m.Style.Blend == "Normal") {
                    below = Raster.Draw(doc.W, doc.H, dc => { dc.DrawImage(below, doc.Bounds); dc.DrawImage(layer, doc.Bounds); });
                } else
                    below = Composite(below, layer, m.Style.Blend);
                last = layer;
            }
            return !backdrop || doc.Background.Mode == 0 ? below : Renderer.Frame(below, doc.Background);
        }
    }
}
