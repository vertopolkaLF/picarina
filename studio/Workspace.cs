using System;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    static class Workspace {
        internal static void Edit(Settings settings, Document doc, Window owner = null, string historyFile = null,
                                  Action<Document> done = null, Action<Editor> onOpen = null, string label = null) {
            if (owner is Editor parent && parent.Tabbed && done == null && onOpen == null) {
                parent.OpenTab(doc, label, historyFile);
                return;
            }
            var editor = new Editor(doc, settings, done, historyFile, label);
            if (owner?.IsVisible == true) { editor.Owner = owner; editor.WindowStartupLocation = WindowStartupLocation.CenterOwner; }
            if (onOpen != null)
                editor.ContentRendered += (_, __) => UI.Try(() => onOpen(editor), editor);
            editor.ShowDialog();
        }
        internal static void Open(Settings settings, string path, Window owner = null) =>
            Edit(settings, Path.GetExtension(path).Equals(".picarina", StringComparison.OrdinalIgnoreCase)
                ? History.Read(path, true) : new Document(Raster.Load(path)), owner, label: Path.GetFileName(path));
        internal static void Blank(Settings settings, Window owner = null) {
            var width = UI.Input("1280");
            var height = UI.Input("720");
            var transparent = UI.Check("Transparent canvas", true);
            string color = "#FFFFFF";
            var choose = UI.Btn("Choose color", () => { color = UI.ChooseColor(color); transparent.IsChecked = false; }, "palette");
            int w = 0, h = 0;
            if (UI.Form(owner, "New canvas", UI.Col(UI.Field("Width", width), UI.Field("Height", height), transparent, choose), "Create", () => {
                w = UI.Number(width, 1, 65535);
                h = UI.Number(height, 1, 65535);
                Raster.Size(w, h);
            }, height: 342))
                Edit(settings, new Document(Raster.Solid(w, h, transparent.IsChecked == true ? Colors.Transparent : UI.ParseColor(color))), owner);
        }
        internal static void Start(Settings settings) {
            var w = UI.Window("Image editor", 550, 462);
            var card = UI.Col(UI.Label("Start editing", 24, "Ink", true),
                UI.Label("Drop an image here, open a file or take a screenshot.", 14, "Muted"));
            void Item(string title, string icon, Action run) {
                var button = UI.Btn(title, () => { run(); w.Close(); }, icon);
                button.HorizontalContentAlignment = HorizontalAlignment.Left;
                button.Height = 40;
                card.Add(button);
            }
            Item("Open a layered project", "layers", () => Open(settings, UI.Open(w, "Picarina project|*.picarina"), w));
            Item("Open image", "folder_open", () => Open(settings, UI.Open(w, Editor.OpenFilter), w));
            Item("Paste from clipboard", "clipboard", () => Edit(settings, new Document(Raster.ClipboardImage()), w));
            Item("Capture area", "screenshot", () => {
                Native.Cloak(w, true);
                CaptureFrame frame;
                try { frame = Capture.Select(); } finally { Native.Cloak(w, false); }
                Edit(settings, new Document(frame.Image), w);
            });
            Item("New canvas", "file_new", () => Blank(settings, w));
            Item("Restore from history", "history", () => Browse(settings, w));
            w.AllowDrop = true;
            w.Drop += (_, e) => UI.Try(() => {
                if (e.Data.GetData(DataFormats.FileDrop) is string[] paths && paths.Length > 0) { Open(settings, paths[0], w); w.Close(); }
            }, w);
            w.KeyDown += (_, e) => {
                if (e.Key == Key.Escape)
                    w.Close();
                if (e.Key == Key.V && Keyboard.Modifiers == ModifierKeys.Control)
                    UI.Try(() => { Edit(settings, new Document(Raster.ClipboardImage()), w); w.Close(); }, w);
            };
            w.Content = UI.Box(card, "Card", 22, 0);
            w.ShowDialog();
        }
        internal static void Restore(Settings settings) {
            var path = History.Files().FirstOrDefault();
            if (path == null) { Browse(settings); return; }
            Edit(settings, History.Read(path), historyFile: path);
        }
        internal static void Browse(Settings settings, Window owner = null) {
            var win = UI.Window("Capture history", 910, 690, owner);
            var cards = UI.Wrap();
            var search = UI.Input("", 154);
            search.ToolTip = "Filter by date or time";
            var status = UI.Label("", 12, "Muted");
            var previous = UI.Btn("Previous", () => { });
            var next = UI.Btn("Next", () => { });
            int page = 0;
            int generation = 0;
            const int perPage = 12;
            async void ShowPage() {
                int gen = ++generation;
                cards.Children.Clear();
                var all = History.Files().Where(f => File.GetLastWriteTime(f).ToString("yyyy-MM-dd HH:mm:ss").Contains(search.Text.Trim())).ToArray();
                int pages = Math.Max(1, (all.Length + perPage - 1) / perPage);
                page = UI.Clamp(page, 0, pages - 1);
                previous.IsEnabled = page > 0;
                next.IsEnabled = page + 1 < pages;
                status.Text = $"{all.Length} captures     Page {page + 1} of {pages}";
                if (all.Length == 0) {
                    cards.Add(UI.Box(UI.Col(UI.Heading("No captures here"),
                        UI.Label("Turn on editable history in Capture settings or save a copy from the editor. You can filter by date and time.", 13, "Muted"),
                        UI.Btn("Capture settings", () => Preferences.Open(settings, win), "settings_3"))));
                    return;
                }
                foreach (var path in all.Skip(page * perPage).Take(perPage)) {
                    if (generation != gen)
                        return;
                    var pic = new Image { Width = 168, Height = 96, Stretch = Stretch.Uniform };
                    void OpenItem() {
                        Edit(settings, History.Read(path), win, path);
                        ShowPage();
                    }
                    var view = UI.Btn("", OpenItem, tip: "Open editable capture");
                    view.Content = pic;
                    view.Padding = new Thickness(4);
                    var del = UI.Btn("", () => {
                        if (MessageBox.Show(win, "Delete this editable capture?", "Picarina", MessageBoxButton.YesNo) == MessageBoxResult.Yes) {
                            File.Delete(path);
                            ShowPage();
                        }
                    }, "delete", tip: "Delete capture");
                    var actions = UI.Row(
                        UI.Btn("", () => Raster.Copy(History.Read(path).Render()), "copy", tip: "Copy image"),
                        UI.Btn("", () => Store.SaveAs(win, History.Read(path).Render(), settings), "save_2", tip: "Save as"),
                        UI.Btn("", () => Pins.Show(History.Read(path).Render(), settings), "pin", tip: "Pin image"), del);
                    var card = UI.Box(UI.Col(view, UI.Label(File.GetLastWriteTime(path).ToString("yyyy-MM-dd  HH:mm:ss"), 12, "Muted"), actions), "Card", 7);
                    card.Margin = new Thickness(5);
                    cards.Add(card);
                    try {
                        var thumbnail = await Task.Run(() => Raster.Fit(History.Read(path).Render(), 220));
                        if (generation != gen)
                            return;
                        pic.Source = thumbnail;
                    } catch (Exception e) {
                        view.Content = "Unavailable";
                        view.ToolTip = e.Message;
                    }
                }
            }
            previous = UI.Btn("Previous", () => { --page; ShowPage(); }, "left");
            next = UI.Btn("Next", () => { ++page; ShowPage(); }, "right");
            search.TextChanged += (_, __) => { page = 0; ShowPage(); };
            win.Closed += (_, __) => ++generation;
            win.KeyDown += (_, e) => {
                if (e.Key == Key.Escape)
                    win.Close();
                if (search.IsKeyboardFocusWithin)
                    return;
                if (e.Key == Key.Left && previous.IsEnabled) { --page; ShowPage(); }
                if (e.Key == Key.Right && next.IsEnabled) { ++page; ShowPage(); }
            };
            var controls = UI.Wrap(UI.Label("Filter", 12, "Muted"), search, previous, next, UI.Btn("Clear history", () => {
                var files = History.Files().ToArray();
                if (files.Length == 0 || MessageBox.Show(win, $"Delete {files.Length} editable captures? Exported files are kept.",
                    "Picarina", MessageBoxButton.YesNo, MessageBoxImage.Warning) != MessageBoxResult.Yes)
                    return;
                foreach (string path in files)
                    File.Delete(path);
                ShowPage();
            }, "delete"));
            win.Content = UI.Box(UI.Dock(UI.Scroll(cards), UI.Dock(UI.Label("Capture history", 19, "Ink", true), right: controls), status), "Base", 12, 0);
            ShowPage();
            win.ShowDialog();
        }
    }
}
