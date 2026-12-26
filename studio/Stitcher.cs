using System;
using System.IO;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    enum Stitch { Appended, Still, Mismatch, Limit }

    // Normalize upward scroll by reversing the row order on input and output.
    // Keep only the previous viewport and the assembled rows, never all frames.
    sealed class Stitcher : IDisposable {
        readonly int w, h, limit;
        readonly bool reverse;
        readonly MemoryStream rows = new MemoryStream();
        byte[] previous;
        internal int Height => (int)(rows.Length / (4 * w));
        internal int Frames { get; private set; } = 1;
        internal Stitcher(byte[] initial, int width, int height, int maxHeight, bool upwards = false) {
            if (initial.Length != Raster.Size(width, height))
                throw new ArgumentException("Invalid first frame.");
            w = width;
            h = height;
            reverse = upwards;
            limit = Math.Min(65535, Math.Min(maxHeight, Raster.MaxPixels / w));
            if (limit < h || w < 12 || h < 24)
                throw new ArgumentException("Select a larger scrolling viewport within the configured height limit.");
            previous = Orient(initial, h);
            rows.Write(previous, 0, previous.Length);
        }
        byte[] Orient(byte[] data, int n) {
            if (!reverse)
                return data;
            byte[] output = new byte[data.Length];
            for (int y = 0; y < n; ++y)
                Buffer.BlockCopy(data, y * 4 * w, output, (n - 1 - y) * 4 * w, 4 * w);
            return output;
        }
        static int Difference(byte[] a, int i, byte[] b, int j) =>
            Math.Abs(a[i] - b[j]) + Math.Abs(a[i + 1] - b[j + 1]) + Math.Abs(a[i + 2] - b[j + 2]);

        // Only pixels that differ at zero offset vote for a match. Static
        // sidebars, uniform rows and sticky headers cannot win by themselves.
        internal static (int offset, int footer) Match(byte[] old, byte[] next, int w, int h) {
            if (old.Length != Raster.Size(w, h) || next.Length != old.Length)
                throw new ArgumentException("Mismatched viewports.");
            int dx = Math.Max(1, w / 108), left = w / 32, right = w - w / 32;
            int first = h, last = -1, total = 0, minRow = Math.Max(1, (right - left) / dx / 80);
            var votes = new int[h];
            for (int y = 0; y < h; ++y) {
                for (int x = left; x < right; x += dx) {
                    int i = 4 * (y * w + x);
                    if (Difference(old, i, next, i) > 36)
                        votes[y]++;
                }
                if (votes[y] >= minRow) { first = Math.Min(first, y); last = y; total += votes[y]; }
            }
            if (total < Math.Max(12, h / 32))
                return (0, 0);
            int span = last - first + 1;
            int minOverlap = Math.Max(8, span / 10);
            if (span < minOverlap * 2)
                return (-1, 0);
            int best = -1, bestCount = 0;
            double bestScore = 0;
            int dy = Math.Max(1, span / 128);
            for (int offset = 1; offset <= span - minOverlap; ++offset) {
                int good = 0, bad = 0, distinct = 0;
                for (int y = first; y <= last - offset; y += dy) {
                    if (votes[y] < minRow)
                        continue;
                    int local = 0;
                    for (int x = left; x < right; x += dx) {
                        int i = 4 * (y * w + x);
                        if (Difference(old, i, next, i) <= 36)
                            continue;
                        int d = Difference(old, i + 4 * w * offset, next, i);
                        if (d <= 24) { ++good; ++local; } else
                            ++bad;
                    }
                    if (local > 0)
                        ++distinct;
                    if (bad > 120 && bad > good * 3 && y > first + minOverlap)
                        break;
                }
                if (distinct < Math.Min(5, minOverlap / 2) || good < Math.Max(12, total / (dy * 35)))
                    continue;
                double quality = (double)good / (good + bad);
                // Prefer the longer overlap when repetitive patterns line up equally well.
                double score = quality * Math.Sqrt((double)(span - offset) / span);
                if (quality >= .81 && score > bestScore) { best = offset; bestScore = score; bestCount = good; }
            }
            if (best < 1 || bestCount < 12)
                return (-1, 0);
            return (best, h - 1 - last);
        }
        internal Stitch Append(byte[] next) {
            if (next.Length != previous.Length)
                throw new ArgumentException("The capture size changed.");
            next = Orient(next, h);
            var (delta, footer) = Match(previous, next, w, h);
            if (delta == 0)
                return Stitch.Still;
            if (delta < 0)
                return Stitch.Mismatch;
            int add = Math.Min(delta, limit - Height);
            if (add <= 0)
                return Stitch.Limit;
            int from = h - footer - delta;
            rows.Position = rows.Length - (long)footer * w * 4;
            rows.Write(next, from * w * 4, (add + footer) * w * 4);
            previous = next;
            Frames++;
            return Height >= limit ? Stitch.Limit : Stitch.Appended;
        }
        internal BitmapSource Build() => Raster.From(Orient(rows.ToArray(), Height), w, Height);
        public void Dispose() => rows.Dispose();
    }
}
