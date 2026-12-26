using System;
using System.Collections.Generic;
using System.Linq;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    static class Filters {
        internal static readonly string[] Names = {
            "Original", "Grayscale", "Invert", "Sepia", "Brightness", "Contrast", "Saturation",
            "Gamma", "Threshold", "Sharpen", "Blur", "Pixelate", "Vignette", "Warmth", "Noise",
            "Posterize", "Edge detection", "Emboss", "Opacity", "Remove edge color",
            "Exposure", "Vibrance", "Hue", "Shadows", "Highlights",
            "Solarize", "Duotone", "Trim borders"
        };
        static byte Byte(double v) => (byte)(v <= 0 ? 0 : v >= 255 ? 255 : v + .5);
        internal static Color Pixel(byte[] data, int offset) =>
            Color.FromArgb(data[offset + 3], data[offset + 2], data[offset + 1], data[offset]);
        internal static Color Sample(BitmapSource src, int x, int y) {
            var pixel = new byte[4];
            var converted = src.Format == PixelFormats.Bgra32 ? src : new FormatConvertedBitmap(src, PixelFormats.Bgra32, null, 0);
            converted.CopyPixels(new Int32Rect(UI.Clamp(x, 0, src.PixelWidth - 1), UI.Clamp(y, 0, src.PixelHeight - 1), 1, 1), pixel, 4, 0);
            return Pixel(pixel, 0);
        }
        internal static Color Average(byte[] data) {
            long b = 0, g = 0, r = 0, a = 0;
            for (int i = 0; i < data.Length; i += 4) { b += data[i]; g += data[i + 1]; r += data[i + 2]; a += data[i + 3]; }
            int n = data.Length / 4;
            return Color.FromArgb((byte)(a / n), (byte)(r / n), (byte)(g / n), (byte)(b / n));
        }
        internal static Color TextColor(BitmapSource image) {
            var pixels = Raster.Pixels(image);
            var mean = Average(pixels);
            double avg = Luminance(mean), best = -1;
            Color color = mean;
            for (int i = 0; i < pixels.Length; i += 4) {
                var c = Pixel(pixels, i);
                double difference = Math.Abs(Luminance(c) - avg) * c.A;
                if (difference > best) { best = difference; color = c; }
            }
            return color;
        }
        internal static double Luminance(Color c) {
            double Linear(double s) { s /= 255; return s <= .04045 ? s / 12.92 : Math.Pow((s + .055) / 1.055, 2.4); }
            return .2126 * Linear(c.R) + .7152 * Linear(c.G) + .0722 * Linear(c.B);
        }
        internal static double Contrast(Color a, Color b) {
            double x = Luminance(a), y = Luminance(b);
            return (Math.Max(x, y) + .05) / (Math.Min(x, y) + .05);
        }
        // Sliding, separable box filters keep work linear in the pixel count.
        static void Pass(byte[] src, byte[] dst, int width, int height, int radius, bool columns) {
            int lines = columns ? width : height, n = columns ? height : width, step = columns ? 4 * width : 4;
            for (int line = 0; line < lines; ++line) {
                int start = columns ? 4 * line : 4 * line * width;
                int left = 0, right = 0, b = 0, g = 0, r = 0, a = 0;
                for (int x = 0; x < n; ++x) {
                    while (right < n && right <= x + radius) {
                        int j = start + step * right++;
                        b += src[j];
                        g += src[j + 1];
                        r += src[j + 2];
                        a += src[j + 3];
                    }
                    if (left < x - radius) {
                        int j = start + step * left++;
                        b -= src[j];
                        g -= src[j + 1];
                        r -= src[j + 2];
                        a -= src[j + 3];
                    }
                    int i = start + step * x, len = right - left;
                    dst[i] = (byte)(b / len);
                    dst[i + 1] = (byte)(g / len);
                    dst[i + 2] = (byte)(r / len);
                    dst[i + 3] = (byte)(a / len);
                }
            }
        }
        static void Blur(byte[] p, int w, int h, int radius) {
            var scratch = new byte[p.Length];
            for (int pass = 0; pass < 2; ++pass) {
                Pass(p, scratch, w, h, radius, false);
                Pass(scratch, p, w, h, radius, true);
            }
        }
        static void Mosaic(byte[] p, int w, int h, int side) {
            for (int y = 0; y < h; y += side)
                for (int x = 0; x < w; x += side) {
                    int endX = Math.Min(w, x + side), endY = Math.Min(h, y + side);
                    int b = 0, g = 0, r = 0, a = 0, n = (endX - x) * (endY - y);
                    for (int v = y; v < endY; ++v)
                        for (int u = x; u < endX; ++u) {
                            int i = (v * w + u) * 4;
                            b += p[i];
                            g += p[i + 1];
                            r += p[i + 2];
                            a += p[i + 3];
                        }
                    for (int v = y; v < endY; ++v)
                        for (int u = x; u < endX; ++u) {
                            int i = (v * w + u) * 4;
                            p[i] = (byte)(b / n);
                            p[i + 1] = (byte)(g / n);
                            p[i + 2] = (byte)(r / n);
                            p[i + 3] = (byte)(a / n);
                        }
                }
        }
        static int Distance(byte[] pixels, int p, int q) => Math.Max(Math.Abs(pixels[p] - pixels[q]),
            Math.Max(Math.Abs(pixels[p + 1] - pixels[q + 1]), Math.Abs(pixels[p + 2] - pixels[q + 2])));
        // Flood only connected edge pixels. Interior white details of a logo stay opaque.
        static void ClearEdge(byte[] p, int w, int h, int threshold) {
            var visited = new bool[w * h];
            var queue = new Queue<int>();
            int[] corners = { 0, 4 * (w - 1), 4 * w * (h - 1), 4 * (w * h - 1) };
            void Push(int i) {
                if (visited[i])
                    return;
                visited[i] = true;
                foreach (int c in corners)
                    if (Distance(p, i * 4, c) <= threshold) {
                        p[i * 4 + 3] = 0;
                        queue.Enqueue(i);
                        return;
                    }
            }
            for (int x = 0; x < w; ++x) { Push(x); Push((h - 1) * w + x); }
            for (int y = 0; y < h; ++y) { Push(y * w); Push(y * w + w - 1); }
            while (queue.Count != 0) {
                int pos = queue.Dequeue();
                if (pos % w != 0)
                    Push(pos - 1);
                if (pos % w != w - 1)
                    Push(pos + 1);
                if (pos >= w)
                    Push(pos - w);
                if (pos < w * (h - 1))
                    Push(pos + w);
            }
            for (int i = 0; i < p.Length; i += 4)
                if (p[i + 3] == 0)
                    p[i] = p[i + 1] = p[i + 2] = 0;
        }

        internal static Int32Rect Content(BitmapSource source, int tolerance) {
            int w = source.PixelWidth, h = source.PixelHeight;
            var p = Raster.Pixels(source);
            int l = w, r = -1, top = h, bottom = -1;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    int i = 4 * (y * w + x);
                    if (Math.Abs(p[i + 3] - p[3]) <= tolerance && Distance(p, i, 0) <= tolerance)
                        continue;
                    l = Math.Min(l, x);
                    r = Math.Max(r, x);
                    top = Math.Min(top, y);
                    bottom = Math.Max(bottom, y);
                }
            return l <= r ? new Int32Rect(l, top, r - l + 1, bottom - top + 1) : new Int32Rect(0, 0, w, h);
        }
        internal static Rect Span(BitmapSource image, Point position, int tolerance) {
            int w = image.PixelWidth, h = image.PixelHeight, x = UI.Clamp((int)position.X, 0, w - 1), y = UI.Clamp((int)position.Y, 0, h - 1);
            var row = new byte[w * 4];
            var col = new byte[h * 4];
            image.CopyPixels(new Int32Rect(0, y, w, 1), row, w * 4, 0);
            image.CopyPixels(new Int32Rect(x, 0, 1, h), col, 4, 0);
            int l = x, r = x, t = y, b = y;
            while (l > 0 && Distance(row, 4 * x, 4 * (l - 1)) <= tolerance)
                --l;
            while (r + 1 < w && Distance(row, 4 * x, 4 * (r + 1)) <= tolerance)
                ++r;
            while (t > 0 && Distance(col, 4 * y, 4 * (t - 1)) <= tolerance)
                --t;
            while (b + 1 < h && Distance(col, 4 * y, 4 * (b + 1)) <= tolerance)
                ++b;
            return new Rect(l, t, r - l + 1, b - t + 1);
        }
        internal static BitmapSource Apply(BitmapSource src, string name, int amount) {
            int w = src.PixelWidth, h = src.PixelHeight;
            if (name == "Original" || string.IsNullOrEmpty(name))
                return src;
            if (name == "Trim borders")
                return Raster.Crop(src, Content(src, Math.Abs(amount)));
            var p = Raster.Pixels(src);
            amount = UI.Clamp(amount, -100, 100);
            double k = amount / 100.0;
            switch (name) {
                case "Blur":
                    Blur(p, w, h, Math.Max(1, Math.Abs(amount)));
                    break;
                case "Pixelate":
                    Mosaic(p, w, h, Math.Max(2, Math.Abs(amount)));
                    break;
                case "Remove edge color":
                    ClearEdge(p, w, h, Math.Abs(amount));
                    break;
                case "Sharpen":
                case "Edge detection":
                case "Emboss": {
                        var input = (byte[])p.Clone();
                        for (int y = 1; y < h - 1; ++y)
                            for (int x = 1; x < w - 1; ++x)
                                for (int c = 0; c < 3; ++c) {
                                    int i = (y * w + x) * 4 + c, stride = w * 4;
                                    int edge = 4 * input[i] - input[i - 4] - input[i + 4] - input[i - stride] - input[i + stride];
                                    p[i] = name == "Emboss" ? Byte(128 + input[i + stride + 4] - input[i - stride - 4]) :
                                         name == "Sharpen" ? Byte(input[i] + edge * k) : Byte(Math.Abs(edge));
                                }
                        break;
                    }
                default: {
                        var random = new Random(149);
                        var gamma = Enumerable.Range(0, 256).Select(v => Byte(255 * Math.Pow(v / 255.0, Math.Pow(2, -k)))).ToArray();
                        double factor = (1 + k) / (1.01 - k);
                        double exposure = Math.Pow(2, k * 3), cos = Math.Cos(Math.PI * k), sin = Math.Sin(Math.PI * k);
                        for (int i = 0; i < p.Length; i += 4) {
                            double b = p[i], g = p[i + 1], r = p[i + 2], l = .299 * r + .587 * g + .114 * b;
                            switch (name) {
                                case "Grayscale":
                                    b = g = r = l;
                                    break;
                                case "Invert":
                                    b = 255 - b;
                                    g = 255 - g;
                                    r = 255 - r;
                                    break;
                                case "Sepia":
                                    (r, g, b) = (.393 * r + .769 * g + .189 * b, .349 * r + .686 * g + .168 * b, .272 * r + .534 * g + .131 * b);
                                    break;
                                case "Brightness":
                                    b += 255 * k;
                                    g += 255 * k;
                                    r += 255 * k;
                                    break;
                                case "Contrast":
                                    b = (b - 128) * factor + 128;
                                    g = (g - 128) * factor + 128;
                                    r = (r - 128) * factor + 128;
                                    break;
                                case "Saturation":
                                    b += (b - l) * k;
                                    g += (g - l) * k;
                                    r += (r - l) * k;
                                    break;
                                case "Gamma":
                                    b = gamma[(int)b];
                                    g = gamma[(int)g];
                                    r = gamma[(int)r];
                                    break;
                                case "Threshold":
                                    b = g = r = l >= 255 * Math.Abs(k) ? 255 : 0;
                                    break;
                                case "Warmth":
                                    r += 100 * k;
                                    b -= 100 * k;
                                    break;
                                case "Exposure":
                                    r *= exposure;
                                    g *= exposure;
                                    b *= exposure;
                                    break;
                                case "Vibrance": {
                                        double sat = k * (1 - (Math.Max(r, Math.Max(g, b)) - Math.Min(r, Math.Min(g, b))) / 255);
                                        r += (r - l) * sat;
                                        g += (g - l) * sat;
                                        b += (b - l) * sat;
                                        break;
                                    }
                                case "Hue": {
                                        double u = (b - l) * .565, chroma = (r - l) * .713;
                                        double a = u * cos - chroma * sin, d = u * sin + chroma * cos;
                                        r = l + 1.403 * d;
                                        g = l - .344 * a - .714 * d;
                                        b = l + 1.77 * a;
                                        break;
                                    }
                                case "Shadows":
                                case "Highlights": {
                                        double q = name == "Shadows" ? 1 - l / 255 : l / 255;
                                        q *= q * k * 127;
                                        r += q;
                                        g += q;
                                        b += q;
                                        break;
                                    }
                                case "Solarize": {
                                        double threshold = 255 * Math.Abs(k);
                                        if (r > threshold)
                                            r = 255 - r;
                                        if (g > threshold)
                                            g = 255 - g;
                                        if (b > threshold)
                                            b = 255 - b;
                                        break;
                                    }
                                case "Duotone":
                                    r = 25 + l * .49;
                                    g = 24 + l * .70;
                                    b = 55 + l * .76;
                                    break;
                                case "Noise":
                                    double delta = (random.NextDouble() - .5) * amount;
                                    b += delta;
                                    g += delta;
                                    r += delta;
                                    break;
                                case "Posterize":
                                    int step = 256 / UI.Clamp(Math.Abs(amount), 2, 64);
                                    b = Math.Round(b / step) * step;
                                    g = Math.Round(g / step) * step;
                                    r = Math.Round(r / step) * step;
                                    break;
                                case "Opacity":
                                    p[i + 3] = Byte(p[i + 3] * Math.Abs(k));
                                    break;
                                case "Vignette":
                                    double x = ((i / 4) % w + .5) / w - .5, y = ((i / 4) / w + .5) / h - .5;
                                    double v = 1 - 2 * k * (x * x + y * y);
                                    b *= v;
                                    g *= v;
                                    r *= v;
                                    break;
                                default:
                                    throw new ArgumentException("Unknown image effect.");
                            }
                            p[i] = Byte(b);
                            p[i + 1] = Byte(g);
                            p[i + 2] = Byte(r);
                        }
                        break;
                    }
            }
            return Raster.From(p, w, h);
        }

        static List<Rect> TextBoxes(BitmapSource area) {
            var boxes = new List<Rect>();
            Recognition.Text(area, false, boxes);
            if (boxes.Count == 0)
                throw new InvalidOperationException("No text found in that area. Use solid redaction to cover it.");
            return boxes;
        }
        internal static BitmapSource Obscure(BitmapSource input, string effect, int amount, bool textOnly) {
            if (!textOnly)
                return Apply(input, effect, amount);
            var boxes = TextBoxes(input);
            var filtered = Raster.Pixels(Apply(input, effect, amount));
            var pixels = Raster.Pixels(input);
            int w = input.PixelWidth, h = input.PixelHeight;
            foreach (var box in boxes) {
                int l = UI.Clamp((int)box.Left - 1, 0, w - 1), t = UI.Clamp((int)box.Top - 1, 0, h - 1);
                int r = UI.Clamp((int)Math.Ceiling(box.Right) + 1, l + 1, w), b = UI.Clamp((int)Math.Ceiling(box.Bottom) + 1, t + 1, h);
                for (int y = t; y < b; ++y) {
                    int offset = 4 * (y * w + l);
                    Buffer.BlockCopy(filtered, offset, pixels, offset, 4 * (r - l));
                }
            }
            return Raster.From(pixels, w, h);
        }

        // Estimate each row from the outside edges. Prefer the less variable
        // direction on striped backgrounds. Text mode touches only OCR boxes.
        internal static BitmapSource Erase(BitmapSource source, Int32Rect area, bool textOnly) {
            var src = Raster.Pixels(source);
            int w = source.PixelWidth, h = source.PixelHeight;
            var crop = Raster.Crop(source, area);
            var result = Raster.Pixels(crop);
            var boxes = textOnly ? TextBoxes(crop) : new List<Rect> { new Rect(0, 0, area.Width, area.Height) };
            foreach (var box in boxes) {
                int l = UI.Clamp((int)box.Left - 1, 0, area.Width - 1), t = UI.Clamp((int)box.Top - 1, 0, area.Height - 1);
                int r = UI.Clamp((int)Math.Ceiling(box.Right) + 1, l + 1, area.Width), b = UI.Clamp((int)Math.Ceiling(box.Bottom) + 1, t + 1, area.Height);
                int px1 = Math.Max(0, area.X + l - 1), px2 = Math.Min(w - 1, area.X + r);
                int py1 = Math.Max(0, area.Y + t - 1), py2 = Math.Min(h - 1, area.Y + b);
                for (int y = t; y < b; ++y)
                    for (int x = l; x < r; ++x) {
                        int first = ((area.Y + y) * w + px1) * 4, second = ((area.Y + y) * w + px2) * 4;
                        int top = (py1 * w + area.X + x) * 4, bottom = (py2 * w + area.X + x) * 4;
                        double q = (x - l + 1.0) / (r - l + 1);
                        if (Distance(src, top, bottom) < Distance(src, first, second)) {
                            first = top;
                            second = bottom;
                            q = (y - t + 1.0) / (b - t + 1);
                        }
                        int i = (y * area.Width + x) * 4;
                        for (int c = 0; c < 4; ++c)
                            result[i + c] = Byte(src[first + c] * (1 - q) + src[second + c] * q);
                    }
            }
            return Raster.From(result, area.Width, area.Height);
        }
    }
}
