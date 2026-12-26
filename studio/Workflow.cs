using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;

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
                    CopyResult(frame.Image, settings, () => Raster.Copy(frame.Image));
                    return;
                case "save-as":
                    Store.SaveAs(null, frame.Image, settings);
                    return;
                case "color":
                case "text-color": {
                        var color = command == "text-color" ? Filters.TextColor(frame.Image) : DataTools.FrameColor(frame);
                        string text = DataTools.ColorValue(color, settings.ColorFormat);
                        if (CopyResult(frame.Image, settings, () => ClipboardAccess.SetText(text)))
                            Toast(frame.Image, text + " copied", settings, verb: "Copied");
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
                        if (CopyResult(frame.Image, settings, () => ClipboardAccess.SetText(value)))
                            Toast(frame.Image, command == "qr" ? "QR content copied" : "Text copied", settings, value, verb: "Copied");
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
                flow = BloodUI.Choose(frame.Image, settings, flow);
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
        // These IDs are shared with shot_menu.blood. The frame already exists:
        // never recapture the workflow source or prompt for the same choice again.
        internal static Flow CardFlow(int choice, Settings settings, Flow original = null) {
            if (choice >= 6 && choice <= 13) {
                return choice switch {
                    6 => new Flow(),
                    7 => new Flow { Editor = true },
                    8 => new Flow { Save = true, Clipboard = "None" },
                    9 => new Flow { SaveAs = true, Clipboard = "None" },
                    10 => new Flow { Pin = true, Clipboard = "None", Notify = false },
                    11 => new Flow { Print = true, Clipboard = "None", Notify = false },
                    12 => new Flow { Clipboard = "OCR text" },
                    _ => new Flow { Clipboard = "QR contents" }
                };
            }
            bool custom = choice >= 65536 && choice < 131072;
            if (choice != 1 && !custom && (choice < 1000 || choice > 61000))
                throw new ArgumentException("Unknown screenshot action.");
            var source = custom && original != null ? original : settings.FindFlow(custom || choice == 1 ? 0 : choice - 1000);
            var once = Store.Json().Deserialize<Flow>(Store.Json().Serialize(source));
            once.Quick = false;
            if (choice == 1) once.Editor = true; // Compact Edit keeps the configured output actions.
            if (!custom) return once;

            int copy = (choice >> 11) & 7, file = (choice >> 14) & 3;
            if (copy >= Preferences.CopyModes.Length || file > 2)
                throw new ArgumentException("Unknown screenshot output.");
            once.Clipboard = Preferences.CopyModes[copy];
            once.Save = file == 1;
            once.SaveAs = file == 2;
            bool Flag(int bit) => (choice & (1 << bit)) != 0;
            once.Editor = Flag(0);
            once.Thumbnail = Flag(1);
            once.Pin = Flag(2);
            once.Print = Flag(3);
            once.History = Flag(4);
            once.Reveal = Flag(5);
            once.Analyze = Flag(6);
            once.Notify = Flag(7);
            once.ShowText = Flag(8);
            once.ShowQR = Flag(9);
            once.RunApp = source.RunApp && Flag(10);
            return once;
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
            Action copy = flow.Clipboard switch {
                "Image" => () => Raster.Copy(frame),
                "File" => () => ClipboardAccess.SetFile(file),
                "File path" => () => ClipboardAccess.SetText(file),
                "Folder path" => () => ClipboardAccess.SetText(Path.GetDirectoryName(file)),
                "OCR text" or "QR contents" when !missing => () => ClipboardAccess.SetText(text),
                _ => null
            };
            bool clipboardReady = copy == null || CopyResult(frame, prefs, copy, file);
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
            if (clipboardReady && (missing || flow.Notify)) {
                string status = missing ? "Nothing recognized. Clipboard unchanged." : file != null ? Path.GetFileName(file) : flow.Clipboard != "None" ? flow.Clipboard + " copied" :
                    flow.Pin ? "Pinned" : flow.History ? "Saved to history" : "Capture complete";
                string verb = missing ? "No result" : copy != null ? "Copied" : file != null ? "Saved" : "Done";
                Toast(frame, status, prefs, missing ? null : text, file, verb: verb);
            }
            return file;
        }

        internal static void Reveal(string file) => Process.Start(new ProcessStartInfo(
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "explorer.exe"),
            "/select,\"" + file + "\"") { UseShellExecute = false })?.Dispose();

        static bool CopyResult(BitmapSource image, Settings prefs, Action copy, string file = null) {
            try {
                copy();
                return true;
            } catch (ClipboardBusyException) {
                // Preserve this result even with completion previews disabled.
                // Retrying must never repeat a save, print or external command.
                Toast(image, "Could not copy", prefs, file: file, retryCopy: copy, verb: "Failed");
                return false;
            }
        }

        internal static void Toast(BitmapSource image, string title, Settings prefs, string text = null, string file = null,
                                   Action retryCopy = null, string verb = "Saved") =>
            BloodUI.Result(image, title, prefs, text, file, retryCopy, verb);
    }
}
