using System;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;

namespace Picarina.Studio {
    sealed partial class Editor {
        void KeyPress(object sender, KeyEventArgs e) {
            if (Keyboard.FocusedElement is TextBox || Keyboard.FocusedElement is ComboBox)
                return;
            bool ctrl = Keyboard.Modifiers.HasFlag(ModifierKeys.Control);
            bool shift = Keyboard.Modifiers.HasFlag(ModifierKeys.Shift);
            bool alt = Keyboard.Modifiers.HasFlag(ModifierKeys.Alt);
            if (alt && Tabbed && (e.SystemKey == Key.Left || e.SystemKey == Key.Right)) {
                e.Handled = true;
                UI.Try(() => NavigateHistory(e.SystemKey == Key.Right), this);
                return;
            }
            if (alt || e.Key == Key.Space)
                return;
            UI.Try(() => e.Handled = Shortcut(e.Key, ctrl, shift), this);
        }
        internal bool Shortcut(Key key, bool ctrl, bool shift) {
            if (key == Key.F1) { Help(); return true; }
            if (key == Key.Escape) {
                if (surface.Measuring || surface.Draft != null || !surface.Selection.IsEmpty || surface.CloneAt.HasValue)
                    surface.Cancel();
                else if (MaskActive || nextClick != null || nextStroke != null) { SetMask(null); Use(Tool.Select); } else if (Selected != null || ActiveTool != Tool.Select)
                    Use(Tool.Select);
                else
                    Close();
                return true;
            }
            if (key == Key.Tab && ctrl && Tabbed) { SwitchTab(active + (shift ? -1 : 1)); return true; }
            if (key == Key.Tab) { Pick(surface.Last, shift); return true; }
            if (key == Key.Enter) {
                if (surface.Measuring)
                    surface.Imprint();
                else if (ctrl && Selected?.Kind == Tool.Measure)
                    Edit(d => { d.Marks[selected].Kind = Tool.Arrow; d.Marks[selected].DoubleArrow = true; });
                else
                    Finish();
                return true;
            }
            int x = key == Key.Right ? 1 : key == Key.Left ? -1 : 0;
            int y = key == Key.Down ? 1 : key == Key.Up ? -1 : 0;
            int step = shift ? 10 : 1;
            if (x != 0 || y != 0) {
                if (!surface.Selection.IsEmpty) {
                    Rect r = surface.Selection;
                    if (ctrl) { r.Width = Math.Max(1, r.Width + x * step); r.Height = Math.Max(1, r.Height + y * step); } else
                        r.Offset(UI.Clamp(x * step, -r.X, Doc.W - r.Right), UI.Clamp(y * step, -r.Y, Doc.H - r.Bottom));
                    r.Intersect(Doc.Bounds);
                    surface.Selection = r;
                    surface.InvalidateVisual();
                } else if (Selected != null) {
                    if (Selected.Style.Locked)
                        return true;
                    Edit(d => {
                        var m = d.Marks[selected];
                        if (ctrl) {
                            var r = m.Bounds;
                            r.Width = Math.Max(1, r.Width + x * step);
                            r.Height = Math.Max(1, r.Height + y * step);
                            m.Place(r);
                        } else
                            m.Move(x * step, y * step);
                    });
                } else {
                    surface.MeasureAt(surface.Last, x != 0);
                    Notify("Move the pointer to measure. Click or press Enter to add the ruler. Esc cancels.");
                }
                return true;
            }
            if (ctrl) {
                switch (key) {
                    case Key.W when Tabbed:
                        CloseTab(active);
                        return true;
                    case Key.Z:
                        Undo(shift);
                        return true;
                    case Key.Y:
                        Undo(true);
                        return true;
                    case Key.D:
                        Duplicate();
                        return true;
                    case Key.C:
                        if (shift)
                            Copy();
                        else
                            CopySelection();
                        return true;
                    case Key.X:
                        if (Selected != null) { CopySelection(); Delete(); }
                        return true;
                    case Key.V:
                        Paste();
                        return true;
                    case Key.S:
                        Save(shift);
                        return true;
                    case Key.P:
                        if (shift)
                            Raster.Print(surface.Preview);
                        else
                            PinImage();
                        return true;
                    case Key.O:
                        Workspace.Open(prefs, UI.Open(this, OpenFilter), this);
                        return true;
                    case Key.N:
                        Workspace.Blank(prefs, this);
                        return true;
                    case Key.R when !shift:
                        if (Selected?.Sketch == true)
                            Edit(d => d.Marks[selected].Number = Environment.TickCount);
                        else
                            Edit(d => d.Rotate(true), true);
                        return true;
                    case Key.F when shift:
                    case Key.R when shift:
                        Edit(d => d.Flatten());
                        return true;
                    case Key.K:
                        Preferences.Open(prefs, this);
                        return true;
                    case Key.D1:
                        surface.Fit();
                        return true;
                    case Key.D0:
                        surface.ZoomTo(1);
                        return true;
                    case Key.D2:
                        surface.ZoomSelection();
                        return true;
                    case Key.OemPlus:
                    case Key.Add:
                        surface.ZoomTo(surface.Zoom * 1.2);
                        return true;
                    case Key.OemMinus:
                    case Key.Subtract:
                        surface.ZoomTo(surface.Zoom / 1.2);
                        return true;
                }
                return false;
            }
            if (!surface.Selection.IsEmpty) {
                switch (key) {
                    case Key.A:
                        SmartSelection();
                        return true;
                    case Key.B:
                        SelectionMark(Tool.Blur);
                        return true;
                    case Key.P:
                        SelectionMark(Tool.Pixelate);
                        return true;
                    case Key.D:
                        SelectionMark(Tool.Redact);
                        return true;
                    case Key.Q:
                        surface.ZoomSelection(-1);
                        return true;
                    case Key.W:
                        surface.ZoomSelection(1);
                        return true;
                    case Key.C: {
                            var image = Raster.Crop(Doc.Render(false), Doc.Region(surface.Selection));
                            string hex = DataTools.ColorValue(Filters.Average(Raster.Pixels(image)), prefs.ColorFormat);
                            Clipboard.SetText(hex);
                            Notify("Average " + hex + " copied");
                            return true;
                        }
                    case Key.OemOpenBrackets:
                    case Key.OemCloseBrackets: {
                            int by = key == Key.OemOpenBrackets ? -step : step;
                            var r = surface.Selection;
                            if (r.Width + by * 2 > 0 && r.Height + by * 2 > 0)
                                r.Inflate(by, by);
                            r.Intersect(Doc.Bounds);
                            surface.Selection = r;
                            surface.InvalidateVisual();
                            return true;
                        }
                }
            }
            switch (key) {
                case Key.Delete:
                    Delete(shift);
                    return true;
                case Key.Home:
                    Reorder(Doc.Marks.Count - 1);
                    return true;
                case Key.End:
                    Reorder(0);
                    return true;
                case Key.PageUp:
                    Reorder(selected + 1);
                    return true;
                case Key.PageDown:
                    Reorder(selected - 1);
                    return true;
            }
            if (key >= Key.D1 && key <= Key.D9 && Selected?.Kind == Tool.Spotlight) {
                Modify(m => m.Opacity = ((int)key - (int)Key.D0) / 10.0);
                return true;
            }
            foreach (var item in Tools)
                if (ShortcutFor(item.tool) == key) { Use(item.tool); return true; }
            return false;
        }
    }
}
