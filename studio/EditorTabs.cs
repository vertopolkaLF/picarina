using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;

namespace Picarina.Studio {
    sealed partial class Editor {
        sealed class Sheet {
            public Timeline Timeline;
            public string Label, History;
            public bool Dirty;
            public Sheet(Document doc, string label, string history = null) {
                Timeline = new Timeline(doc);
                Label = label;
                History = history;
            }
        }
        readonly List<Sheet> sheets = new List<Sheet>();
        readonly WrapPanel tabs = UI.Wrap();
        int active;
        Timeline timeline => sheets[active].Timeline;
        string HistoryFile { get => sheets[active].History; set => sheets[active].History = value; }
        bool dirty {
            get => sheets[active].Dirty;
            set {
                if (sheets[active].Dirty == value)
                    return;
                sheets[active].Dirty = value;
                RebuildTabs();
            }
        }
        internal bool Tabbed => complete == null;
        internal int TabCount => sheets.Count;
        internal void OpenTab(Document doc, string name = null, string history = null) {
            if (!Tabbed)
                throw new InvalidOperationException("Finish this capture first.");
            sheets.Add(new Sheet(doc, name ?? "Image " + (sheets.Count + 1), history));
            SwitchTab(sheets.Count - 1);
        }
        internal void SwitchTab(int target) {
            if (sheets.Count == 0)
                return;
            active = (target + sheets.Count) % sheets.Count;
            SetMask(null);
            Use(Tool.Select);
            UpdateDocument(true);
            RebuildTabs();
        }
        internal void NavigateHistory(bool newer) {
            if (!Tabbed) { Notify("Finish this capture before opening history."); return; }
            var entries = History.Files().ToList();
            int now = HistoryFile == null ? -1 : entries.IndexOf(HistoryFile);
            int target = now < 0 ? 0 : now + (newer ? -1 : 1);
            if (entries.Count == 0) { Notify("No editable history yet. Save an editable copy from File."); return; }
            if (target < 0 || target >= entries.Count) { Notify(newer ? "Most recent capture" : "Oldest capture"); return; }
            var path = entries[target];
            int existing = sheets.FindIndex(s => s.History == path);
            string name = File.GetLastWriteTime(path).ToString("yyyy-MM-dd HH:mm:ss");
            if (existing >= 0)
                SwitchTab(existing);
            else {
                var restored = History.Read(path);
                if (now < 0 || dirty || timeline.CanUndo || timeline.CanRedo)
                    OpenTab(restored, name, path);
                else {
                    sheets[active] = new Sheet(restored, name, path);
                    SwitchTab(active);
                }
            }
            Notify($"{name}     {target + 1} of {entries.Count}");
        }
        void RebuildTabs() {
            tabs.Children.Clear();
            tabs.Visibility = sheets.Count > 1 ? Visibility.Visible : Visibility.Collapsed;
            if (sheets.Count < 2)
                return;
            for (int i = 0; i < sheets.Count; ++i) {
                var sheet = sheets[i];
                int index = i;
                string label = sheet.Label.Length > 28 ? sheet.Label.Substring(0, 27) + "…" : sheet.Label;
                var tab = UI.Btn(label, () => SwitchTab(index), sheet.Dirty ? "edit" : "pic", tip: sheet.Label);
                tab.Background = index == active ? UI.BrushOf("#2B4267") : Brushes.Transparent;
                tab.Foreground = UI.B(index == active ? "Tint" : "Muted");
                tabs.Add(UI.Row(tab, Small("close", "Close tab", () => CloseTab(index))));
            }
        }
        bool Confirm(int index) {
            if (sheets[index].Dirty && prefs.ConfirmExit) {
                if (index != active)
                    SwitchTab(index);
                var answer = MessageBox.Show(this, "Save a copy of your edits to " + sheets[index].Label + " before closing?",
                    "Picarina", MessageBoxButton.YesNoCancel, MessageBoxImage.Question);
                if (answer == MessageBoxResult.Cancel)
                    return false;
                if (answer == MessageBoxResult.Yes) {
                    try { Save(true); } catch (OperationCanceledException) { return false; }
                }
            }
            return true;
        }
        void CloseTab(int index) {
            if (sheets.Count == 1) { Close(); return; }
            if (!Confirm(index))
                return;
            sheets.RemoveAt(index);
            if (active > index)
                active--;
            SwitchTab(Math.Min(active, sheets.Count - 1));
        }
        bool CloseDocuments() {
            if (finished)
                return true;
            for (int i = 0; i < sheets.Count; ++i)
                if (!Confirm(i))
                    return false;
            return true;
        }
        void RestoreBoundsIfWanted() {
            if (!prefs.RememberWindow)
                return;
            string[] values = Store.Get("EditorWindow").Split(',');
            if (values.Length != 4 || values.Any(v => !int.TryParse(v, out _)))
                return;
            int[] bounds = values.Select(int.Parse).ToArray();
            if (bounds[2] < MinWidth || bounds[3] < MinHeight)
                return;
            var all = new Rect(SystemParameters.VirtualScreenLeft, SystemParameters.VirtualScreenTop,
                             SystemParameters.VirtualScreenWidth, SystemParameters.VirtualScreenHeight);
            var window = new Rect(bounds[0], bounds[1], bounds[2], bounds[3]);
            if (!all.Contains(window))
                return;
            WindowStartupLocation = WindowStartupLocation.Manual;
            Left = window.X;
            Top = window.Y;
            Width = window.Width;
            Height = window.Height;
        }
        void RememberBounds() {
            if (!prefs.RememberWindow || !IsLoaded || RestoreBounds.IsEmpty)
                return;
            var b = RestoreBounds;
            try { Store.Set("EditorWindow", string.Format(CultureInfo.InvariantCulture, "{0:0},{1:0},{2:0},{3:0}", b.Left, b.Top, b.Width, b.Height)); } catch (IOException) { }
        }
    }
}
