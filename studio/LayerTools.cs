using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    sealed partial class Editor {
        const string ProjectFilter = "Picarina project|*.picarina";
        internal const string OpenFilter = "Pictures and editable projects|*.picarina;*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tiff;*.tif;*.webp;*.ico;*.jxl;*.avif;*.svg;*.heic|All files|*.*";
        BitmapSource mask;
        string nextStroke, nextClick;
        int tolerance = 26;
        internal bool MaskActive => mask != null;
        internal BitmapSource SelectionOverlay { get; private set; }
        internal BitmapSource Mask => mask;
        static string LayerName(Mark m) => !string.IsNullOrEmpty(m.Style.Name) ? m.Style.Name :
            m.Style.Adjustment ? m.Style.Effect : TitleOf(m.Kind) + (m.Kind == Tool.Step ? " " + m.Number : "");

        internal void SetMask(BitmapSource selection, bool combine = false) {
            if (selection != null && combine && (Keyboard.Modifiers & (ModifierKeys.Shift | ModifierKeys.Control)) != 0)
                selection = Masks.Combine(mask, selection, Keyboard.Modifiers.HasFlag(ModifierKeys.Control));
            mask = selection;
            SelectionOverlay = selection == null ? null : Masks.Visible(selection);
            surface.Selection = Rect.Empty;
            surface.InvalidateVisual();
            if (selection != null)
                Notify("Selected in blue. Use Layers to adjust, fill or mask. Esc clears the selection.");
        }
        BitmapSource Selection(bool required = false) {
            if (!surface.Selection.IsEmpty)
                return Masks.Rectangle(Doc, surface.Selection);
            if (mask != null)
                return mask;
            if (required)
                throw new InvalidOperationException("Drag a rectangle or choose a selection tool from Layers first.");
            return null;
        }

        void StartSelection(string command) {
            if (command == "Lasso" || command == "Selection brush") {
                Use(Tool.Pen);
                nextStroke = command;
                Notify("Drag to select. Hold Shift to add or Ctrl to subtract when you release.");
            } else {
                var field = UI.Input(tolerance.ToString());
                if (!UI.Form(this, command, UI.Field("Tolerance", field), "Pick a pixel", () => tolerance = UI.Number(field, 0, 255), height: 220))
                    return;
                Use(Tool.Select);
                nextClick = command;
                Notify("Click a source color. Hold Shift to add or Ctrl to subtract.");
            }
        }
        internal bool MaskClick(Point p) {
            if (nextClick == null)
                return false;
            SetMask(Masks.Wand(Doc.Render(false), p, tolerance, nextClick == "Magic wand"), true);
            return true;
        }
        internal bool MaskStroke(Mark stroke) {
            if (nextStroke == null || stroke.Kind != Tool.Pen)
                return false;
            if (stroke.Points.Count >= 4)
                SetMask(Masks.Path(Doc, stroke.Points, nextStroke == "Selection brush", stroke.Width), true);
            return true;
        }
        void SelectionMenu() => Menu(
            ("Rectangle", () => Use(Tool.Select)), ("Ellipse from rectangle", () => {
                if (surface.Selection.IsEmpty)
                    throw new InvalidOperationException("Drag a selection rectangle first.");
                SetMask(Masks.Rectangle(Doc, surface.Selection, true));
            }
        ), ("Single row", () => SetMask(Masks.Rectangle(Doc, new Rect(0, UI.Clamp((int)surface.Last.Y, 0, Doc.H - 1), Doc.W, 1)))),
            ("Single column", () => SetMask(Masks.Rectangle(Doc, new Rect(UI.Clamp((int)surface.Last.X, 0, Doc.W - 1), 0, 1, Doc.H)))),
            ("Lasso", () => StartSelection("Lasso")), ("Selection brush", () => StartSelection("Selection brush")),
            ("Magic wand", () => StartSelection("Magic wand")), ("Color range", () => StartSelection("Color range")),
            ("Select foreground", () => {
                var fg = string.IsNullOrEmpty(prefs.OnnxPath) ? Filters.Apply(Doc.Source, "Remove edge color", tolerance) :
                    Segmentation.Remove(Doc.Source, prefs.OnnxPath, 0);
                SetMask(fg);
            }
        ),
            (null, null), ("Invert", () => SetMask(Masks.Change(Selection(true), "Invert"))),
            ("Modify selection...", ModifyMask),
            ("Save selection...", () => Store.Write(UI.Save(this, "Selection", "PNG mask|*.png"), Raster.Encode(Selection(true), ".png"))),
            ("Load selection...", () => {
                var src = Raster.Scale(Raster.Load(UI.Open(this)), Doc.W, Doc.H);
                var bytes = Raster.Pixels(src);
                bool alpha = false;
                for (int i = 3; i < bytes.Length; i += 4)
                    if (bytes[i] < 255) { alpha = true; break; }
                SetMask(alpha ? src : Masks.Grayscale(src));
            }
        ),
            ("Deselect", () => { SetMask(null); Use(Tool.Select); }
        ));
        void ModifyMask() {
            var current = Selection(true);
            var method = UI.Choice(new[] { "Expand", "Contract", "Border", "Feather" });
            var size = UI.Input("5");
            UI.Form(this, "Modify selection", UI.Col(UI.Field("Operation", method), UI.Field("Radius", size)), "Apply",
                () => SetMask(Masks.Change(current, (string)method.SelectedItem, UI.Number(size, 1, 100))), height: 244);
        }

        void LayerSettings() {
            if (Selected == null) { Notify("Select a layer first."); return; }
            var mark = Selected;
            var style = mark.Style.Clone();
            var name = UI.Input(LayerName(mark));
            var group = UI.Input(style.Group);
            if (mark.Kind == Tool.Redact) {
                var lockCover = UI.Check("Lock position and contents", style.Locked);
                var moveTogether = UI.Check("Move layers in this group together", style.Linked);
                var hideCover = UI.Check("Hide this cover and reveal the pixels beneath", style.Hidden);
                UI.Form(this, "Solid redaction", UI.Col(
                    UI.Label("A visible redaction is always opaque. Filters and masks are disabled.", 12, "Muted"),
                    UI.Field("Layer name", name), UI.Field("Group", group), moveTogether, lockCover, hideCover), "Apply", () => {
                        Edit(d => {
                            var m = d.Marks[selected];
                            m.Style = new LayerStyle {
                                Name = name.Text.Trim(),
                                Group = group.Text.Trim(),
                                Hidden = hideCover.IsChecked == true,
                                Locked = lockCover.IsChecked == true,
                                Linked = moveTogether.IsChecked == true
                            };
                            m.Mask = null;
                        });
                    }, width: 530, height: 372);
                return;
            }
            var mode = UI.Choice(LayerRenderer.Blends, Array.IndexOf(LayerRenderer.Blends, style.Blend));
            var hidden = UI.Check("Hide layer", style.Hidden);
            var locked = UI.Check("Lock position and contents", style.Locked);
            var link = UI.Check("Move layers in this group together", style.Linked);
            var clip = UI.Check("Clip to the layer below", style.Clip);
            var invert = UI.Check("Invert layer mask", style.InvertMask);
            var overlay = UI.Check("Color overlay", style.UseOverlay);
            var effect = UI.Choice(Filters.Names.Where(n => n != "Trim borders"), Array.IndexOf(Filters.Names, style.Effect));
            var amount = UI.Input(style.Amount.ToString());
            var shadow = UI.Input(style.Shadow.ToString());
            var glow = UI.Input(style.Glow.ToString());
            var inner = UI.Input(style.InnerShadow.ToString());
            var stroke = UI.Input(style.Outline.ToString());
            var color = UI.Input(style.Overlay);
            var layerMask = mark.Mask;
            var maskLabel = UI.Label(layerMask == null ? "No mask" : "Layer mask active", 12, "Tint");
            var controls = UI.Col(UI.Field("Layer name", name), UI.Field("Group", group), link, locked, hidden,
                UI.Field("Blend mode", mode), clip, UI.Heading("Editable filter"),
                UI.Field("Effect", effect), UI.Field("Strength", amount), UI.Heading("Layer style"),
                UI.Field("Drop shadow", shadow), UI.Field("Inner shadow", inner), UI.Field("Outer glow", glow),
                UI.Field("Stroke", stroke), overlay, UI.Field("Style color", UI.Dock(color, right: UI.Btn("Choose", () => color.Text = UI.ChooseColor(color.Text)))),
                UI.Heading("Mask"), maskLabel, UI.Wrap(
                    UI.Btn("From selection", () => { layerMask = Masks.FitLayer(Selection(true), mark.Bounds); maskLabel.Text = "Selection mask"; }),
                    UI.Btn("From image", () => { layerMask = Masks.Grayscale(Raster.Load(UI.Open())); maskLabel.Text = "Image mask"; }),
                    UI.Btn("Remove", () => { layerMask = null; maskLabel.Text = "No mask"; })), invert);
            UI.Form(this, "Layer properties", controls, "Apply", () => {
                style.Name = name.Text.Trim();
                style.Group = group.Text.Trim();
                style.Hidden = hidden.IsChecked == true;
                style.Locked = locked.IsChecked == true;
                style.Linked = link.IsChecked == true;
                style.Clip = clip.IsChecked == true;
                style.InvertMask = invert.IsChecked == true;
                style.UseOverlay = overlay.IsChecked == true;
                style.Blend = (string)mode.SelectedItem;
                style.Effect = (string)effect.SelectedItem;
                style.Amount = UI.Number(amount, -100, 100);
                style.Shadow = UI.Number(shadow, 0, 100);
                style.InnerShadow = UI.Number(inner, 0, 100);
                style.Glow = UI.Number(glow, 0, 100);
                style.Outline = UI.Number(stroke, 0, 100);
                style.Overlay = UI.Hex(UI.ParseColor(color.Text));
                Edit(d => { d.Marks[selected].Style = style; d.Marks[selected].Mask = layerMask; });
                SetMask(null);
            }, width: 550, height: 748);
        }
        void GroupAction(string command) {
            if (Selected == null || string.IsNullOrEmpty(Selected.Style.Group))
                throw new InvalidOperationException("Enter a group name in Layer properties first.");
            string group = Selected.Style.Group;
            bool hide = !Selected.Style.Hidden, locked = !Selected.Style.Locked;
            Edit(d => {
                var members = d.Marks.Where(m => m.Style.Group == group).ToArray();
                foreach (var m in members)
                    switch (command) {
                        case "hide":
                            m.Style.Hidden = hide;
                            break;
                        case "lock":
                            m.Style.Locked = locked;
                            break;
                        case "center":
                            if (!m.Style.Locked)
                                m.Move((d.W - m.Bounds.Width) / 2 - m.Bounds.X, (d.H - m.Bounds.Height) / 2 - m.Bounds.Y);
                            break;
                        case "ungroup":
                            m.Style.Group = "";
                            m.Style.Linked = false;
                            break;
                    }
            });
        }
        void Adjustment() {
            var filter = UI.Choice(Filters.Names.Where(n => n != "Trim borders"), 1);
            var strength = UI.Input("20");
            var layer = NewMark(Tool.Image);
            layer.Set(new Point(), new Point(Doc.W, Doc.H));
            layer.Mask = Selection();
            UI.Form(this, "Adjustment layer", UI.Col(UI.Label("Applies to the visible layers below it. Any active selection becomes the layer mask.", 12, "Muted"),
                UI.Field("Effect", filter), UI.Field("Strength", strength)), "Create", () => {
                    layer.Style.Adjustment = true;
                    layer.Style.Effect = (string)filter.SelectedItem;
                    layer.Style.Amount = UI.Number(strength, -100, 100);
                    Put(layer);
                    SetMask(null);
                }, height: 294);
        }
        void FillLayer() {
            var kind = UI.Choice(new[] { "Solid", "Gradient", "Pattern" });
            string first = prefs.Color, second = "#4785E8";
            var start = UI.Btn("Start color", () => first = UI.ChooseColor(first), "palette");
            var end = UI.Btn("End color", () => second = UI.ChooseColor(second), "palette");
            var angle = UI.Input("45");
            var tile = UI.Input("100");
            if (!UI.Form(this, "Fill layer", UI.Col(kind, UI.Wrap(start, end), UI.Field("Gradient angle", angle),
                UI.Field("Pattern scale (%)", tile)), "Create", height: 333))
                return;
            Brush brush;
            if (kind.SelectedIndex == 0)
                brush = UI.BrushOf(first);
            else if (kind.SelectedIndex == 1)
                brush = new LinearGradientBrush(UI.ParseColor(first), UI.ParseColor(second), UI.Number(angle, 0, 360));
            else {
                var pattern = Raster.Load(UI.Open(this));
                double by = UI.Number(tile, 1, 1000) / 100.0;
                brush = new ImageBrush(pattern) {
                    TileMode = TileMode.Tile,
                    ViewportUnits = BrushMappingMode.Absolute,
                    Viewport = new Rect(0, 0, pattern.PixelWidth * by, pattern.PixelHeight * by)
                };
            }
            var mark = NewMark(Tool.Image);
            mark.Set(new Point(), new Point(Doc.W, Doc.H));
            mark.Asset = Raster.Draw(Doc.W, Doc.H, dc => dc.DrawRectangle(brush, null, Doc.Bounds));
            mark.Mask = Selection();
            mark.Style.Name = (string)kind.SelectedItem + " fill";
            Put(mark);
            SetMask(null);
        }
        void MergeDown() {
            if (Selected == null || Selected.Style.Locked)
                return;
            if (selected == 0) {
                Edit(d => { d.Source = new Document(d.Source) { Marks = new List<Mark> { d.Marks[0] } }.Render(false); d.Marks.RemoveAt(0); });
                Select(-1);
                return;
            }
            if (Doc.Marks[selected - 1].Style.Locked)
                return;
            int index = selected;
            Edit(d => {
                var part = new Document(Raster.Solid(d.W, d.H, Colors.Transparent)) { Marks = d.Marks.GetRange(index - 1, 2) };
                var combined = new Mark { Kind = Tool.Image, EndX = d.W, EndY = d.H, Asset = part.Render(false) };
                combined.Style.Name = "Merged layer";
                d.Marks.RemoveRange(index - 1, 2);
                d.Marks.Insert(index - 1, combined);
            });
            Select(index - 1);
        }
        void ExportLayers() {
            if (MessageBox.Show(this, "This exports the unedited base image and every layer as separate PNG files, including hidden content and pixels under redactions. Continue?",
                "Export original pixels?", MessageBoxButton.YesNo, MessageBoxImage.Warning, MessageBoxResult.No) != MessageBoxResult.Yes)
                return;
            string folder = UI.Folder(prefs.Folder);
            int i = 0;
            Store.Unique(folder, "000 Base", ".png", Raster.Encode(Doc.Source, ".png"));
            BitmapSource last = Doc.Source;
            foreach (var m in Doc.Marks) {
                var layer = LayerRenderer.Layer(Doc, m, Doc.Source, last);
                string name = (++i).ToString("000") + " " + Store.Name(LayerName(m), Doc.W, Doc.H);
                Store.Unique(folder, name, ".png", Raster.Encode(layer, ".png"));
                last = layer;
            }
            Notify($"Exported {i + 1} layers, including the original image.");
        }
        void ProjectSave() {
            string path = UI.Save(this, "Project", ProjectFilter, prefs.Folder);
            if (Doc.Marks.Any(m => m.Kind == Tool.Redact || m.Filter || m.Style.Hidden || m.Mask != null) &&
                MessageBox.Show(this, "This editable project includes source pixels under redactions, masks and hidden layers. Use Save as to export only the rendered image. Save the project?",
                    "Picarina", MessageBoxButton.YesNo, MessageBoxImage.Warning, MessageBoxResult.No) != MessageBoxResult.Yes)
                return;
            Store.Write(path, History.Project(Doc));
            dirty = false;
            Notify("Editable project saved.");
        }
        void LayersMenu() => Menu(
            ("Open project...", () => Workspace.Open(prefs, UI.Open(this, ProjectFilter), this)),
            ("Save editable project...", ProjectSave),
            ("Export individual layers...", ExportLayers),
            (null, null), ("Selection tools...", SelectionMenu),
            ("Fill layer...", FillLayer), ("Adjustment layer...", Adjustment), ("Layer properties and masks...", LayerSettings),
            ("Merge down", MergeDown),
            ("Group actions...", () => Menu(("Show or hide group", () => GroupAction("hide")), ("Lock or unlock group", () => GroupAction("lock")),
                ("Center group layers", () => GroupAction("center")), ("Ungroup", () => GroupAction("ungroup")))),
            (null, null), ("Remove background...", RemoveBackground), ("Effects...", Effects), ("Flatten layers", () => Edit(d => d.Flatten())));
    }
}
