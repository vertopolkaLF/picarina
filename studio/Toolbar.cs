using System;
using System.Collections.Generic;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;

namespace Picarina.Studio {
    sealed partial class Editor {
        Key ShortcutFor(Tool tool) => prefs.ToolKeys.TryGetValue(tool.ToString(), out string saved) && Enum.TryParse<Key>(saved, out var key)
            ? key : Tools.First(t => t.tool == tool).key;
        IEnumerable<Tool> ToolOrder() => Tools.Select(item => item.tool).OrderBy(t => {
            int index = prefs.ToolOrder.IndexOf(t.ToString());
            return index < 0 ? int.MaxValue : index;
        });
        void BuildRail() {
            rail.Children.Clear();
            buttons.Clear();
            int width = prefs.SingleColumn ? 42 : 84;
            rail.Width = width;
            toolPanel.Width = width + 28;
            foreach (var kind in ToolOrder()) {
                if (kind != Tool.Select && prefs.HiddenTools.Contains(kind.ToString()))
                    continue;
                var item = Tools.First(t => t.tool == kind);
                var key = ShortcutFor(kind);
                var button = Small(item.icon, item.title + (key == Key.None ? "" : "   " + key), () => Use(kind));
                button.Width = 36;
                button.Height = 36;
                button.Background = Brushes.Transparent;
                button.MouseRightButtonUp += (_, e) => { e.Handled = true; UI.Try(CustomizeToolbar, this); };
                rail.Add(button);
                buttons[kind] = button;
            }
            rail.Add(Small("question", "Keyboard shortcuts   F1", Help));
        }
        void CustomizeToolbar() {
            var order = ToolOrder().ToList();
            var choice = order.ToDictionary(t => t, t => ShortcutFor(t));
            var hidden = new HashSet<string>(prefs.HiddenTools);
            var single = UI.Check("Single column", prefs.SingleColumn);
            var initial = UI.Choice(Tools.Select(t => t.title), Array.FindIndex(Tools, t => t.tool.ToString() == prefs.DefaultAction));
            var body = UI.Col();
            var labels = new[] { Key.None }.Concat(Enumerable.Range((int)Key.A, 26).Select(n => (Key)n))
                .Concat(Enumerable.Range((int)Key.D0, 10).Select(n => (Key)n)).ToList();
            void Rebuild() {
                body.Children.Clear();
                foreach (var tool in order) {
                    var item = Tools.First(t => t.tool == tool);
                    var shown = UI.Check(item.title, !hidden.Contains(tool.ToString()));
                    shown.IsEnabled = tool != Tool.Select;
                    shown.Click += (_, __) => { if (shown.IsChecked == true) hidden.Remove(tool.ToString()); else hidden.Add(tool.ToString()); };
                    void Move(int step) {
                        int i = order.IndexOf(tool);
                        int j = UI.Clamp(i + step, 0, order.Count - 1);
                        (order[i], order[j]) = (order[j], order[i]);
                        Rebuild();
                    }
                    FrameworkElement key;
                    if (tool == Tool.Pick || tool == Tool.Pan)
                        key = UI.Label(choice[tool].ToString(), 13, "Tint");
                    else {
                        var select = UI.Choice(labels.Select(k => k.ToString()), labels.IndexOf(choice[tool]), 92);
                        select.SelectionChanged += (_, __) => {
                            if (select.SelectedIndex < 0)
                                return;
                            Key next = labels[select.SelectedIndex];
                            if (next != Key.None)
                                foreach (var t in order)
                                    if (t != tool && choice[t] == next)
                                        choice[t] = choice[tool];
                            choice[tool] = next;
                            Rebuild();
                        };
                        key = select;
                    }
                    body.Add(UI.Dock(shown, right: UI.Row(key, Small("arrow_up", "Move up", () => Move(-1)),
                        Small("arrow_down", "Move down", () => Move(1)))));
                }
            }
            Rebuild();
            void Reset() {
                order = Tools.Select(t => t.tool).ToList();
                choice = Tools.ToDictionary(t => t.tool, t => t.key);
                hidden.Clear();
                single.IsChecked = false;
                initial.SelectedIndex = 0;
                Rebuild();
            }
            if (UI.Form(this, "Toolbar and shortcuts", UI.Col(
                UI.Label("Changing a key swaps it with the previous tool. Hidden tools still respond to their shortcuts.", 12, "Muted"),
                UI.Field("Start with", initial), UI.Dock(single, right: UI.Btn("Reset toolbar", Reset, "restore")), body),
                "Save", width: 552, height: 718)) {
                prefs.ToolOrder = order.Select(t => t.ToString()).ToList();
                prefs.ToolKeys = order.ToDictionary(t => t.ToString(), t => choice[t].ToString());
                prefs.HiddenTools = hidden.ToList();
                prefs.SingleColumn = single.IsChecked == true;
                prefs.DefaultAction = Tools[initial.SelectedIndex].tool.ToString();
                prefs.Save();
                BuildRail();
                Use(Tool.Select);
            }
        }
    }
}
