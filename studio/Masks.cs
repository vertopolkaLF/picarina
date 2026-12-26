using System;
using System.Collections.Generic;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    static class Masks {
        static byte[] Alpha(int w, int h) => new byte[Raster.Size(w, h)];
        static BitmapSource Bake(int w, int h, byte[] p) {
            for (int i = 0; i < p.Length; i += 4)
                p[i] = p[i + 1] = p[i + 2] = 255;
            return Raster.From(p, w, h);
        }
        internal static BitmapSource Rectangle(Document d, Rect r, bool ellipse = false) =>
            Raster.Draw(d.W, d.H, dc => {
                if (ellipse)
                    dc.DrawEllipse(Brushes.White, null, new Point(r.X + r.Width / 2, r.Y + r.Height / 2), r.Width / 2, r.Height / 2);
                else
                    dc.DrawRectangle(Brushes.White, null, r);
            });
        internal static BitmapSource Path(Document d, List<double> points, bool stroke, double width) {
            if (points.Count < 4)
                throw new InvalidOperationException("Drag to draw the selection.");
            var g = new StreamGeometry();
            using (var c = g.Open()) {
                c.BeginFigure(new Point(points[0], points[1]), !stroke, !stroke);
                for (int i = 2; i < points.Count; i += 2)
                    c.LineTo(new Point(points[i], points[i + 1]), true, true);
            }
            var pen = new Pen(Brushes.White, width) { StartLineCap = PenLineCap.Round, EndLineCap = PenLineCap.Round, LineJoin = PenLineJoin.Round };
            return Raster.Draw(d.W, d.H, dc => dc.DrawGeometry(stroke ? null : Brushes.White, stroke ? pen : null, g));
        }
        internal static BitmapSource Wand(BitmapSource image, Point seed, int tolerance, bool connected) {
            int w = image.PixelWidth, h = image.PixelHeight;
            var src = Raster.Pixels(image);
            var output = Alpha(w, h);
            int index = UI.Clamp((int)seed.Y, 0, h - 1) * w + UI.Clamp((int)seed.X, 0, w - 1);
            bool Similar(int i) {
                for (int c = 0; c < 4; ++c)
                    if (Math.Abs(src[4 * index + c] - src[4 * i + c]) > tolerance)
                        return false;
                return true;
            }
            if (connected) {
                var pending = new Queue<int>();
                void Test(int i) {
                    if (output[i * 4] != 0)
                        return;
                    output[i * 4] = 1;
                    if (Similar(i)) { output[i * 4 + 3] = 255; pending.Enqueue(i); }
                }
                Test(index);
                while (pending.Count > 0) {
                    int pos = pending.Dequeue();
                    if (pos % w != 0)
                        Test(pos - 1);
                    if (pos % w != w - 1)
                        Test(pos + 1);
                    if (pos >= w)
                        Test(pos - w);
                    if (pos < w * (h - 1))
                        Test(pos + w);
                }
            } else
                for (int i = 0; i < w * h; ++i)
                    if (Similar(i))
                        output[i * 4 + 3] = 255;
            return Bake(w, h, output);
        }
        // Sliding extrema, linear in the number of pixels even with a wide radius.
        internal static byte[] Grow(byte[] input, int w, int h, int radius, bool shrink) {
            byte[] Pass(byte[] p, int lines, int n, int step, int distance) {
                var output = Alpha(w, h);
                var deque = new int[n];
                for (int line = 0; line < lines; ++line) {
                    int first = 0, last = 0, added = 0, start = 4 * line * distance + 3;
                    for (int pos = 0; pos < n; ++pos) {
                        int right = Math.Min(n, pos + radius + 1);
                        while (added < right) {
                            int alpha = p[start + added * step];
                            while (last > first) {
                                int candidate = p[start + deque[last - 1] * step];
                                if (shrink ? candidate < alpha : candidate > alpha)
                                    break;
                                --last;
                            }
                            deque[last++] = added++;
                        }
                        while (first < last && deque[first] < pos - radius)
                            ++first;
                        output[start + pos * step] = p[start + deque[first] * step];
                    }
                }
                return output;
            }
            return Pass(Pass(input, h, w, 4, w), w, h, 4 * w, 1);
        }
        internal static BitmapSource Change(BitmapSource mask, string action, int radius = 4) {
            int w = mask.PixelWidth, h = mask.PixelHeight;
            if (action == "Feather")
                return Filters.Apply(mask, "Blur", radius);
            var p = Raster.Pixels(mask);
            if (action == "Invert") {
                for (int i = 3; i < p.Length; i += 4)
                    p[i] = (byte)(255 - p[i]);
            } else if (action == "Border") {
                var inner = Grow(p, w, h, radius, true);
                p = Grow(p, w, h, radius, false);
                for (int i = 3; i < p.Length; i += 4)
                    p[i] = (byte)(p[i] - inner[i]);
            } else
                p = Grow(p, w, h, radius, action == "Contract");
            return Bake(w, h, p);
        }
        internal static BitmapSource Combine(BitmapSource a, BitmapSource b, bool subtract) {
            if (a == null)
                return subtract ? Change(b, "Invert") : b;
            int w = a.PixelWidth, h = a.PixelHeight;
            var p = Raster.Pixels(a);
            var q = Raster.Pixels(Raster.Scale(b, w, h));
            for (int i = 3; i < p.Length; i += 4)
                p[i] = subtract ? (byte)(p[i] * (255 - q[i]) / 255) : Math.Max(p[i], q[i]);
            return Bake(w, h, p);
        }
        internal static BitmapSource Visible(BitmapSource mask) {
            var p = Raster.Pixels(mask);
            for (int i = 0; i < p.Length; i += 4) {
                p[i] = 255;
                p[i + 1] = 168;
                p[i + 2] = 88;
                p[i + 3] = (byte)(p[i + 3] * .39);
            }
            return Raster.From(p, mask.PixelWidth, mask.PixelHeight);
        }
        internal static BitmapSource FitLayer(BitmapSource mask, Rect b) {
            int w = Math.Max(1, (int)Math.Ceiling(b.Width)), h = Math.Max(1, (int)Math.Ceiling(b.Height));
            return Raster.Draw(w, h, dc => dc.DrawImage(mask, new Rect(-b.X, -b.Y, mask.PixelWidth, mask.PixelHeight)));
        }
        internal static BitmapSource Grayscale(BitmapSource input) {
            var data = Raster.Pixels(input);
            for (int i = 0; i < data.Length; i += 4)
                data[i + 3] = (byte)(data[i + 3] * (data[i] + data[i + 1] * 2 + data[i + 2]) / (4 * 255));
            return Bake(input.PixelWidth, input.PixelHeight, data);
        }
    }
}
