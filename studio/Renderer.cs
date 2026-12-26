using System;
using System.Globalization;
using System.Linq;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Effects;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    static class Renderer {
        // Filters sample the composition up to their position in the layer stack,
        // so a redaction also covers a pasted image below it.
        internal static BitmapSource Render(Document doc, bool backdrop = true) {
            if (doc.Marks.Any(m => m.Style.Enabled || m.Mask != null))
                return LayerRenderer.Render(doc, backdrop);
            BitmapSource source = doc.Source;
            int start = 0;
            for (int i = 0; i < doc.Marks.Count; ++i) {
                var mark = doc.Marks[i];
                if (!mark.Filter)
                    continue;
                if (i > start)
                    source = Paint(doc, source, start, i);
                source = Raster.Draw(doc.W, doc.H, dc => {
                    dc.DrawImage(source, doc.Bounds);
                    Filter(dc, doc, source, mark);
                });
                start = i + 1;
            }
            if (start < doc.Marks.Count)
                source = Paint(doc, source, start, doc.Marks.Count);
            if (!backdrop || doc.Background.Mode == 0)
                return source;
            return Frame(source, doc.Background);
        }

        static BitmapSource Paint(Document doc, BitmapSource source, int start, int end) =>
            Raster.Draw(doc.W, doc.H, dc => {
                dc.DrawImage(source, doc.Bounds);
                for (int i = start; i < end; ++i) {
                    var m = doc.Marks[i];
                    if (m.Kind == Tool.Spotlight && i > start && doc.Marks[i - 1].Kind == Tool.Spotlight)
                        continue;
                    if (m.Kind == Tool.Spotlight) {
                        Geometry mask = new RectangleGeometry(doc.Bounds);
                        for (int j = i; j < end && doc.Marks[j].Kind == Tool.Spotlight; ++j) {
                            var spot = doc.Marks[j];
                            mask = new CombinedGeometry(GeometryCombineMode.Exclude, mask,
                                new RectangleGeometry(spot.Bounds, spot.Radius, spot.Radius));
                        }
                        dc.PushOpacity(UI.Clamp(m.Opacity, 0, 1));
                        dc.DrawGeometry(Brushes.Black, null, mask);
                        dc.Pop();
                    } else
                        DrawMark(dc, m, doc.Bounds);
                }
            });

        internal static void Filter(DrawingContext dc, Document doc, BitmapSource source, Mark mark) {
            var rect = Rect.Intersect(mark.Bounds, doc.Bounds);
            if (rect.IsEmpty || rect.Width < 1 || rect.Height < 1)
                return;
            var region = doc.Region(rect);
            int amount = UI.Clamp((int)mark.Width, 2, 100);
            var dst = new Rect(region.X, region.Y, region.Width, region.Height);
            dc.PushOpacity(UI.Clamp(mark.Opacity, 0, 1));
            switch (mark.Kind) {
                case Tool.Pixelate:
                case Tool.Blur:
                    dc.DrawImage(Filters.Obscure(Raster.Crop(source, region),
                        mark.Kind == Tool.Pixelate ? "Pixelate" : "Blur", amount, mark.TextOnly), dst);
                    break;
                case Tool.Erase:
                    dc.DrawImage(Filters.Erase(source, region, mark.TextOnly), dst);
                    break;
                case Tool.Clone:
                case Tool.Magnify:
                    bool lens = mark.Kind == Tool.Magnify;
                    double factor = lens ? UI.Clamp(mark.Zoom, 1, 16) : 1;
                    var b = mark.Bounds;
                    double w = Math.Min(b.Width / factor, doc.W), h = Math.Min(b.Height / factor, doc.H);
                    double cx = lens ? b.Left + b.Width / 2 : mark.SourceX;
                    double cy = lens ? b.Top + b.Height / 2 : mark.SourceY;
                    double x = UI.Clamp(cx - w / 2, 0, doc.W - w), y = UI.Clamp(cy - h / 2, 0, doc.H - h);
                    Geometry clip = lens ? new EllipseGeometry(b) : new RectangleGeometry(b);
                    dc.PushClip(clip);
                    dc.DrawImage(source, new Rect(b.X - x * factor, b.Y - y * factor, doc.W * factor, doc.H * factor));
                    dc.Pop();
                    if (lens)
                        dc.DrawGeometry(null, new Pen(UI.BrushOf(mark.Color), Math.Max(1, mark.Width)), clip);
                    break;
            }
            dc.Pop();
        }

        static Pen Stroke(Brush brush, double width) => new Pen(brush, Math.Max(.1, width)) {
            StartLineCap = PenLineCap.Round,
            EndLineCap = PenLineCap.Round,
            LineJoin = PenLineJoin.Round
        };
        static Geometry Shape(params Point[] points) {
            var g = new StreamGeometry();
            using (var c = g.Open()) {
                c.BeginFigure(points[0], true, true);
                c.PolyLineTo(points.Skip(1).ToList(), true, true);
            }
            g.Freeze();
            return g;
        }
        static void Arrow(DrawingContext dc, Point end, Point from, Brush ink, double width) {
            Vector d = end - from;
            if (d.Length < .001)
                return;
            double length = Math.Min(d.Length * .65, 7 + width * 3.1);
            d.Normalize();
            var cross = new Vector(d.Y, -d.X) * length * .46;
            var back = end - d * length;
            dc.DrawGeometry(ink, null, Shape(end + d * (width * .45), back + cross, back + d * length * .23, back - cross));
        }
        static FormattedText Text(string value, string family, double size, Brush ink, bool bold, bool italic = false, bool underline = false) {
            var typeface = new Typeface(new FontFamily(family), italic ? FontStyles.Italic : FontStyles.Normal,
                bold ? FontWeights.Bold : FontWeights.Normal, FontStretches.Normal);
            var formatted = new FormattedText(value, CultureInfo.CurrentUICulture, FlowDirection.LeftToRight,
                typeface, UI.Clamp(size, 1, 2048), ink, 1);
            if (underline)
                formatted.SetTextDecorations(TextDecorations.Underline);
            return formatted;
        }
        static void Path(DrawingContext dc, Mark m, Pen pen) {
            var start = new Point(m.X, m.Y);
            var end = new Point(m.EndX, m.EndY);
            var mid = m.ControlPoint();
            var line = new StreamGeometry();
            using (var c = line.Open()) {
                c.BeginFigure(start, false, false);
                c.QuadraticBezierTo(mid, end, true, true);
            }
            dc.DrawGeometry(null, pen, line);
            if (m.Kind == Tool.Arrow) {
                Arrow(dc, end, mid, pen.Brush, m.Width);
                if (m.DoubleArrow)
                    Arrow(dc, start, mid, pen.Brush, m.Width);
            }
            if (m.Kind != Tool.Measure)
                return;
            var direction = end - start;
            double length = direction.Length;
            if (length == 0)
                return;
            direction.Normalize();
            var normal = new Vector(-direction.Y, direction.X) * (6 + m.Width);
            dc.DrawLine(pen, start - normal, start + normal);
            dc.DrawLine(pen, end - normal, end + normal);
            var label = Text($"{length:0.##} px", "Segoe UI", Math.Max(11, m.Size * .7), Brushes.White, true);
            var center = start + (end - start) / 2;
            var box = new Rect(center.X - label.Width / 2 - 6, center.Y - label.Height / 2 - 3, label.Width + 12, label.Height + 6);
            dc.DrawRoundedRectangle(UI.BrushOf("#15181F"), null, box, 5, 5);
            dc.DrawText(label, new Point(box.X + 6, box.Y + 3));
        }

        static void Sketch(DrawingContext dc, Rect r, Pen pen, bool oval, int seed) {
            var geo = new StreamGeometry();
            var random = new Random(seed);
            using (var c = geo.Open()) {
                for (int i = 0; i <= 48; ++i) {
                    double t = 2 * Math.PI * i / 48, dx = Math.Cos(t), dy = Math.Sin(t);
                    if (!oval) {
                        double max = Math.Max(Math.Abs(dx), Math.Abs(dy));
                        dx /= max;
                        dy /= max;
                    }
                    double jitter = Math.Min(3, Math.Min(r.Width, r.Height) / 12);
                    var p = new Point(r.X + r.Width * (1 + dx) / 2 + jitter * (random.NextDouble() - .5),
                                    r.Y + r.Height * (1 + dy) / 2 + jitter * (random.NextDouble() - .5));
                    if (i == 0)
                        c.BeginFigure(p, false, true);
                    else
                        c.LineTo(p, true, true);
                }
            }
            dc.DrawGeometry(null, pen, geo);
        }

        internal static void DrawMark(DrawingContext dc, Mark m, Rect canvas) {
            Rect b = m.Bounds;
            var ink = UI.BrushOf(m.Color);
            var pen = Stroke(ink, m.Width);
            var fill = m.Filled ? UI.BrushOf(m.Fill) : null;
            Point center = new Point(b.Left + b.Width / 2, b.Top + b.Height / 2);
            dc.PushOpacity(m.Kind == Tool.Redact ? 1 : UI.Clamp(m.Opacity, 0, 1));
            bool turn = m.Rotation != 0 && (m.IsText || m.Kind == Tool.Image || m.Kind == Tool.Cursor);
            if (turn) {
                dc.PushTransform(new RotateTransform(m.Rotation, center.X, center.Y));
                if (m.Rotation % 180 != 0)
                    b = new Rect(center.X - b.Height / 2, center.Y - b.Width / 2, b.Height, b.Width);
            }
            switch (m.Kind) {
                case Tool.Rectangle:
                case Tool.Ellipse:
                    if (m.Kind == Tool.Rectangle)
                        dc.DrawRoundedRectangle(fill, m.Sketch ? null : pen, b, m.Radius, m.Radius);
                    else
                        dc.DrawEllipse(fill, m.Sketch ? null : pen, center, b.Width / 2, b.Height / 2);
                    if (m.Sketch)
                        Sketch(dc, b, pen, m.Kind == Tool.Ellipse, m.Number);
                    break;
                case Tool.Line:
                case Tool.Arrow:
                case Tool.Measure:
                    Path(dc, m, pen);
                    if (m.Sketch) {
                        var second = m.Clone();
                        second.Bend += 3;
                        second.Move(1.2, 1.2);
                        Path(dc, second, Stroke(ink, m.Width * .45));
                    }
                    break;
                case Tool.Pen: {
                        if (m.Points.Count == 2)
                            dc.DrawEllipse(ink, null, new Point(m.X, m.Y), m.Width / 2, m.Width / 2);
                        if (m.Points.Count < 4)
                            break;
                        var g = new StreamGeometry();
                        using (var stream = g.Open()) {
                            stream.BeginFigure(new Point(m.Points[0], m.Points[1]), false, false);
                            for (int i = 2; i < m.Points.Count; i += 2) {
                                var p = new Point(m.Points[i], m.Points[i + 1]);
                                if (i + 2 < m.Points.Count) {
                                    var q = new Point(m.Points[i + 2], m.Points[i + 3]);
                                    stream.QuadraticBezierTo(p, p + (q - p) / 2, true, true);
                                } else
                                    stream.LineTo(p, true, true);
                            }
                        }
                        dc.DrawGeometry(null, pen, g);
                        break;
                    }
                case Tool.Text:
                case Tool.Balloon:
                case Tool.Emoji: {
                        bool speech = m.Kind == Tool.Balloon;
                        var label = Text(m.Text, m.Kind == Tool.Emoji ? "Segoe UI Emoji" : m.Font, m.Size,
                                       speech ? Brushes.White : ink, m.Bold, m.Italic, m.Underline);
                        double pad = speech ? 10 : 3;
                        label.MaxTextWidth = UI.Clamp(b.Width - pad * 2, 1, 100000);
                        if (speech) {
                            var bg = UI.BrushOf(m.Fill);
                            dc.DrawRoundedRectangle(bg, pen, b, m.Radius, m.Radius);
                            var tail = Shape(new Point(b.X + b.Width * .2, b.Bottom - 1), new Point(b.X + b.Width * .12, b.Bottom + m.Size),
                                           new Point(b.X + b.Width * .4, b.Bottom - 1));
                            dc.DrawGeometry(bg, pen, tail);
                            dc.DrawRectangle(bg, null, new Rect(b.X + b.Width * .2, b.Bottom - m.Width - 1, b.Width * .2, m.Width + 2));
                        } else if (fill != null)
                            dc.DrawRoundedRectangle(fill, null, b, m.Radius, m.Radius);
                        dc.PushClip(new RectangleGeometry(b));
                        dc.DrawText(label, new Point(b.X + pad, b.Y + Math.Max(pad, (b.Height - label.Height) / 2)));
                        dc.Pop();
                        break;
                    }
                case Tool.Step: {
                        dc.DrawEllipse(ink, Stroke(Brushes.White, Math.Max(1, m.Width / 2)), center, b.Width / 2, b.Height / 2);
                        var num = Text(m.Number.ToString(), "Segoe UI", Math.Min(b.Height * .58, b.Width * (m.Number > 99 ? .38 : .54)),
                            Filters.Luminance(ink.Color) > .5 ? Brushes.Black : Brushes.White, true);
                        dc.DrawText(num, new Point(center.X - num.Width / 2, center.Y - num.Height / 2));
                        break;
                    }
                case Tool.Image:
                    if (m.Asset != null)
                        dc.DrawImage(m.Asset, b);
                    break;
                case Tool.Cursor: {
                        Point At(double x, double y) => new Point(b.Left + x * b.Width, b.Top + y * b.Height);
                        dc.DrawGeometry(ink, Stroke(Brushes.White, Math.Max(1, b.Width * .055)), Shape(
                            At(0, 0), At(.05, .85), At(.36, .65), At(.59, 1), At(.8, .93), At(.58, .56), At(1, .54)));
                        break;
                    }
                case Tool.Highlight:
                    dc.DrawRoundedRectangle(ink, null, b, m.Radius, m.Radius);
                    break;
                case Tool.Redact:
                    var cover = Color.FromRgb(ink.Color.R, ink.Color.G, ink.Color.B);
                    dc.DrawRectangle(new SolidColorBrush(cover), null, new Rect(Math.Floor(b.X), Math.Floor(b.Y),
                        Math.Ceiling(b.Right) - Math.Floor(b.Left), Math.Ceiling(b.Bottom) - Math.Floor(b.Top)));
                    break;
                case Tool.Spotlight:
                    dc.DrawGeometry(Brushes.Black, null, new CombinedGeometry(GeometryCombineMode.Exclude,
                        new RectangleGeometry(canvas), new RectangleGeometry(b, m.Radius, m.Radius)));
                    break;
                default: // Live outline while dragging a pixel filter or a selection.
                    dc.DrawRectangle(new SolidColorBrush(Color.FromArgb(55, 120, 168, 255)), Stroke(UI.B("Accent"), 1), b);
                    break;
            }
            if (turn)
                dc.Pop();
            dc.Pop();
        }

        internal static Rect FrameBounds(int w, int h, Backdrop style) {
            if (style.Mode == 0)
                return new Rect(0, 0, w, h);
            int pad = UI.Clamp(style.Padding, 0, 6000) + UI.Clamp(style.Margin, 0, 6000);
            int width = w + 2 * pad, height = h + 2 * pad;
            double ratio = style.Ratio switch { 1 => 1, 2 => 16.0 / 9, 3 => 4.0 / 3, 4 => 9.0 / 16, 5 => 3.0 / 2, _ => 0 };
            if (ratio > 0) {
                if (width < height * ratio)
                    width = (int)Math.Ceiling(height * ratio);
                else
                    height = (int)Math.Ceiling(width / ratio);
            }
            Raster.Size(width, height);
            return new Rect((w - width) / 2, (h - height) / 2, width, height);
        }
        internal static BitmapSource Frame(BitmapSource src, Backdrop style) {
            var outer = FrameBounds(src.PixelWidth, src.PixelHeight, style);
            var target = new Rect(-outer.X, -outer.Y, src.PixelWidth, src.PixelHeight);
            var dv = new DrawingVisual();
            var frame = new DrawingVisual();
            var clip = new RectangleGeometry(target, style.Radius, style.Radius);
            if (style.Shadow > 0)
                frame.Effect = new DropShadowEffect {
                    BlurRadius = style.Shadow * 1.6,
                    ShadowDepth = style.Shadow * .42,
                    Direction = 270,
                    Color = Colors.Black,
                    Opacity = .48
                };
            using (var dc = dv.RenderOpen()) {
                var background = new Rect(0, 0, outer.Width, outer.Height);
                background.Inflate(-style.Margin, -style.Margin);
                Brush fill = style.Mode switch {
                    2 => UI.BrushOf(style.Start),
                    3 => new LinearGradientBrush(UI.ParseColor(style.Start), UI.ParseColor(style.End), style.Angle),
                    4 when style.Image != null => new ImageBrush(style.Image) { Stretch = Stretch.UniformToFill },
                    _ => Brushes.Transparent
                };
                dc.DrawRectangle(fill, null, background);
            }
            using (var dc = frame.RenderOpen()) {
                dc.PushClip(clip);
                dc.DrawImage(src, target);
                dc.Pop();
            }
            dv.Children.Add(frame);
            var result = new RenderTargetBitmap((int)outer.Width, (int)outer.Height, 96, 96, PixelFormats.Pbgra32);
            result.Render(dv);
            result.Freeze();
            return result;
        }
    }
}
