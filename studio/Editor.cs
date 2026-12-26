using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace Picarina.Studio {
    sealed partial class Editor : Window {
        internal static readonly (Tool tool, string title, string icon, Key key)[] Tools = {
            (Tool.Select,"Select","cursor_2",Key.V), (Tool.Pan,"Pan","hand",Key.Space),
            (Tool.Arrow,"Arrow","arrow_right_up",Key.A), (Tool.Line,"Line","line",Key.L),
            (Tool.Rectangle,"Rectangle","rectangle",Key.R), (Tool.Ellipse,"Ellipse","round",Key.E),
            (Tool.Pen,"Freehand","pencil",Key.F), (Tool.Highlight,"Highlight","mark_pen",Key.H),
            (Tool.Text,"Text","text",Key.T), (Tool.Balloon,"Speech balloon","chat_1",Key.O),
            (Tool.Step,"Step","hashtag",Key.N), (Tool.Cursor,"Cursor","cursor_3",Key.K),
            (Tool.Image,"Insert image","pic",Key.I), (Tool.Emoji,"Emoji annotation","emoji",Key.J),
            (Tool.Blur,"Blur","drop",Key.B), (Tool.Pixelate,"Pixelate","mosaic",Key.P),
            (Tool.Redact,"Solid redaction","border_outer",Key.D), (Tool.Erase,"Smart eraser","eraser",Key.W),
            (Tool.Clone,"Clone","copy",Key.X), (Tool.Magnify,"Magnify","zoom_in",Key.M),
            (Tool.Spotlight,"Spotlight","flashlight",Key.S), (Tool.Measure,"Measure","ruler",Key.G),
            (Tool.Crop,"Crop","screenshot",Key.C), (Tool.Cut,"Cut out","scissors",Key.U),
            (Tool.Pick,"Sample color","color_picker",Key.Tab)
        };
        static string TitleOf(Tool kind) => Tools.First(t => t.tool == kind).title;
        readonly WrapPanel rail = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Center };
        Border toolPanel;
        readonly Dictionary<Tool, Button> buttons = new Dictionary<Tool, Button>();
        readonly Dictionary<Tool, Mark> defaults = new Dictionary<Tool, Mark>();
        readonly Settings prefs;
        readonly Action<Document> complete;
        readonly Surface surface;
        readonly TextBlock dimensions = UI.Label("", 12, "Muted"), zoom = UI.Label("", 12, "Tint", true);
        readonly TextBlock message = UI.Label("", 12, "Muted");
        readonly TextBlock toolTitle = UI.Label("", 16, "Ink", true);
        readonly StackPanel options = UI.Col(), layers = UI.Col();
        readonly DispatcherTimer notices = new DispatcherTimer { Interval = TimeSpan.FromSeconds(4) };
        readonly Button undo, redo;
        int selected = -1;
        bool finished, verticalCut;
        internal Tool ActiveTool { get; private set; }
        internal Mark Selected => selected >= 0 && selected < Doc.Marks.Count ? Doc.Marks[selected] : null;
        internal Document Doc => timeline.Current;
        internal bool Snap => prefs.Snap;

        internal Editor(Document document, Settings settings, Action<Document> continuation = null, string historyFile = null, string label = null) {
            UI.Style(this, "Image editor", 1260, 840);
            MinWidth = Math.Min(720, Width);
            MinHeight = Math.Min(480, Height);
            sheets.Add(new Sheet(document, label ?? "Image 1", historyFile));
            prefs = settings;
            Preferences.Listen(this, prefs);
            RestoreBoundsIfWanted();
            complete = continuation;
            surface = new Surface(this);
            undo = Small("back", "Undo   Ctrl+Z", () => Undo(false));
            redo = Small("forward", "Redo   Ctrl+Y", () => Undo(true));
            var top = UI.Wrap(
                UI.Btn("File", FileMenu, "folder_open"),
                UI.Btn("Add capture", AddCapture, "camera"),
                undo, redo,
                Small("anticlockwise", "Rotate left", () => Edit(d => d.Rotate(false), true)),
                Small("clockwise", "Rotate right", () => Edit(d => d.Rotate(true), true)),
                UI.Btn("Resize", ResizeImage, "aspect_ratio"),
                UI.Btn("Layers", LayersMenu, "layers"),
                UI.Btn("Effects", Effects, "magic_1"),
                UI.Btn("Backdrop", BackdropDialog, "background")
            );
            if (historyFile != null && Tabbed) {
                top.Add(Small("left", "Older capture   Alt+Left", () => NavigateHistory(false)),
                    Small("right", "Newer capture   Alt+Right", () => NavigateHistory(true)));
            }
            var actions = UI.Wrap(Small("pin", "Pin   Ctrl+P", PinImage),
                Small("save_2", "Save   Ctrl+S", () => Save(false)), UI.Btn("Copy", Copy, "copy_2", complete == null));
            if (complete != null)
                actions.Add(UI.Btn("Done", Finish, "check", true, "Continue workflow   Enter"));
            var header = UI.Box(UI.Dock(top, right: actions), "Panel", 7, 0);
            toolPanel = UI.Box(UI.Scroll(rail), "Panel", 6, 0);
            BuildRail();
            var left = toolPanel;
            var properties = UI.Col(toolTitle, options, UI.Heading("Layers"), layers);
            var right = UI.Box(UI.Scroll(properties), "Card", 10, 0);
            right.Width = 240;
            var zooms = UI.Row(Small("zoom_out", "Zoom out", () => surface.ZoomTo(surface.Zoom / 1.2)), zoom,
                Small("zoom_in", "Zoom in", () => surface.ZoomTo(surface.Zoom * 1.2)),
                Small("fullscreen", "Fit   Ctrl+1", surface.Fit), UI.Btn("100%", () => surface.ZoomTo(1)));
            message.TextTrimming = TextTrimming.CharacterEllipsis;
            message.TextWrapping = TextWrapping.NoWrap;
            var footer = UI.Box(UI.Dock(message, left: dimensions, right: zooms), "Panel", 5, 0);
            RebuildTabs();
            Content = UI.Dock(surface, UI.Col(header, tabs), footer, left, right);
            notices.Tick += (_, __) => { notices.Stop(); message.Text = ""; };
            AllowDrop = true;
            DragOver += (_, e) => { e.Effects = e.Data.GetDataPresent(DataFormats.FileDrop) ? DragDropEffects.Copy : DragDropEffects.None; e.Handled = true; };
            Drop += (_, e) => UI.Try(() => {
                if (e.Data.GetData(DataFormats.FileDrop) is string[] names)
                    foreach (var name in names)
                        AddImage(Raster.Load(name), null);
            }, this);
            Loaded += (_, __) => {
                surface.Fit();
                if (settings.OpenActual)
                    surface.ZoomTo(1);
                surface.Focus();
            };
            Closing += (_, e) => {
                e.Cancel = true;
                UI.Try(() => { e.Cancel = !CloseDocuments(); if (!e.Cancel) RememberBounds(); }, this);
            };
            Closed += (_, __) => notices.Stop();
            PreviewKeyDown += KeyPress;
            Use(Enum.TryParse<Tool>(prefs.DefaultAction, out var first) && buttons.ContainsKey(first) ? first : Tool.Select);
            UpdateDocument(true);
        }

        static Button Small(string icon, string hint, Action run) => UI.Btn("", run, icon, false, hint);

        internal void Notify(string text) {
            message.Text = text;
            message.ToolTip = text;
            notices.Stop();
            notices.Start();
        }
        internal void Status(Point p, Rect bounds) {
            if (notices.IsEnabled)
                return;
            var image = surface.Preview;
            if (image == null)
                return;
            int x = (int)p.X, y = (int)p.Y;
            if (!bounds.IsEmpty)
                message.Text = $"{bounds.Width:0} × {bounds.Height:0} px    X {bounds.X:0}    Y {bounds.Y:0}";
            else if (Doc.Bounds.Contains(p)) {
                var ext = Renderer.FrameBounds(Doc.W, Doc.H, Doc.Background);
                var sample = Filters.Sample(image, x - (int)ext.X, y - (int)ext.Y);
                message.Text = $"{UI.Hex(sample)}     X {x}    Y {y}     Tab to copy";
            } else
                message.Text = "";
        }
        internal void UpdateZoom() { if (surface != null) zoom.Text = $"{surface.Zoom * 100:0.#}%"; }
        internal void Select(int index) {
            selected = index;
            Properties();
            LayerList();
            surface.InvalidateVisual();
        }
        internal void Use(Tool tool) {
            surface.Cancel();
            notices.Stop();
            nextStroke = nextClick = null;
            message.Text = "";
            ActiveTool = tool;
            foreach (var pair in buttons) {
                bool on = pair.Key == tool;
                pair.Value.Background = on ? UI.BrushOf("#2C4469") : Brushes.Transparent;
                pair.Value.Foreground = UI.B(on ? "Tint" : "Muted");
                pair.Value.BorderBrush = on ? UI.BrushOf("#5277AC") : Brushes.Transparent;
            }
            Select(-1);
            surface.Focus();
            if (tool == Tool.Clone)
                Notify("Click a source point, then drag where you want the copy.");
            if (tool == Tool.Crop || tool == Tool.Cut)
                Notify("Drag an area, adjust the handles and press Enter.");
        }
        void UpdateDocument(bool reset = false, BitmapSource prepared = null) {
            surface.Refresh(reset, prepared);
            dimensions.Text = $"{surface.Preview.PixelWidth:N0} × {surface.Preview.PixelHeight:N0} px";
            undo.IsEnabled = timeline.CanUndo;
            redo.IsEnabled = timeline.CanRedo;
            UpdateZoom();
            Select(Selected == null ? -1 : selected);
        }
        void Edit(Action<Document> operation, bool reset = false) {
            var next = Doc.Clone();
            operation(next);
            // Render before committing. A failed effect leaves undo and redo intact.
            var preview = next.Render();
            if (next.W != Doc.W || next.H != Doc.H)
                SetMask(null);
            timeline.Commit(next);
            UpdateDocument(reset, preview);
            dirty = true;
        }
        void Undo(bool forward) {
            surface.Cancel();
            if (!timeline.Step(forward))
                return;
            SetMask(null);
            selected = -1;
            dirty = true;
            UpdateDocument();
        }
        internal Mark NewMark(Tool tool) {
            if (!defaults.TryGetValue(tool, out var mark)) {
                mark = new Mark { Kind = tool, Color = prefs.Color };
                switch (tool) {
                    case Tool.Highlight:
                        mark.Color = "#FFE052";
                        mark.Opacity = .48;
                        mark.Radius = 2;
                        break;
                    case Tool.Redact:
                        mark.Color = "#101218";
                        break;
                    case Tool.Spotlight:
                        mark.Opacity = .68;
                        break;
                    case Tool.Blur:
                    case Tool.Pixelate:
                        mark.Width = 14;
                        break;
                    case Tool.Measure:
                        mark.Width = 2;
                        break;
                    case Tool.Cursor:
                        mark.Color = "#111526";
                        break;
                    case Tool.Emoji:
                        mark.Size = 44;
                        break;
                    case Tool.Balloon:
                        mark.Width = 2;
                        mark.Radius = 10;
                        break;
                }
                defaults[tool] = mark;
            }
            var result = mark.Clone();
            if (tool == Tool.Step)
                result.Number = Doc.NextNumber;
            return result;
        }
        internal void Put(Mark mark, bool replace = false) {
            int index = replace ? selected : Doc.Marks.Count;
            if (replace && (Selected == null || Selected.Style.Locked))
                return;
            Edit(d => {
                if (!replace) { d.Marks.Add(mark); return; }
                var original = d.Marks[index];
                var delta = mark.Bounds.TopLeft - original.Bounds.TopLeft;
                if (mark.Style.Linked && mark.Style.Group.Length > 0 && delta.LengthSquared > 0)
                    foreach (var peer in d.Marks.Where(p => p != original && !p.Style.Locked && p.Style.Group == mark.Style.Group))
                        peer.Move(delta.X, delta.Y);
                d.Marks[index] = mark;
            });
            Select(index);
        }
        void Modify(Action<Mark> change) {
            if (Selected?.Style.Locked == true)
                return;
            var tool = Selected?.Kind ?? ActiveTool;
            if (Selected != null)
                Edit(d => change(d.Marks[selected]));
            var style = NewMark(tool);
            change(style);
            defaults[tool] = style;
            Properties();
            surface.Focus();
        }
        internal void ChangeText() {
            if (Selected?.IsText != true || Selected.Style.Locked)
                return;
            var value = UI.Prompt(this, "Edit text", Selected.Text, true);
            if (!string.IsNullOrWhiteSpace(value))
                Edit(d => d.Marks[selected].Text = value);
        }
        void Reorder(int index) {
            if (Selected == null || Selected.Style.Locked)
                return;
            index = UI.Clamp(index, 0, Doc.Marks.Count - 1);
            if (index == selected)
                return;
            Edit(d => { var m = d.Marks[selected]; d.Marks.RemoveAt(selected); d.Marks.Insert(index, m); });
            Select(index);
        }
        void Duplicate() {
            if (Selected == null)
                return;
            var copy = Selected.Clone();
            copy.Move(12, 12);
            if (copy.Kind == Tool.Step)
                copy.Number = Doc.NextNumber;
            Put(copy);
        }
        void Delete(bool all = false) {
            if ((Selected == null || Selected.Style.Locked) && !all)
                return;
            Edit(d => { if (all) d.Marks.RemoveAll(m => !m.Style.Locked); else d.Marks.RemoveAt(selected); });
            Select(-1);
        }
        void LayerList() {
            layers.Children.Clear();
            if (Doc.Marks.Count == 0) {
                layers.Add(UI.Label("Draw on the image to add an editable layer.", 12, "Muted"));
                return;
            }
            layers.Add(UI.Wrap(Small("arrow_up", "Move up   Page Up", () => Reorder(selected + 1)),
                Small("arrow_down", "Move down   Page Down", () => Reorder(selected - 1)),
                Small("copy", "Duplicate   Ctrl+D", Duplicate), Small("delete", "Delete", () => Delete())));
            for (int i = Doc.Marks.Count - 1; i >= 0; --i) {
                var mark = Doc.Marks[i];
                int n = i;
                string label = LayerName(mark);
                if (label.Length > 20)
                    label = label.Substring(0, 19) + "…";
                string icon = mark.Style.Hidden ? "eye_close" : mark.Style.Locked ? "lock" : mark.Style.Adjustment ? "filter" : Tools.First(t => t.tool == mark.Kind).icon;
                var row = UI.Btn(label, () => { Use(Tool.Select); Select(n); }, icon, tip: LayerName(mark));
                row.MouseRightButtonUp += (_, e) => { Select(n); UI.Try(LayerSettings, this); e.Handled = true; };
                row.HorizontalContentAlignment = HorizontalAlignment.Left;
                row.Background = n == selected ? UI.BrushOf("#2B4267") : Brushes.Transparent;
                row.Foreground = UI.B(n == selected ? "Tint" : "Muted");
                row.Margin = new Thickness(2, 1, 2, 1);
                layers.Add(row);
            }
        }
        void Properties() {
            options.Children.Clear();
            var m = Selected ?? NewMark(ActiveTool);
            toolTitle.Text = nextStroke ?? nextClick ?? TitleOf(m.Kind);
            if (Selected != null) {
                options.Add(UI.Btn("Layer properties", LayerSettings, "settings_3"));
                if (m.Style.Locked) { options.Add(UI.Label("Unlock in Layer properties to edit.", 12, "Muted")); return; }
            }
            if (m.Kind == Tool.Select || m.Kind == Tool.Pan) {
                options.Add(UI.Label("Drag to select, click a layer to edit it. Scroll to zoom. Hold Space to pan.", 12, "Muted"),
                    UI.Btn("Flatten layers", () => Edit(d => d.Flatten()), "layers"));
                return;
            }
            if (m.Kind == Tool.Crop || m.Kind == Tool.Cut) {
                if (m.Kind == Tool.Cut) {
                    var axis = UI.Choice(new[] { "Remove rows", "Remove columns" }, verticalCut ? 1 : 0);
                    axis.SelectionChanged += (_, __) => verticalCut = axis.SelectedIndex == 1;
                    options.Add(axis);
                }
                options.Add(UI.Btn("Apply selection", ApplySelection, "check", true), UI.Btn("Auto-adjust", SmartSelection, "aiming"));
                return;
            }
            if (m.Kind == Tool.Pick) { options.Add(UI.Label("Click a pixel. Shift+click samples nearby text.", 12, "Muted")); return; }
            void Stepper(string title, double value, double by, double min, double max, Action<Mark, double> change) {
                void Set(double v) => Modify(o => change(o, UI.Clamp(v, min, max)));
                var n = UI.Input(value.ToString("0.##", CultureInfo.CurrentCulture), 53);
                n.KeyDown += (_, e) => {
                    if (e.Key != Key.Enter)
                        return;
                    e.Handled = true;
                    if (double.TryParse(n.Text, out var number) && !double.IsNaN(number))
                        Set(number);
                };
                var controls = UI.Row(Small("minimize", "Decrease", () => Set(value - by)), n, Small("add", "Increase", () => Set(value + by)));
                options.Add(UI.Dock(UI.Label(title, 12, "Muted"), right: controls));
            }
            void Toggle(string title, bool value, Action<Mark, bool> change) {
                var control = UI.Check(title, value);
                control.Click += (_, __) => UI.Try(() => Modify(o => change(o, control.IsChecked == true)), this);
                options.Add(control);
            }
            void ColorPicker(string label, string value, Action<Mark, string> apply) {
                var button = UI.Btn(label, () => { var color = UI.ChooseColor(value); Modify(o => apply(o, color)); }, "palette");
                button.Background = UI.BrushOf(value);
                button.Foreground = Filters.Luminance(UI.ParseColor(value)) > .45 ? Brushes.Black : Brushes.White;
                options.Add(button);
            }
            if (!m.Filter && m.Kind != Tool.Image && m.Kind != Tool.Spotlight || m.Kind == Tool.Magnify) {
                ColorPicker(m.Color, m.Color, (o, c) => o.Color = c);
                var swatches = UI.Wrap();
                foreach (var color in new[] { "#FF535F", "#FFBD43", "#41DB9F", "#5B9FFF", "#AE8AFF", "#FFFFFF", "#101218" }) {
                    var b = UI.Btn("", () => Modify(o => o.Color = color), tip: color);
                    b.MinHeight = 22;
                    b.Width = 22;
                    b.Height = 22;
                    b.Padding = new Thickness(0);
                    b.Background = UI.BrushOf(color);
                    b.BorderBrush = UI.B(color == m.Color ? "Tint" : "Rim");
                    swatches.Add(b);
                }
                options.Add(swatches);
            }
            if (m.Kind != Tool.Redact)
                Stepper("Opacity", m.Opacity * 100, 10, 5, 100, (o, n) => o.Opacity = n / 100);
            if (m.IsPath || m.Kind == Tool.Pen || m.Kind == Tool.Rectangle || m.Kind == Tool.Ellipse || m.Kind == Tool.Blur ||
                m.Kind == Tool.Pixelate || m.Kind == Tool.Magnify || m.Kind == Tool.Balloon || m.Kind == Tool.Step)
                Stepper(m.Filter ? "Strength" : "Stroke", m.Width, 1, 1, 100, (o, n) => o.Width = n);
            if (m.Kind == Tool.Rectangle || m.Kind == Tool.Highlight || m.Kind == Tool.Balloon || m.Kind == Tool.Spotlight)
                Stepper("Radius", m.Radius, 2, 0, 512, (o, n) => o.Radius = n);
            if (m.Kind == Tool.Rectangle || m.Kind == Tool.Ellipse || m.Kind == Tool.Text)
                Toggle("Filled", m.Filled, (o, v) => o.Filled = v);
            if (m.Filled || m.Kind == Tool.Balloon)
                ColorPicker("Fill color", m.Fill, (o, v) => o.Fill = v);
            if (m.Kind == Tool.Erase || m.Kind == Tool.Blur || m.Kind == Tool.Pixelate)
                Toggle("Only detected text", m.TextOnly, (o, v) => o.TextOnly = v);
            if (m.Kind == Tool.Magnify)
                Stepper("Zoom", m.Zoom, .5, 1, 16, (o, n) => o.Zoom = n);
            if (m.Kind == Tool.Arrow || m.Kind == Tool.Line)
                Stepper("Curve", m.Bend, 12, -2000, 2000, (o, n) => o.Bend = n);
            if (m.Kind == Tool.Arrow)
                Toggle("Double arrow", m.DoubleArrow, (o, v) => o.DoubleArrow = v);
            if (m.Kind == Tool.Rectangle || m.Kind == Tool.Ellipse || m.Kind == Tool.Arrow)
                Toggle("Hand drawn", m.Sketch, (o, v) => o.Sketch = v);
            if (m.Kind == Tool.Step && Selected != null)
                Stepper("Number", m.Number, 1, 1, 999, (o, n) => o.Number = (int)n);
            if (m.IsText || m.Kind == Tool.Step || m.Kind == Tool.Cursor || m.Kind == Tool.Measure)
                Stepper("Size", m.Size, 2, 5, 600, (o, n) => o.Size = n);
            if (m.IsText) {
                if (Selected != null)
                    options.Add(UI.Btn("Edit text", ChangeText, "edit"));
                if (m.Kind != Tool.Emoji) {
                    var fonts = new[] { "Segoe UI", "Arial", "Georgia", "Consolas", "Calibri", "Verdana", "Times New Roman" };
                    var list = UI.Choice(fonts, Array.IndexOf(fonts, m.Font));
                    list.SelectionChanged += (_, __) => Modify(o => o.Font = (string)list.SelectedItem);
                    options.Add(list);
                    Toggle("Bold", m.Bold, (o, v) => o.Bold = v);
                    Toggle("Italic", m.Italic, (o, v) => o.Italic = v);
                    Toggle("Underline", m.Underline, (o, v) => o.Underline = v);
                }
            }
            if (m.Kind == Tool.Redact)
                options.Add(UI.Label("Solid cover. Editable history retains the original image.", 12, "Muted"));
            if (m.Kind == Tool.Blur || m.Kind == Tool.Pixelate)
                options.Add(UI.Label("Use solid redaction for sensitive details.", 12, "Muted"));
        }
    }
}
