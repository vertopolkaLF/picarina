using System;
using System.Collections.Specialized;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace Picarina.Studio {
    static class Workflow {
        internal static void RunProfile(int id, IntPtr active, Settings settings) {
            var flow = settings.FindFlow(id);
            if (flow.Source == "Scrolling area" || flow.Source == "Scrolling upwards") {
                LiveCapture.Scroll(settings, flow.Source == "Scrolling upwards", flow);
                return;
            }
            var frame = Capture.Get(SourceCommand(flow.Source), active, settings);
            Start("area", frame, settings, flow);
        }
        internal static readonly string[] Sources ={
            "Area","Active window","Active monitor","Full desktop","Last region","Custom region",
            "Choose window","Choose monitor","Delayed capture","Scrolling area","Scrolling upwards","Clipboard image","Image file"
        };
        internal static string SourceCommand(string source) => source switch {
            "Area" => "area",
            "Active window" => "window",
            "Active monitor" => "monitor",
            "Full desktop" => "desktop",
            "Last region" => "last",
            "Custom region" => "custom",
            "Choose window" => "windows",
            "Choose monitor" => "monitors",
            "Delayed capture" => "delay",
            "Clipboard image" => "clipboard",
            "Image file" => "file",
            _ => throw new ArgumentException("Select a valid workflow source in Capture settings.")
        };
        internal static void Start(string command, CaptureFrame frame, Settings settings, Flow profile = null) {
            command = frame.Override ?? command;
            var doc = new Document(frame.Image);
            switch (command) {
                case "editor":
                    Workspace.Edit(settings, doc);
                    return;
                case "copy":
                    Raster.Copy(frame.Image);
                    return;
                case "save-as":
                    Store.SaveAs(null, frame.Image, settings);
                    return;
                case "color":
                case "text-color": {
                        var color = command == "text-color" ? Filters.TextColor(frame.Image) : DataTools.FrameColor(frame);
                        string text = DataTools.ColorValue(color, settings.ColorFormat);
                        Clipboard.SetText(text);
                        Toast(frame.Image, text + " copied", settings);
                        return;
                    }
                case "ruler":
                    Workspace.Edit(settings, doc, onOpen: e => e.Use(Tool.Measure));
                    return;
                case "capture-pin":
                    Pins.Show(frame.Image, settings, frame.Region);
                    return;
                case "ocr":
                case "qr": {
                        string value = Recognition.QR(frame.Image);
                        if (command == "ocr" && string.IsNullOrEmpty(value)) {
                            if (settings.ReviewOcr) { OcrReview.Show(frame.Image, settings); return; }
                            value = Recognition.Text(frame.Image, settings);
                        }
                        if (string.IsNullOrWhiteSpace(value))
                            throw new InvalidOperationException(command == "qr" ? "No QR code found." : "No text or QR code found.");
                        Clipboard.SetText(value);
                        Toast(frame.Image, command == "qr" ? "QR content copied" : "Text copied", settings, value);
                        return;
                    }
                case "capture-save": {
                        var path = Store.Save(frame.Image, settings);
                        Toast(frame.Image, Path.GetFileName(path), settings, file: path);
                        return;
                    }
            }
            var flow = profile ?? settings.Flows[0];
            if (command == "quick" || flow.Quick) {
                flow = Quick(frame.Image, settings, flow);
                if (flow == null)
                    return;
            }
            Prepare(doc, flow, settings);
            void Output(Document edited) => Finish(edited, settings, flow, frame.Region);
            if (flow.Editor || command == "capture-edit" || command == "annotate" || (command == "scroll" && profile == null)) {
                Workspace.Edit(settings, doc, done: Output, onOpen: editor => {
                    if (command == "annotate") {
                        editor.Use(Tool.Arrow);
                        editor.Notify("Mark the frozen screen. Press C to crop, Enter to apply and Done to finish.");
                    }
                });
            } else
                Output(doc);
        }
        static Flow Quick(BitmapSource src, Settings settings, Flow flow) {
            var win = UI.Window("After capture", 560, 494);
            var preview = new Image { Height = 188, Source = Raster.Fit(src, 560), Stretch = Stretch.Uniform };
            Flow result = null;
            Button ActionButton(string name, string icon, Flow task) => UI.Btn(name, () => { result = task; win.DialogResult = true; }, icon);
            var actions = UI.Wrap(
                ActionButton("Copy", "copy", new Flow()),
                ActionButton("Edit", "edit", new Flow { Editor = true }),
                ActionButton("Save", "save_2", new Flow { Save = true, Clipboard = "None" }),
                ActionButton("Save as", "file_export", new Flow { SaveAs = true, Clipboard = "None" }),
                ActionButton("Pin", "pin", new Flow { Pin = true, Clipboard = "None", Notify = false }),
                ActionButton("Print", "print", new Flow { Print = true, Clipboard = "None", Notify = false }),
                ActionButton("OCR", "scan", new Flow { Clipboard = "OCR text" }),
                ActionButton("QR", "qrcode", new Flow { Clipboard = "QR contents" }));
            actions.Add(UI.Btn("Choose actions...", () => {
                var once = Store.Json().Deserialize<Flow>(Store.Json().Serialize(flow));
                var edit = UI.Check("Review in the editor", once.Editor);
                var copyAs = UI.Choice(Preferences.CopyModes, Array.IndexOf(Preferences.CopyModes, once.Clipboard));
                var save = UI.Choice(new[] { "No extra file", "Save automatically", "Ask for filename" }, once.SaveAs ? 2 : once.Save ? 1 : 0);
                var thumb = UI.Check("Save a thumbnail", once.Thumbnail);
                var pin = UI.Check("Pin the result", once.Pin);
                var history = UI.Check("Keep editable history including original pixels", once.History);
                var print = UI.Check("Print", once.Print);
                var reveal = UI.Check("Show file in Explorer", once.Reveal);
                var analyze = UI.Check("Analyze colors", once.Analyze);
                var text = UI.Check("Show recognized text", once.ShowText);
                var qr = UI.Check("Show QR contents", once.ShowQR);
                var previewAfter = UI.Check("Show completion preview", once.Notify);
                var views = UI.Col(UI.Label("These changes apply to this capture only. File and path actions save a copy.", 12, "Muted"),
                    edit, UI.Field("Clipboard", copyAs), UI.Field("Save image", save), thumb, pin, print, history, reveal, analyze, text, qr, previewAfter);
                var run = UI.Check("Run the configured local program", once.RunApp);
                if (once.RunApp)
                    views.Add(run);
                if (!UI.Form(win, "After capture", views, "Continue", height: 638))
                    return;
                once.Quick = false;
                once.Editor = edit.IsChecked == true;
                once.Clipboard = (string)copyAs.SelectedItem;
                once.Save = save.SelectedIndex == 1;
                once.SaveAs = save.SelectedIndex == 2;
                once.Thumbnail = thumb.IsChecked == true;
                once.Pin = pin.IsChecked == true;
                once.History = history.IsChecked == true;
                once.Print = print.IsChecked == true;
                once.Reveal = reveal.IsChecked == true;
                once.Analyze = analyze.IsChecked == true;
                once.ShowText = text.IsChecked == true;
                once.ShowQR = qr.IsChecked == true;
                once.Notify = previewAfter.IsChecked == true;
                once.RunApp = run.IsChecked == true;
                result = once;
                win.DialogResult = true;
            }, "settings_3"));
            var workflows = UI.Wrap();
            foreach (var task in settings.Flows)
                workflows.Add(ActionButton(task.Name, "layers", task));
            var cancel = UI.Btn("Cancel", win.Close);
            cancel.IsCancel = true;
            win.Content = UI.Box(UI.Dock(UI.Scroll(UI.Col(preview, actions, UI.Heading("Workflows"), workflows)),
                UI.Label($"{src.PixelWidth} × {src.PixelHeight} px", 15, "Tint", true),
                UI.Dock(UI.Label("Esc to discard", 12, "Muted"), right: UI.Row(cancel,
                    UI.Btn("Continue", () => { result = flow; win.DialogResult = true; }, "check", true)))), "Card", 14, 0);
            win.ShowDialog();
            return result;
        }

        internal static void Prepare(Document doc, Flow flow, Settings prefs) {
            if (!string.IsNullOrEmpty(flow.Recipe)) {
                var preset = prefs.Recipes.FirstOrDefault(r => r.Name == flow.Recipe);
                if (preset != null)
                    doc.Source = preset.Apply(doc.Source);
            }
            if (flow.Effect != "Original")
                doc.Source = Filters.Apply(doc.Source, flow.Effect, flow.Strength);
            if (flow.Beautify)
                doc.Background = flow.Frame.Clone();
            if (flow.ApplyWatermark)
                Watermark(doc, flow.Watermark);
        }
        internal static void Watermark(Document doc, string text, double opacity = .8, int size = 0) {
            if (string.IsNullOrWhiteSpace(text))
                throw new ArgumentException("Enter some watermark text.");
            double font = size > 0 ? size : UI.Clamp(Math.Min(doc.H / 24.0, doc.W / (text.Length * .7 + 3)), 8, 64);
            double h = Math.Min(doc.H, Math.Ceiling(font * 1.7 + 6)), w = Math.Min(doc.W, Math.Ceiling(font * (text.Length * .71 + 1)));
            double x = Math.Max(0, doc.W - w - font * .6), y = Math.Max(0, doc.H - h - font * .6);
            var mark = new Mark {
                Kind = Tool.Text,
                Text = text,
                Size = font,
                Color = "#FFFFFF",
                Filled = true,
                Fill = "#141821",
                Opacity = opacity,
                X = x,
                Y = y,
                EndX = x + w,
                EndY = y + h
            };
            doc.Marks.Add(mark);
        }
        internal static bool RequiresFile(Flow f) => f.Save || f.SaveAs || f.Reveal || f.RunApp ||
            f.Clipboard == "File" || f.Clipboard == "File path" || f.Clipboard == "Folder path";

        internal static string Finish(Document doc, Settings prefs, Flow flow, System.Drawing.Rectangle? location = null) {
            var frame = doc.Render();
            var output = prefs.ForOutput(flow);
            string file = null;
            string recognized = flow.Clipboard == "OCR text" ? Recognition.Text(frame, prefs) : null;
            string decoded = flow.Clipboard == "QR contents" || flow.ShowQR ? Recognition.QR(frame) : null;
            string text = flow.Clipboard == "OCR text" ? recognized : flow.Clipboard == "QR contents" ? decoded : null;
            bool missing = text != null && string.IsNullOrWhiteSpace(text);
            if (RequiresFile(flow))
                file = flow.SaveAs ? Store.SaveAs(null, frame, output) : Store.Save(frame, output);
            if (flow.Thumbnail) {
                string folder = file != null ? Path.GetDirectoryName(file) : output.Folder;
                string name = file != null ? Path.GetFileNameWithoutExtension(file) : Store.Name(output.Pattern, frame.PixelWidth, frame.PixelHeight);
                Store.Unique(folder, name + "-thumb", ".png", Raster.Encode(Raster.Fit(frame, flow.ThumbnailSize), ".png"));
            }
            if (flow.History)
                History.Save(doc, prefs.HistoryLimit);
            switch (flow.Clipboard) {
                case "Image":
                    Raster.Copy(frame);
                    break;
                case "File":
                    Clipboard.SetFileDropList(new StringCollection { file });
                    break;
                case "File path":
                    Clipboard.SetText(file);
                    break;
                case "Folder path":
                    Clipboard.SetText(Path.GetDirectoryName(file));
                    break;
                case "OCR text":
                case "QR contents":
                    if (!missing)
                        Clipboard.SetText(text);
                    break;
            }
            if (flow.Pin)
                Pins.Show(frame, prefs, location);
            if (flow.Print)
                Raster.Print(frame);
            if (flow.Reveal)
                Reveal(file);
            if (flow.RunApp) {
                if (!Path.IsPathRooted(flow.ExternalApp) || !File.Exists(flow.ExternalApp) ||
                    !string.Equals(Path.GetExtension(flow.ExternalApp), ".exe", StringComparison.OrdinalIgnoreCase))
                    throw new InvalidOperationException("Select an installed application in Capture settings.");
                var args = flow.ExternalArgs.Replace("{file}", file).Replace("{folder}", Path.GetDirectoryName(file));
                Process.Start(new ProcessStartInfo(flow.ExternalApp, args) { UseShellExecute = false, WorkingDirectory = Path.GetDirectoryName(flow.ExternalApp) })?.Dispose();
            }
            if (flow.Analyze)
                ImageTools.Analyze(frame);
            if (flow.ShowText)
                OcrReview.Show(frame, prefs);
            if (flow.ShowQR)
                UI.Report(null, "QR contents", string.IsNullOrWhiteSpace(decoded) ? "No QR code detected." : decoded);
            if (missing || flow.Notify) {
                string status = missing ? "Nothing recognized. Clipboard unchanged." : file != null ? Path.GetFileName(file) : flow.Clipboard != "None" ? flow.Clipboard + " copied" :
                    flow.Pin ? "Pinned" : flow.History ? "Saved to history" : "Capture complete";
                Toast(frame, status, prefs, missing ? null : text, file);
            }
            return file;
        }

        internal static void Reveal(string file) => Process.Start(new ProcessStartInfo(
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "explorer.exe"),
            "/select,\"" + file + "\"") { UseShellExecute = false })?.Dispose();

        internal static void Toast(BitmapSource image, string title, Settings prefs, string text = null, string file = null) {
            var win = UI.Window("Capture complete", 374, 116);
            win.WindowStyle = WindowStyle.None;
            win.ResizeMode = ResizeMode.NoResize;
            win.MinHeight = win.MinWidth = 0;
            win.Height = 118;
            win.Width = 374;
            win.ShowInTaskbar = false;
            win.ShowActivated = false;
            win.Topmost = true;
            win.AllowsTransparency = true;
            win.Background = Brushes.Transparent;
            var area = SystemParameters.WorkArea;
            win.WindowStartupLocation = WindowStartupLocation.Manual;
            win.Left = area.Right - win.Width - 16;
            win.Top = area.Bottom - win.Height - 16;
            var thumb = new Image { Source = Raster.Fit(image, 100), Width = 86, Height = 86, Margin = new Thickness(0, 0, 10, 0) };
            var msg = UI.Label(title, 14, "Ink", true);
            msg.TextWrapping = TextWrapping.NoWrap;
            msg.TextTrimming = TextTrimming.CharacterEllipsis;
            msg.ToolTip = title;
            var timer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(text == null ? 4 : 6) };
            timer.Tick += (_, __) => win.Close();
            win.Closed += (_, __) => timer.Stop();
            win.MouseEnter += (_, __) => timer.Stop();
            win.MouseLeave += (_, __) => timer.Start();
            void Done(Action action) { timer.Stop(); action(); win.Close(); }
            var buttons = UI.Row(UI.Btn("", () => Done(() => Workspace.Edit(prefs, new Document(image))), "edit", tip: "Edit"),
                UI.Btn("", () => Done(() => Pins.Show(image, prefs)), "pin", tip: "Pin"),
                UI.Btn("", () => Done(() => Store.SaveAs(win, image, prefs)), "save_2", tip: "Save as"));
            if (file != null)
                buttons.Add(UI.Btn("", () => Done(() => Reveal(file)), "folder_open", tip: "Show in Explorer"));
            if (text != null)
                buttons.Add(UI.Btn("", () => Done(() => UI.Report(win, "Copied text", text)), "text", tip: "View text"));
            var close = UI.Btn("", win.Close, "close", tip: "Dismiss");
            close.VerticalAlignment = VerticalAlignment.Top;
            var card = UI.Box(UI.Dock(UI.Col(msg, UI.Label($"{image.PixelWidth} × {image.PixelHeight} px", 12, "Muted"), buttons), left: thumb, right: close), "Card", 10, 14);
            card.BorderBrush = UI.B("Rim");
            card.BorderThickness = new Thickness(1);
            win.Content = card;
            win.Show();
            timer.Start();
        }
    }
}
