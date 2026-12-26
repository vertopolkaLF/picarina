using System;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    static class OcrReview {
        internal static readonly string[] Scales = { "Automatic", "100%", "200%", "300%", "400%" };
        internal static string[] Languages() {
            try {
                return new[] { "Automatic" }.Concat(Windows.Media.Ocr.OcrEngine.AvailableRecognizerLanguages
                    .Select(lang => lang.LanguageTag).OrderBy(tag => tag, StringComparer.OrdinalIgnoreCase)).ToArray();
            } catch (Exception e) when (e is System.Runtime.InteropServices.COMException || e is TypeLoadException) {
                return new[] { "Automatic" };
            }
        }
        internal static Window Build(BitmapSource input, Settings prefs, Window owner = null, string sourcePath = null) {
            var win = UI.Window("Recognized text", 762, 674, owner);
            var languages = Languages();
            var language = UI.Choice(languages, Array.IndexOf(languages, prefs.OcrLanguage), 136);
            var scale = UI.Choice(Scales, prefs.OcrScale, 124);
            var join = UI.Check("Single line", prefs.JoinLines);
            var automatic = UI.Check("Auto-copy", prefs.CopyReviewedText);
            var sample = new Image { Height = 154, Stretch = Stretch.Uniform };
            var output = UI.Input("", multiline: true);
            output.MinHeight = 32;
            output.FontSize = 15;
            var status = UI.Label("", 12, "Muted");
            var picture = input;
            bool closed = false, working = false;
            int change = 0;
            async void Recognize() {
                ++change;
                if (working || closed)
                    return;
                working = true;
                try {
                    output.IsReadOnly = true;
                    output.Text = "";
                    status.Text = "Recognizing on this computer…";
                    while (!closed) {
                        int revision = change;
                        var frame = picture;
                        sample.Source = Raster.Fit(frame, 1000);
                        bool single = join.IsChecked == true;
                        int factor = scale.SelectedIndex;
                        string tag = language.SelectedIndex > 0 ? (string)language.SelectedItem : "";
                        string result;
                        try { result = await Task.Run(() => Recognition.Text(frame, single, null, tag, factor)); } catch (Exception ex) {
                            if (revision != change)
                                continue;
                            if (!closed)
                                status.Text = ex.GetBaseException().Message;
                            return;
                        }
                        if (closed)
                            return;
                        if (revision != change)
                            continue;
                        output.Text = result;
                        status.Text = string.IsNullOrWhiteSpace(result) ? "No text found. Try another language or scale." :
                            "You can edit this text. Changing recognition settings replaces edits.";
                        if (automatic.IsChecked == true && result.Length > 0) {
                            ClipboardAccess.SetText(result);
                            status.Text = "Text copied. Edit below to correct the result.";
                        }
                        return;
                    }
                } catch (Exception ex) { if (!closed) status.Text = ex.GetBaseException().Message; } finally { working = false; output.IsReadOnly = false; }
            }
            void Read(BitmapSource src, string path = null) { picture = src; sourcePath = path; Recognize(); }
            void SelectArea() {
                Native.Cloak(win, true);
                if (owner?.IsVisible == true)
                    Native.Cloak(owner, true);
                try { Read(Capture.Select("ocr").Image); } finally {
                    if (owner?.IsVisible == true)
                        Native.Cloak(owner, false);
                    Native.Cloak(win, false);
                    win.Activate();
                }
            }
            void SelectFile() {
                string file = UI.Open(win);
                Read(Raster.Load(file), file);
            }
            string Result() {
                if (working || string.IsNullOrWhiteSpace(output.Text))
                    throw new InvalidOperationException("There is no recognized text to save.");
                return output.Text;
            }
            void Save() {
                string value = Result();
                string file = UI.Save(win, sourcePath == null ? "Recognized text" : Path.GetFileNameWithoutExtension(sourcePath),
                    "Text|*.txt", sourcePath == null ? prefs.Folder : Path.GetDirectoryName(sourcePath));
                if (!Path.GetExtension(file).Equals(".txt", StringComparison.OrdinalIgnoreCase))
                    throw new ArgumentException("Save recognized text as a .txt file.");
                Store.Write(file, Encoding.UTF8.GetBytes(value));
                status.Text = "Saved " + file;
            }
            var source = UI.Wrap(UI.Btn("Select region", SelectArea, "screenshot"), UI.Btn("Select image", SelectFile, "folder_open"),
                UI.Btn("Clipboard", () => Read(Raster.ClipboardImage()), "clipboard"));
            var controls = UI.Wrap(UI.Label("Language", 12, "Muted"), language, UI.Label("Scale", 12, "Muted"), scale, join, automatic);
            var top = UI.Col(source, UI.Box(sample, "Base", 6), controls);
            var footer = UI.Col(status, UI.Wrap(UI.Btn("Copy", () => { ClipboardAccess.SetText(Result()); status.Text = "Text copied."; }, "copy", true),
                UI.Btn("Save text", Save, "save_2"), UI.Btn("Recognize again", Recognize, "scan"), UI.Btn("Close", win.Close)));
            win.Content = UI.Box(UI.Dock(output, top, footer), "Card", 14, 0);
            win.AllowDrop = true;
            win.PreviewDragOver += (_, e) => { if (e.Data.GetDataPresent(DataFormats.FileDrop)) { e.Effects = DragDropEffects.Copy; e.Handled = true; } };
            win.PreviewDrop += (_, e) => {
                if (e.Data.GetData(DataFormats.FileDrop) is string[] paths && paths.Length > 0) {
                    e.Handled = true;
                    UI.Try(() => Read(Raster.Load(paths[0]), paths[0]), win);
                }
            };
            win.Loaded += (_, __) => Recognize();
            language.SelectionChanged += (_, __) => Recognize();
            scale.SelectionChanged += (_, __) => Recognize();
            join.Click += (_, __) => Recognize();
            win.Closed += (_, __) => { closed = true; ++change; };
            win.KeyDown += (_, e) => { if (e.Key == System.Windows.Input.Key.Escape) win.Close(); };
            return win;
        }
        internal static void Show(BitmapSource input, Settings prefs, Window owner = null, string sourcePath = null) =>
            Build(input, prefs, owner, sourcePath).ShowDialog();
    }
}
