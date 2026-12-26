using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    sealed partial class Editor {
        Mark copied;
        uint copySequence;
        void Menu(params (string label, Action invoke)[] actions) {
            var menu = new ContextMenu();
            foreach (var action in actions) {
                if (action.label == null) {
                    if (menu.Items.Count > 0 && !(menu.Items[menu.Items.Count - 1] is Separator))
                        menu.Items.Add(new Separator());
                    continue;
                }
                var item = new MenuItem { Header = action.label, Padding = new Thickness(8, 4, 10, 4) };
                item.Click += (_, __) => UI.Try(action.invoke, this);
                menu.Items.Add(item);
            }
            menu.PlacementTarget = this;
            menu.Placement = PlacementMode.MousePoint;
            menu.IsOpen = true;
        }
        void FileMenu() => Menu(
            ("New canvas...", () => Workspace.Blank(prefs, this)),
            ("Open image...", () => Workspace.Open(prefs, UI.Open(this, OpenFilter), this)),
            ("Open clipboard", () => Workspace.Edit(prefs, new Document(Raster.ClipboardImage()), this)),
            ("Capture history...", () => Workspace.Browse(prefs, this)),
            (Tabbed ? "Older capture     Alt+Left" : null, Tabbed ? () => NavigateHistory(false) : null),
            (Tabbed ? "Newer capture     Alt+Right" : null, Tabbed ? () => NavigateHistory(true) : null),
            (null, null), ("Add image...", () => AddFile(null)), ("Add capture", AddCapture),
            ("Image effects preset...", () => {
                var recipe = EffectPresets.Choose(this, prefs, Doc.Source);
                if (recipe != null)
                    Edit(d => { d.Flatten(); d.Source = recipe.Apply(d.Source); }, true);
            }
        ),
            ("Extend canvas...", ExtendCanvas), ("Flip horizontally", () => Flip(true)), ("Flip vertically", () => Flip(false)),
            ("Flatten layers", () => Edit(d => d.Flatten())),
            (null, null), ("Recognize text", () => Read(false)), ("Scan QR code", () => Read(true)),
            ("Analyze colors", Analyze), ("Remove background...", RemoveBackground),
            (null, null), ("Save", () => Save(false)), ("Save as...", () => Save(true)),
            ("Save editable project...", ProjectSave),
            ("Save editable copy to history", SaveHistory),
            ("Before / after GIF...", () => Media.BeforeAfter(this, Doc.Source, surface.Preview, prefs)),
            ("Print...", () => Raster.Print(surface.Preview)), ("Capture settings...", Preferences.Open),
            ("Customize toolbar and keys...", CustomizeToolbar), ("Keyboard shortcuts", Help), ("Close", Close));

        internal void Context() => Menu(
            ("Copy image", Copy), ("Copy selection", CopySelection), ("Paste", Paste), ("Duplicate layer", Duplicate),
            ("Delete layer", () => Delete()), ("Bring to front", () => Reorder(Doc.Marks.Count - 1)),
            ("Send to back", () => Reorder(0)), ("Flatten", () => Edit(d => d.Flatten())),
            (null, null), ("Undo", () => Undo(false)), ("Redo", () => Undo(true)), ("Save as...", () => Save(true)), ("Pin", PinImage));

        void SaveHistory() {
            HistoryFile = History.Save(Doc, prefs.HistoryLimit, HistoryFile);
            dirty = false;
            Notify("Editable copy saved to local history.");
        }
        void Save(bool ask) {
            string file = ask ? Store.SaveAs(this, surface.Preview, prefs) : Store.Save(surface.Preview, prefs);
            dirty = false;
            Notify("Saved " + file);
        }
        void Copy() {
            Raster.Copy(surface.Preview);
            dirty = false;
            Notify("Image copied.");
            if (prefs.CloseOnCopy)
                Close();
        }
        void CopySelection() {
            if (!surface.Selection.IsEmpty) {
                Raster.Copy(Raster.Crop(Doc.Render(false), Doc.Region(surface.Selection)));
                Notify("Selection copied.");
                return;
            }
            if (Selected == null) { Copy(); return; }
            copied = Selected.Clone();
            Rect region = copied.Bounds;
            region.Inflate(Math.Ceiling(copied.Width + 1), Math.Ceiling(copied.Width + 1));
            Raster.Copy(Raster.Crop(Doc.Render(false), Doc.Region(region)));
            copySequence = Native.GetClipboardSequenceNumber();
            Notify("Layer copied. Paste here to duplicate it.");
        }
        void Paste() {
            if (copied != null && copySequence == Native.GetClipboardSequenceNumber()) {
                var m = copied.Clone();
                m.Move(12, 12);
                Put(m);
                return;
            }
            if (ClipboardAccess.Retry(Clipboard.ContainsImage) || ClipboardAccess.Retry(Clipboard.ContainsFileDropList) || ClipboardAccess.Retry(() => Clipboard.ContainsData("PNG"))) {
                AddImage(Raster.ClipboardImage(), null);
                return;
            }
            if (ClipboardAccess.Retry(Clipboard.ContainsText)) {
                var mark = NewMark(Tool.Text);
                mark.Text = ClipboardAccess.Retry(Clipboard.GetText);
                mark.Set(new Point(10, 10), new Point(Math.Max(30, Doc.W - 10), Math.Min(Math.Max(Doc.H, 64), 160)));
                Put(mark);
            }
        }
        void PinImage() => Pins.Show(surface.Preview, prefs);
        void Finish() {
            if (!surface.Selection.IsEmpty) { ApplySelection(); return; }
            if (complete != null) {
                complete(Doc);
                finished = true;
                Close();
            } else
                Copy();
        }
        void AddCapture() {
            Native.Cloak(this, true);
            CaptureFrame frame;
            try { frame = Capture.Select(); } finally { Native.Cloak(this, false); Activate(); }
            AddImage(frame.Image, null);
        }
        internal void AddFile(Point? point) => AddImage(Raster.Load(UI.Open(this)), point);
        internal void AddImage(BitmapSource image, Point? point) {
            var mark = NewMark(Tool.Image);
            mark.Asset = image;
            var p = point ?? new Point(Math.Max(0, (Doc.W - image.PixelWidth) / 2), Math.Max(0, (Doc.H - image.PixelHeight) / 2));
            var end = p + new Vector(image.PixelWidth, image.PixelHeight);
            mark.Set(p, end);
            int right = Math.Max(0, (int)Math.Ceiling(end.X) - Doc.W), bottom = Math.Max(0, (int)Math.Ceiling(end.Y) - Doc.H);
            if (right > 6000 || bottom > 6000) {
                double scale = Math.Min((Doc.W + 6000 - p.X) / image.PixelWidth, (Doc.H + 6000 - p.Y) / image.PixelHeight);
                end = p + new Vector(Math.Floor(image.PixelWidth * scale), Math.Floor(image.PixelHeight * scale));
                mark.Set(p, end);
                right = Math.Max(0, (int)end.X - Doc.W);
                bottom = Math.Max(0, (int)end.Y - Doc.H);
            }
            Use(Tool.Select);
            Edit(d => { if (right + bottom > 0) d.Extend(0, 0, right, bottom); d.Marks.Add(mark); }, right + bottom > 0);
            Select(Doc.Marks.Count - 1);
        }
        internal void SmartSelection() {
            if (surface.Selection.IsEmpty)
                return;
            var area = Doc.Region(surface.Selection);
            var r = Filters.Content(Raster.Crop(Doc.Source, area), 16);
            surface.Selection = new Rect(area.X + r.X, area.Y + r.Y, r.Width, r.Height);
            surface.InvalidateVisual();
        }
        internal void ApplySelection() {
            if (surface.Selection.IsEmpty) { Notify("Drag an area first."); return; }
            Rect bounds = surface.Selection;
            if (ActiveTool == Tool.Cut)
                Edit(d => d.Cut(bounds, verticalCut), true);
            else
                Edit(d => d.Crop(bounds), true);
            Use(Tool.Select);
        }
        void SelectionMark(Tool kind) {
            var m = NewMark(kind);
            m.Set(surface.Selection.TopLeft, surface.Selection.BottomRight);
            Use(Tool.Select);
            Put(m);
        }
        void ResizeImage() {
            var width = UI.Input(Doc.W.ToString());
            var height = UI.Input(Doc.H.ToString());
            var link = UI.Check("Keep aspect ratio", true);
            bool syncing = false;
            void Sync(TextBox first, TextBox second, double ratio) {
                if (syncing || link.IsChecked != true || !int.TryParse(first.Text, out var n) || n < 1 || n > 65535)
                    return;
                syncing = true;
                second.Text = Math.Max(1, Math.Round(n * ratio)).ToString();
                syncing = false;
            }
            width.TextChanged += (_, __) => Sync(width, height, (double)Doc.H / Doc.W);
            height.TextChanged += (_, __) => Sync(height, width, (double)Doc.W / Doc.H);
            UI.Form(this, "Resize image", UI.Col(UI.Field("Width in pixels", width), UI.Field("Height in pixels", height), link),
                "Resize", () => Edit(d => d.Resize(UI.Number(width, 1, 65535), UI.Number(height, 1, 65535)), true), height: 305);
        }
        void ExtendCanvas() {
            var left = UI.Input("48");
            var top = UI.Input("48");
            var right = UI.Input("48");
            var bottom = UI.Input("48");
            UI.Form(this, "Extend canvas", UI.Col(UI.Field("Left", left), UI.Field("Top", top), UI.Field("Right", right), UI.Field("Bottom", bottom)),
                "Extend", () => Edit(d => d.Extend(UI.Number(left, 0, 6000), UI.Number(top, 0, 6000), UI.Number(right, 0, 6000), UI.Number(bottom, 0, 6000)), true), height: 340);
        }
        void Flip(bool horizontal) => Edit(d => { d.Flatten(); d.Source = Raster.Flip(d.Source, horizontal); });
        internal void Effects() {
            var effect = UI.Choice(Filters.Names, 1);
            var strength = new Slider { Minimum = -100, Maximum = 100, Value = 25, TickFrequency = 1, IsSnapToTickEnabled = true, Margin = new Thickness(6) };
            var amount = UI.Label("25", 13, "Tint");
            var thumb = Raster.Fit(Doc.Source, 440);
            var preview = new Image { Height = 240, Stretch = Stretch.Uniform, Source = Filters.Apply(thumb, Filters.Names[1], 25) };
            void Preview() {
                amount.Text = strength.Value.ToString("0");
                preview.Source = Filters.Apply(thumb, (string)effect.SelectedItem, (int)strength.Value);
            }
            effect.SelectionChanged += (_, __) => Preview();
            strength.ValueChanged += (_, __) => Preview();
            UI.Form(this, "Image effects", UI.Col(preview, effect, UI.Dock(strength, right: amount),
                UI.Label("Effects change the base image. Flatten first to include annotations.", 12, "Muted")),
                "Apply", () => Edit(d => {
                    string chosen = (string)effect.SelectedItem;
                    if (chosen == "Trim borders") {
                        var area = Filters.Content(d.Source, Math.Abs((int)strength.Value));
                        d.Crop(new Rect(area.X, area.Y, area.Width, area.Height));
                    } else
                        d.Source = Filters.Apply(d.Source, chosen, (int)strength.Value);
                }, true), height: 534);
        }
        internal void BackdropDialog() {
            var style = Doc.Background.Clone();
            if (style.Mode == 0)
                style.Mode = 3;
            var thumb = Raster.Fit(Doc.Render(false), 480);
            var preview = new Image { Height = 180, Stretch = Stretch.Uniform };
            var mode = UI.Choice(new[] { "None", "Transparent", "Solid color", "Gradient", "Image" }, style.Mode);
            var ratio = UI.Choice(new[] { "Automatic", "Square", "16 : 9", "4 : 3", "9 : 16", "3 : 2" }, style.Ratio);
            var padding = UI.Input(style.Padding.ToString());
            var radius = UI.Input(style.Radius.ToString());
            var shadow = UI.Input(style.Shadow.ToString());
            var margin = UI.Input(style.Margin.ToString());
            var angle = UI.Input(style.Angle.ToString());
            void Read() {
                style.Mode = mode.SelectedIndex;
                style.Ratio = ratio.SelectedIndex;
                style.Padding = UI.Number(padding, 0, 3000);
                style.Margin = UI.Number(margin, 0, 3000);
                style.Radius = UI.Number(radius, 0, 3000);
                style.Shadow = UI.Number(shadow, 0, 160);
                style.Angle = UI.Number(angle, 0, 360);
            }
            void Preview() {
                Read();
                var small = style.Clone();
                double f = (double)thumb.PixelWidth / Doc.W;
                small.Padding = (int)Math.Round(style.Padding * f);
                small.Margin = (int)Math.Round(style.Margin * f);
                small.Shadow = (int)Math.Round(style.Shadow * f);
                small.Radius = (int)Math.Round(style.Radius * f);
                preview.Source = style.Mode == 0 ? thumb : Renderer.Frame(thumb, small);
            }
            var start = UI.Btn("", () => { });
            var end = UI.Btn("", () => { });
            void Colors() { start.Background = UI.BrushOf(style.Start); end.Background = UI.BrushOf(style.End); }
            start = UI.Btn("Start", () => { style.Start = UI.ChooseColor(style.Start); Colors(); Preview(); }, "palette");
            end = UI.Btn("End", () => { style.End = UI.ChooseColor(style.End); Colors(); Preview(); }, "palette");
            Colors();
            var image = UI.Btn("Image", () => { style.Image = Raster.Load(UI.Open()); mode.SelectedIndex = 4; Preview(); }, "pic");
            Preview();
            mode.SelectionChanged += (_, __) => UI.Try(Preview, this);
            ratio.SelectionChanged += (_, __) => UI.Try(Preview, this);
            foreach (var field in new[] { padding, margin, shadow, angle, radius })
                field.LostKeyboardFocus += (_, __) => { if (int.TryParse(field.Text, out int ignored)) UI.Try(Preview, this); };
            var body = UI.Col(preview, UI.Field("Background", mode), UI.Wrap(start, end, image), UI.Field("Angle", angle),
                UI.Field("Padding", padding), UI.Field("Corner radius", radius), UI.Field("Shadow", shadow),
                UI.Field("Outer margin", margin), UI.Field("Aspect ratio", ratio));
            UI.Form(this, "Backdrop", body, "Apply", () => {
                Read();
                if (style.Mode == 4 && style.Image == null)
                    throw new ArgumentException("Choose a background image.");
                Edit(d => d.Background = style, true);
            }, height: 680);
        }
        internal void RemoveBackground() {
            var tolerance = UI.Input("18");
            var model = UI.Input(prefs.OnnxPath);
            var device = UI.Choice(new[] { "Automatic", "CPU", "DirectX GPU" });
            var useAI = UI.Check("Use a local ONNX segmentation model", !string.IsNullOrEmpty(model.Text));
            var controls = UI.Col(UI.Label("Remove connected edge colors or use an installed foreground model.", 13, "Muted"),
                UI.Field("Color tolerance", tolerance), useAI, UI.Dock(model, right: UI.Btn("Browse", () => {
                    model.Text = UI.Open(null, "ONNX model|*.onnx");
                    useAI.IsChecked = true;
                })), UI.Field("Device", device));
            UI.Form(this, "Remove background", controls, "Remove", () => {
                if (useAI.IsChecked == true) {
                    string file = model.Text;
                    var output = Segmentation.Remove(Doc.Source, file, device.SelectedIndex);
                    Edit(d => d.Source = output);
                    prefs.OnnxPath = file;
                } else
                    Edit(d => d.Source = Filters.Apply(d.Source, "Remove edge color", UI.Number(tolerance, 0, 100)));
            }, height: 370);
        }
        internal void Pick(Point p, bool text) {
            var src = Doc.Render(false);
            int x = UI.Clamp((int)p.X, 0, Doc.W - 1), y = UI.Clamp((int)p.Y, 0, Doc.H - 1);
            var color = text ? Filters.TextColor(Raster.Crop(src, Doc.Region(new Rect(x - 8, y - 8, 17, 17)))) : Filters.Sample(src, x, y);
            string value = DataTools.ColorValue(color, prefs.ColorFormat);
            ClipboardAccess.SetText(value);
            Notify(value + " copied");
        }
        void Read(bool qr) {
            var src = Doc.Render(false);
            if (!surface.Selection.IsEmpty)
                src = Raster.Crop(src, Doc.Region(surface.Selection));
            if (!qr) { OcrReview.Show(src, prefs, this); return; }
            string value = Recognition.QR(src);
            if (value.Length == 0) { Notify("No QR code found."); return; }
            UI.Report(this, "QR code", value);
        }
        void Analyze() => ImageTools.Analyze(surface.Preview, this);
        void Help() => UI.Report(this, "Keyboard shortcuts", string.Join(Environment.NewLine, Tools.Select(t => $"{ShortcutFor(t.tool)}     {t.title}")) +
            "\n\nEnter    Apply selection or finish\nEsc    Cancel, deselect or close\nCtrl+Z / Y    Undo / redo\nCtrl+D    Duplicate\nCtrl+X / C / V    Cut, copy, paste\nCtrl+Shift+C    Copy image\nCtrl+S    Save a copy\nCtrl+Shift+S    Save as\nCtrl+P    Pin\nCtrl+Shift+P    Print\nCtrl+Shift+F    Flatten layers\nCtrl+1 / 0 / 2    Fit, actual size, zoom to selection\nQ / W    Inspect opposite corners of the selection\nA / B / C    Adjust, blur or average a selection\nTab / Shift+Tab    Copy pixel or text color\nArrows    Nudge or measure gaps\nCtrl+arrows    Resize\nShift    Use 10 px steps, draw squares, snap angles\nCtrl+click    Measure a uniform object\nAlt+Left / Right    Older or newer history entry\nHome / End    Front / back\nPage Up / Down    Change layer order");
    }
}
