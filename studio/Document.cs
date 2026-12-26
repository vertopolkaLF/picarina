using System;
using System.Collections.Generic;
using System.Linq;
using System.Web.Script.Serialization;
using System.Windows;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    enum Tool {
        Select, Rectangle, Ellipse, Line, Arrow, Pen, Text, Balloon, Step, Image,
        Clone, Emoji, Cursor, Highlight, Erase, Blur, Pixelate, Magnify, Spotlight,
        Redact, Measure, Crop, Cut, Pick, Pan
    }

    // Marks retain their source coordinates and assets. Neither selection handles
    // nor the preview background are part of a layer.
    sealed class Mark {
        public Tool Kind;
        public double X, Y, EndX, EndY;
        public double Width = 4, Size = 22, Opacity = 1, Radius = 6, Bend, Zoom = 2;
        public int Number, Rotation;
        public bool Filled, DoubleArrow, Bold = true, Italic, Underline, Sketch, TextOnly;
        public string Color = "#FF535F", Fill = "#172239", Text = "", Font = "Segoe UI";
        public double SourceX, SourceY;
        public List<double> Points = new List<double>();
        public LayerStyle Style = new LayerStyle();
        [ScriptIgnore] public BitmapSource Asset;
        [ScriptIgnore] public BitmapSource Mask;
        [ScriptIgnore] public Rect Bounds => new Rect(new Point(X, Y), new Point(EndX, EndY));
        [ScriptIgnore] public bool IsText => Kind == Tool.Text || Kind == Tool.Balloon || Kind == Tool.Emoji;
        [ScriptIgnore] public bool IsPath => Kind == Tool.Line || Kind == Tool.Arrow || Kind == Tool.Measure;
        [ScriptIgnore]
        public bool Filter => Kind == Tool.Erase || Kind == Tool.Blur || Kind == Tool.Pixelate ||
                                             Kind == Tool.Clone || Kind == Tool.Magnify;
        public Mark Clone() {
            var mark = (Mark)MemberwiseClone();
            mark.Points = new List<double>(Points);
            mark.Style = Style.Clone();
            return mark;
        }
        public void Set(Point from, Point to) { X = from.X; Y = from.Y; EndX = to.X; EndY = to.Y; }
        public void AddPoint(Point p) {
            if (Points.Count == 0)
                Set(p, p);
            if (Points.Count > 0 && Math.Abs(Points[Points.Count - 2] - p.X) + Math.Abs(Points.Last() - p.Y) < .35)
                return;
            Points.Add(p.X);
            Points.Add(p.Y);
            X = Math.Min(X, p.X);
            EndX = Math.Max(EndX, p.X);
            Y = Math.Min(Y, p.Y);
            EndY = Math.Max(EndY, p.Y);
        }
        public void Move(double dx, double dy) {
            X += dx;
            EndX += dx;
            Y += dy;
            EndY += dy;
            for (int i = 0; i < Points.Count; i += 2) { Points[i] += dx; Points[i + 1] += dy; }
        }
        public void Place(Rect target) {
            var b = Bounds;
            for (int i = 0; i < Points.Count; i += 2) {
                Points[i] = target.X + (Points[i] - b.X) * target.Width / Math.Max(.001, b.Width);
                Points[i + 1] = target.Y + (Points[i + 1] - b.Y) * target.Height / Math.Max(.001, b.Height);
            }
            bool right = EndX >= X, down = EndY >= Y;
            X = right ? target.Left : target.Right;
            EndX = right ? target.Right : target.Left;
            Y = down ? target.Top : target.Bottom;
            EndY = down ? target.Bottom : target.Top;
        }
        public void Rotate(int w, int h, bool cw) {
            Point Turn(double x, double y) => cw ? new Point(h - y, x) : new Point(y, w - x);
            Set(Turn(X, Y), Turn(EndX, EndY));
            for (int i = 0; i < Points.Count; i += 2) {
                var p = Turn(Points[i], Points[i + 1]);
                Points[i] = p.X;
                Points[i + 1] = p.Y;
            }
            var src = Turn(SourceX, SourceY);
            SourceX = src.X;
            SourceY = src.Y;
            if (Mask != null)
                Mask = Raster.Rotate(Mask, cw ? 90 : -90);
            Rotation = (Rotation + (cw ? 90 : 270)) % 360;
        }
        public void Scale(double sx, double sy) {
            var b = Bounds;
            Place(new Rect(b.X * sx, b.Y * sy, b.Width * sx, b.Height * sy));
            SourceX *= sx;
            SourceY *= sy;
            double ratio = Math.Sqrt(sx * sy);
            Width *= ratio;
            Radius *= ratio;
            Size *= ratio;
            Bend *= ratio;
        }
        public bool Hit(Point p, double tolerance) {
            var r = Bounds;
            r.Inflate(tolerance + Width / 2, tolerance + Width / 2);
            if (Kind == Tool.Pen) {
                if (!r.Contains(p))
                    return false;
                for (int i = 0; i < Points.Count; i += 2) {
                    int prev = Math.Max(0, i - 2);
                    if (SegmentDistance(new Point(Points[prev], Points[prev + 1]), new Point(Points[i], Points[i + 1]), p)
                        <= tolerance + Width / 2)
                        return true;
                }
                return false;
            }
            if (IsPath && Bend == 0)
                return SegmentDistance(new Point(X, Y), new Point(EndX, EndY), p) <= tolerance + Width;
            if (IsPath) {
                var a = new Point(X, Y);
                var b = new Point(EndX, EndY);
                var c = ControlPoint();
                var last = a;
                for (int i = 1; i <= 24; ++i) {
                    double t = i / 24.0;
                    var next = a + (c - a) * (2 * t * (1 - t)) + (b - a) * (t * t);
                    if (SegmentDistance(last, next, p) <= tolerance + Width)
                        return true;
                    last = next;
                }
                return false;
            }
            return r.Contains(p);
        }
        public Point ControlPoint() {
            var d = new Vector(EndX - X, EndY - Y);
            if (d.Length > 0)
                d.Normalize();
            return new Point((X + EndX) / 2 - d.Y * Bend, (Y + EndY) / 2 + d.X * Bend);
        }
        static double SegmentDistance(Point a, Point b, Point p) {
            var d = b - a;
            double t = d.LengthSquared > 0 ? Vector.Multiply(p - a, d) / d.LengthSquared : 0;
            return (a + d * UI.Clamp(t, 0, 1) - p).Length;
        }
    }

    sealed class Backdrop {
        public int Mode, Padding = 60, Radius = 16, Shadow = 22, Margin, Angle = 35, Ratio;
        public string Start = "#7FADFF", End = "#6253C3";
        [ScriptIgnore] public BitmapSource Image;
        internal Backdrop Clone() => (Backdrop)MemberwiseClone();
    }

    sealed class Document {
        internal BitmapSource Source;
        internal List<Mark> Marks = new List<Mark>();
        internal Backdrop Background = new Backdrop();
        internal int W => Source.PixelWidth;
        internal int H => Source.PixelHeight;
        internal Rect Bounds => new Rect(0, 0, W, H);
        internal int NextNumber => Marks.Where(m => m.Kind == Tool.Step).Select(m => m.Number).DefaultIfEmpty(0).Max() + 1;
        internal Document(BitmapSource source) { Source = source; }
        internal Document Clone() => new Document(Source) {
            Background = Background.Clone(),
            Marks = Marks.Select(m => m.Clone()).ToList()
        };
        internal int Hit(Point p, double tolerance) => Marks.FindLastIndex(m =>
            !m.Style.Hidden && !m.Style.Locked && !m.Style.Adjustment && m.Hit(p, tolerance));
        internal Int32Rect Region(Rect r) {
            r.Intersect(Bounds);
            if (r.IsEmpty || r.Width < 1 || r.Height < 1)
                throw new ArgumentException("Select an area on the image.");
            int x = (int)Math.Floor(r.Left), y = (int)Math.Floor(r.Top);
            return new Int32Rect(x, y, (int)Math.Ceiling(r.Right) - x, (int)Math.Ceiling(r.Bottom) - y);
        }
        internal void Rotate(bool clockwise) {
            var image = Raster.Rotate(Source, clockwise ? 90 : -90);
            foreach (var m in Marks)
                m.Rotate(W, H, clockwise);
            Source = image;
        }
        internal void Resize(int w, int h) {
            var image = Raster.Scale(Source, w, h);
            foreach (var m in Marks)
                m.Scale((double)w / W, (double)h / H);
            Source = image;
        }
        internal void Extend(int left, int top, int right, int bottom) {
            if (new[] { left, top, right, bottom }.Any(n => n < 0 || n > 6000))
                throw new ArgumentException("Canvas extension must be between 0 and 6,000 pixels per side.");
            Source = Raster.Draw(W + left + right, H + top + bottom, dc => dc.DrawImage(Source, new Rect(left, top, W, H)));
            foreach (var m in Marks) {
                m.Move(left, top);
                m.SourceX += left;
                m.SourceY += top;
            }
        }
        internal void Crop(Rect r) {
            var area = Region(r);
            Source = Raster.Crop(Source, area);
            foreach (var m in Marks) {
                m.Move(-area.X, -area.Y);
                m.SourceX -= area.X;
                m.SourceY -= area.Y;
            }
            Marks.RemoveAll(m => !m.Bounds.IntersectsWith(Bounds) && !m.IsPath);
        }
        internal void Cut(Rect r, bool vertical) {
            var area = Region(r);
            // The split can cross any object, including a curved arrow or a blur.
            // Bake the current composition once, retaining the editable undo state.
            var merged = Render(false);
            int w = W, h = H, width = w - (vertical ? area.Width : 0), height = h - (vertical ? 0 : area.Height);
            var input = Raster.Pixels(merged);
            var target = new byte[Raster.Size(width, height)];
            for (int y = 0; y < height; ++y) {
                int row = !vertical && y >= area.Y ? y + area.Height : y;
                int first = vertical ? area.X : width;
                Buffer.BlockCopy(input, row * w * 4, target, y * width * 4, first * 4);
                if (first < width)
                    Buffer.BlockCopy(input, (row * w + first + area.Width) * 4,
                    target, (y * width + first) * 4, (width - first) * 4);
            }
            Source = Raster.From(target, width, height);
            Marks.Clear();
        }
        internal BitmapSource Render(bool backdrop = true) => Renderer.Render(this, backdrop);
        internal void Flatten() {
            Source = Render(false);
            Marks.Clear();
        }
    }

    // Snapshots share frozen image assets and deep-copy only editable geometry.
    sealed class Timeline {
        readonly List<Document> undo = new List<Document>(), redo = new List<Document>();
        internal Document Current { get; private set; }
        internal bool CanUndo => undo.Count > 0;
        internal bool CanRedo => redo.Count > 0;
        internal Timeline(Document doc) { Current = doc; }
        static void Push(List<Document> list, Document doc) {
            list.Add(doc);
            if (list.Count > 64)
                list.RemoveAt(0);
            var images = new HashSet<BitmapSource>();
            long bytes = 0;
            for (int i = list.Count - 1; i >= 0; --i) {
                var item = list[i];
                foreach (var b in item.Marks.SelectMany(m => new[] { m.Asset, m.Mask }).Concat(new[] { item.Source, item.Background.Image }))
                    if (b != null && images.Add(b))
                        bytes += (long)b.PixelWidth * b.PixelHeight * 4;
                if (bytes > 384L * 1024 * 1024 && i != list.Count - 1) { list.RemoveRange(0, i + 1); break; }
            }
        }
        internal void Commit(Document next) { Push(undo, Current); Current = next; redo.Clear(); }
        internal void Edit(Action<Document> change) {
            var next = Current.Clone();
            change(next);
            Commit(next);
        }
        internal bool Step(bool forward) {
            var from = forward ? redo : undo;
            if (from.Count == 0)
                return false;
            Push(forward ? undo : redo, Current);
            Current = from.Last();
            from.RemoveAt(from.Count - 1);
            return true;
        }
    }
}
