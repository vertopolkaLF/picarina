using System;
using System.Linq;
using System.Windows;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    // Viewport pan and zoom never mutate the underlying document. The committed
    // raster is cached between pointer events, including expensive filters.
    sealed class Surface : FrameworkElement {
        readonly Editor editor;
        internal BitmapSource Preview { get; private set; }
        BitmapSource editBackground;
        Rect extents;
        Vector origin;
        double zoom = 1;
        bool fit = true;
        internal double Zoom => zoom;
        internal Point Last { get; private set; }
        internal Rect Selection = Rect.Empty;
        internal Point? CloneAt;
        internal Mark Draft;
        Mark ruler;
        bool horizontalRuler;
        internal bool Measuring => ruler != null;
        internal void MeasureAt(Point point, bool horizontal) {
            horizontalRuler = horizontal;
            var span = Filters.Span(editor.Doc.Source, point, 14);
            var p = Constrain(point);
            if (ruler == null)
                ruler = editor.NewMark(Tool.Measure);
            if (horizontal)
                ruler.Set(new Point(span.Left, p.Y), new Point(span.Right, p.Y));
            else
                ruler.Set(new Point(p.X, span.Top), new Point(p.X, span.Bottom));
            InvalidateVisual();
        }
        internal void Imprint() {
            if (ruler == null)
                return;
            Mark result = ruler;
            ruler = null;
            editor.Put(result);
        }
        Point anchor, previous, panAt;
        Vector startPan;
        int handle = -1;
        bool panning, selecting, moving, editing;
        Rect initial;
        static readonly Brush Checker = Tiles();
        static Brush Tiles() {
            var g = new DrawingGroup();
            using (var dc = g.Open()) {
                dc.DrawRectangle(UI.BrushOf("#20232C"), null, new Rect(0, 0, 20, 20));
                dc.DrawRectangle(UI.BrushOf("#272B35"), null, new Rect(0, 0, 10, 10));
                dc.DrawRectangle(UI.BrushOf("#272B35"), null, new Rect(10, 10, 10, 10));
            }
            var brush = new DrawingBrush(g) { TileMode = TileMode.Tile, Viewport = new Rect(0, 0, 20, 20), ViewportUnits = BrushMappingMode.Absolute };
            brush.Freeze();
            return brush;
        }
        internal Surface(Editor editor) {
            this.editor = editor;
            Focusable = true;
            ClipToBounds = true;
            SizeChanged += (_, __) => { if (fit) Fit(); else InvalidateVisual(); };
        }
        internal void Refresh(bool reset = false, BitmapSource prepared = null) {
            var d = editor.Doc;
            Preview = prepared ?? d.Render();
            extents = Renderer.FrameBounds(d.W, d.H, d.Background);
            if (reset || fit)
                Fit();
            InvalidateVisual();
        }
        internal void Fit() {
            if (Preview == null || ActualWidth < 2 || ActualHeight < 2)
                return;
            fit = true;
            zoom = Math.Max(.001, Math.Min(1, Math.Min((ActualWidth - 56) / extents.Width, (ActualHeight - 56) / extents.Height)));
            Center(extents);
        }
        void Center(Rect r) {
            origin = new Vector(Math.Round((ActualWidth - r.Width * zoom) / 2 - r.X * zoom),
                              Math.Round((ActualHeight - r.Height * zoom) / 2 - r.Y * zoom));
            InvalidateVisual();
            editor.UpdateZoom();
        }
        internal void ZoomSelection(int corner = 0) {
            Rect r = editor.Selected?.Bounds ?? Selection;
            if (r.IsEmpty) { Fit(); return; }
            fit = false;
            zoom = UI.Clamp(Math.Min((ActualWidth - 56) / Math.Max(1, r.Width), (ActualHeight - 56) / Math.Max(1, r.Height)), .01, 64);
            if (corner != 0) {
                zoom = Math.Max(zoom, 8);
                r = new Rect(corner < 0 ? r.TopLeft : r.BottomRight, new Size(0, 0));
            }
            Center(r);
        }
        internal void ZoomTo(double factor, Point? focus = null) {
            fit = false;
            var p = focus ?? new Point(ActualWidth / 2, ActualHeight / 2);
            Point src = ToSource(p);
            zoom = UI.Clamp(factor, .005, 128);
            origin = (Vector)p - (Vector)src * zoom;
            editor.UpdateZoom();
            InvalidateVisual();
        }
        Point ToSource(Point p) => new Point((p.X - origin.X) / zoom, (p.Y - origin.Y) / zoom);
        Point ToView(Point p) => new Point(p.X * zoom + origin.X, p.Y * zoom + origin.Y);
        Point Constrain(Point p) => new Point(UI.Clamp(Math.Round(p.X), 0, editor.Doc.W), UI.Clamp(Math.Round(p.Y), 0, editor.Doc.H));
        static Point[] Grips(Rect b) => new[] {
            b.TopLeft, new Point(b.X+b.Width/2,b.Top), b.TopRight, new Point(b.Right,b.Y+b.Height/2),
            b.BottomRight, new Point(b.X+b.Width/2,b.Bottom), b.BottomLeft, new Point(b.Left,b.Y+b.Height/2)
        };
        int Grip(Rect bounds, Point p) {
            if (bounds.IsEmpty)
                return -1;
            var points = Grips(bounds);
            for (int i = 0; i < points.Length; ++i)
                if ((points[i] - p).Length * zoom <= 6)
                    return i;
            return -1;
        }
        protected override void OnRender(DrawingContext dc) {
            dc.DrawRectangle(UI.B("Base"), null, new Rect(RenderSize));
            if (Preview == null)
                return;
            var visible = new Rect(ToView(extents.TopLeft), ToView(extents.BottomRight));
            dc.DrawRectangle(Checker, new Pen(UI.B("Rim"), 1), visible);
            RenderOptions.SetBitmapScalingMode(this, zoom >= 3 ? BitmapScalingMode.NearestNeighbor : BitmapScalingMode.HighQuality);
            dc.DrawImage(editBackground ?? Preview, visible);
            dc.PushTransform(new MatrixTransform(zoom, 0, 0, zoom, origin.X, origin.Y));
            if (editor.SelectionOverlay != null)
                dc.DrawImage(editor.SelectionOverlay, editor.Doc.Bounds);
            if (Draft != null)
                Renderer.DrawMark(dc, Draft, editor.Doc.Bounds);
            if (ruler != null)
                Renderer.DrawMark(dc, ruler, editor.Doc.Bounds);
            var box = (!Selection.IsEmpty ? Selection : Draft?.Bounds ?? editor.Selected?.Bounds ?? Rect.Empty);
            if (CloneAt.HasValue) {
                var c = CloneAt.Value;
                dc.DrawEllipse(null, new Pen(UI.B("Accent"), 2 / zoom), c, 6 / zoom, 6 / zoom);
            }
            var path = Draft ?? editor.Selected;
            if (Selection.IsEmpty && path?.IsPath == true) {
                Point a = new Point(path.X, path.Y), b = new Point(path.EndX, path.EndY), c = path.ControlPoint();
                if (path.Bend != 0) {
                    var guide = new Pen(UI.B("Accent"), 1 / zoom) { DashStyle = DashStyles.Dash };
                    dc.DrawLine(guide, a, c);
                    dc.DrawLine(guide, c, b);
                }
                foreach (var grip in new[] { a, b, c })
                    dc.DrawEllipse(Brushes.White, new Pen(UI.B("Accent"), 1.5 / zoom), grip, 3.6 / zoom, 3.6 / zoom);
            } else if (!box.IsEmpty) {
                if (!Selection.IsEmpty && (editor.ActiveTool == Tool.Crop || editor.ActiveTool == Tool.Cut)) {
                    Geometry outside = new CombinedGeometry(GeometryCombineMode.Exclude, new RectangleGeometry(editor.Doc.Bounds),
                        new RectangleGeometry(box));
                    dc.DrawGeometry(new SolidColorBrush(Color.FromArgb(140, 0, 0, 0)), null, outside);
                }
                dc.DrawRectangle(null, new Pen(Brushes.Black, 1.8 / zoom), box);
                dc.DrawRectangle(null, new Pen(UI.B("Accent"), 1.2 / zoom) { DashStyle = DashStyles.Dash }, box);
                if (!selecting && !editing)
                    foreach (Point corner in Grips(box))
                        dc.DrawRectangle(Brushes.White, new Pen(UI.B("Base"), 1 / zoom),
                            new Rect(corner.X - 3.5 / zoom, corner.Y - 3.5 / zoom, 7 / zoom, 7 / zoom));
            }
            dc.Pop();
        }

        protected override void OnMouseWheel(MouseWheelEventArgs e) {
            ZoomTo(zoom * Math.Pow(1.14, e.Delta / 120.0), e.GetPosition(this));
            e.Handled = true;
        }
        bool Space => Keyboard.IsKeyDown(Key.Space);
        static bool Shift => (Keyboard.Modifiers & ModifierKeys.Shift) != 0;
        static bool Ctrl => (Keyboard.Modifiers & ModifierKeys.Control) != 0;
        protected override void OnMouseDown(MouseButtonEventArgs e) {
            Focus();
            var pos = e.GetPosition(this);
            anchor = previous = Constrain(ToSource(pos));
            var tool = editor.ActiveTool;
            if (e.ChangedButton == MouseButton.Middle || Space || tool == Tool.Pan || e.ChangedButton == MouseButton.Right) {
                if (e.ChangedButton == MouseButton.Right && (!Selection.IsEmpty || Draft != null)) { Cancel(); return; }
                panAt = pos;
                startPan = origin;
                panning = true;
                CaptureMouse();
                return;
            }
            if (e.ChangedButton != MouseButton.Left)
                return;
            e.Handled = true;
            if (ruler != null) { MeasureAt(anchor, horizontalRuler); Imprint(); return; }
            if (editor.MaskClick(anchor))
                return;
            if (Keyboard.IsKeyDown(Key.Z)) { ZoomTo(zoom * 2, pos); return; }
            if (Ctrl && tool == Tool.Select) {
                Selection = Filters.Span(editor.Doc.Source, anchor, 12);
                editor.Select(-1);
                InvalidateVisual();
                return;
            }
            if (tool == Tool.Pick) { editor.Pick(anchor, Shift); return; }
            if (tool == Tool.Clone && (!CloneAt.HasValue || Ctrl)) {
                CloneAt = anchor;
                editor.Notify("Source set. Drag over the destination. Ctrl+click changes the source.");
                InvalidateVisual();
                return;
            }
            if (!Selection.IsEmpty && (tool == Tool.Select || tool == Tool.Crop || tool == Tool.Cut)) {
                if (e.ClickCount > 1 && Selection.Contains(anchor)) { editor.ApplySelection(); return; }
                handle = Grip(Selection, anchor);
                if (handle >= 0 || Selection.Contains(anchor)) {
                    initial = Selection;
                    selecting = true;
                    moving = handle < 0;
                    CaptureMouse();
                    return;
                }
            }
            Selection = Rect.Empty;
            handle = -1;
            moving = false;
            if (tool == Tool.Select) {
                if (editor.Selected?.Style.Locked == true)
                    editor.Select(-1);
                if (editor.Selected?.IsPath == true) {
                    var mark = editor.Selected;
                    int hit = Array.FindIndex(new[] { new Point(mark.X, mark.Y), new Point(mark.EndX, mark.EndY), mark.ControlPoint() },
                        p => (p - anchor).Length * zoom <= 7);
                    if (hit >= 0)
                        handle = 8 + hit;
                } else if (editor.Selected != null)
                    handle = Grip(editor.Selected.Bounds, anchor);
                if (handle < 0)
                    editor.Select(editor.Doc.Hit(anchor, 4 / zoom));
                if (editor.Selected != null) {
                    if (e.ClickCount > 1 && editor.Selected.IsText) { editor.ChangeText(); return; }
                    initial = editor.Selected.Bounds;
                    Draft = editor.Selected.Clone();
                    moving = handle < 0;
                    editing = true;
                    CaptureMouse();
                    return;
                }
            }
            if (tool == Tool.Crop || tool == Tool.Cut || tool == Tool.Select) {
                editor.Select(-1);
                selecting = true;
                initial = Rect.Empty;
                CaptureMouse();
                InvalidateVisual();
                return;
            }
            if (tool == Tool.Image) { editor.AddFile(anchor); return; }
            editor.Select(-1);
            Draft = editor.NewMark(tool);
            Draft.Set(anchor, anchor);
            if (tool == Tool.Pen)
                Draft.AddPoint(anchor);
            if (tool == Tool.Clone && CloneAt.HasValue) { Draft.SourceX = CloneAt.Value.X; Draft.SourceY = CloneAt.Value.Y; }
            if (tool == Tool.Step || tool == Tool.Cursor) {
                var size = tool == Tool.Step ? Draft.Size * 1.8 : Draft.Size * 1.5;
                var start = tool == Tool.Step ? anchor - new Vector(size / 2, size / 2) : anchor;
                Draft.Set(start, start + new Vector(size, tool == Tool.Step ? size : size * 1.3));
                Commit();
                return;
            }
            CaptureMouse();
        }
        static Rect Resize(Rect original, int handle, Point p) {
            if (original.IsEmpty)
                return Rect.Empty;
            double l = original.Left, r = original.Right, t = original.Top, b = original.Bottom;
            if (handle == 0 || handle == 6 || handle == 7)
                l = p.X;
            if (handle == 2 || handle == 3 || handle == 4)
                r = p.X;
            if (handle == 0 || handle == 1 || handle == 2)
                t = p.Y;
            if (handle == 4 || handle == 5 || handle == 6)
                b = p.Y;
            return new Rect(new Point(l, t), new Point(r, b));
        }
        void Drag(Point point) {
            var p = Constrain(point);
            if (selecting || editing) {
                Rect region;
                if (moving) {
                    var delta = p - anchor;
                    region = initial;
                    region.Offset(UI.Clamp(delta.X, -initial.Left, editor.Doc.W - initial.Right),
                                  UI.Clamp(delta.Y, -initial.Top, editor.Doc.H - initial.Bottom));
                    if (editing && editor.Snap && !Ctrl) {
                        double threshold = 5 / zoom;
                        var centers = editor.Doc.Marks.Where(m => m != editor.Selected).Select(m => m.Bounds).Concat(new[] { editor.Doc.Bounds });
                        foreach (var target in centers) {
                            double dx = target.Left + target.Width / 2 - region.Left - region.Width / 2;
                            double dy = target.Top + target.Height / 2 - region.Top - region.Height / 2;
                            if (Math.Abs(dx) < threshold)
                                region.X += dx;
                            if (Math.Abs(dy) < threshold)
                                region.Y += dy;
                        }
                    }
                } else if (handle >= 0)
                    region = Resize(initial, handle, p);
                else {
                    if (Shift)
                        p = Square(anchor, p);
                    region = new Rect(anchor, p);
                }
                if (editing) {
                    if (editBackground == null) {
                        var background = editor.Doc.Clone();
                        background.Marks.RemoveAt(editor.Doc.Marks.IndexOf(editor.Selected));
                        editBackground = background.Render();
                    }
                    Draft = editor.Selected.Clone();
                    if (moving)
                        Draft.Move(region.X - initial.X, region.Y - initial.Y);
                    else if (handle == 8) { Draft.X = p.X; Draft.Y = p.Y; } else if (handle == 9) { Draft.EndX = p.X; Draft.EndY = p.Y; } else if (handle == 10) {
                        var d = new Vector(Draft.EndX - Draft.X, Draft.EndY - Draft.Y);
                        if (d.Length > 0)
                            d.Normalize();
                        var mid = new Point((Draft.X + Draft.EndX) / 2, (Draft.Y + Draft.EndY) / 2);
                        Draft.Bend = Vector.Multiply(new Vector(-d.Y, d.X), p - mid);
                    } else
                        Draft.Place(region);
                } else
                    Selection = region;
            } else if (Draft != null) {
                if (Draft.Kind == Tool.Pen)
                    Draft.AddPoint(p);
                else {
                    if (Shift && Draft.IsPath) {
                        var d = p - anchor;
                        double angle = Math.Round(Math.Atan2(d.Y, d.X) * 4 / Math.PI) * Math.PI / 4;
                        p = Constrain(anchor + new Vector(Math.Cos(angle), Math.Sin(angle)) * d.Length);
                    } else if (Shift || Draft.Kind == Tool.Magnify)
                        p = Square(anchor, p);
                    Draft.Set(anchor, p);
                }
            }
            previous = p;
            InvalidateVisual();
        }
        static Point Square(Point a, Point b) {
            Vector d = b - a;
            var side = Math.Min(Math.Abs(d.X), Math.Abs(d.Y));
            return a + new Vector(Math.Sign(d.X) * side, Math.Sign(d.Y) * side);
        }
        protected override void OnMouseMove(MouseEventArgs e) {
            var pos = e.GetPosition(this);
            Last = ToSource(pos);
            if (panning) {
                fit = false;
                origin = startPan + (pos - panAt);
                InvalidateVisual();
                return;
            }
            if (ruler != null) { MeasureAt(Last, horizontalRuler); return; }
            if (IsMouseCaptured)
                Drag(Last);
            var selection = Selection.IsEmpty ? Draft?.Bounds ?? Rect.Empty : Selection;
            editor.Status(Last, selection);
            Cursor = editor.ActiveTool == Tool.Pan || Space ? Cursors.Hand :
                editor.ActiveTool == Tool.Select && editor.Doc.Hit(Last, 4 / zoom) >= 0 ? Cursors.SizeAll : Cursors.Cross;
        }
        protected override void OnMouseUp(MouseButtonEventArgs e) {
            if (!IsMouseCaptured)
                return;
            var p = e.GetPosition(this);
            if (panning) {
                panning = false;
                ReleaseMouseCapture();
                if (e.ChangedButton == MouseButton.Right && (panAt - p).Length < 3)
                    editor.Context();
                return;
            }
            if (e.ChangedButton != MouseButton.Left)
                return;
            Drag(ToSource(p));
            if (selecting) {
                selecting = false;
                if (Selection.Width < 1 || Selection.Height < 1)
                    Selection = Rect.Empty;
                else if (Keyboard.Modifiers.HasFlag(ModifierKeys.Alt))
                    editor.SmartSelection();
                else
                    editor.Notify("Enter to apply   ·   Arrows to move   ·   Ctrl+arrows to resize   ·   Esc to cancel");
                ReleaseMouseCapture();
                InvalidateVisual();
                return;
            }
            Commit();
        }
        void Commit() {
            Mark mark = Draft;
            bool replace = editing;
            editing = false;
            Draft = null;
            editBackground = null;
            ReleaseMouseCapture();
            if (mark == null || (replace && previous == anchor)) { InvalidateVisual(); return; }
            if (!replace && mark.IsText) {
                string value = UI.Prompt(editor, mark.Kind == Tool.Emoji ? "Insert emoji" : "Add text", "", true,
                    mark.Kind == Tool.Emoji ? "Use Win + . to open the Windows emoji picker." : "Ctrl+Enter or Apply to finish.");
                if (string.IsNullOrWhiteSpace(value)) { InvalidateVisual(); return; }
                mark.Text = value;
                if (mark.Bounds.Width < 12 || mark.Bounds.Height < 12) {
                    var lines = value.Split('\n');
                    double width = Math.Max(mark.Size * 2, lines.Max(line => line.Length) * mark.Size * .68 + 28);
                    double height = mark.Size * 1.45 * lines.Length + 24;
                    Point from = new Point(Math.Max(0, Math.Min(anchor.X, editor.Doc.W - width)),
                                         Math.Max(0, Math.Min(anchor.Y, editor.Doc.H - height)));
                    mark.Set(from, from + new Vector(width, height));
                }
            }
            if (mark.IsPath && (mark.Bounds.Width + mark.Bounds.Height) < 1)
                return;
            if (!mark.IsPath && mark.Kind != Tool.Pen && (mark.Bounds.Width < 1 || mark.Bounds.Height < 1))
                return;
            if (!replace && editor.MaskStroke(mark))
                return;
            editor.Put(mark, replace);
        }
        protected override void OnLostMouseCapture(MouseEventArgs e) {
            base.OnLostMouseCapture(e);
            if (panning || selecting || editing || Draft != null)
                Cancel();
        }
        internal void Cancel() {
            ruler = null;
            Draft = null;
            editBackground = null;
            Selection = Rect.Empty;
            CloneAt = null;
            panning = selecting = editing = moving = false;
            if (IsMouseCaptured)
                ReleaseMouseCapture();
            InvalidateVisual();
        }
    }
}
