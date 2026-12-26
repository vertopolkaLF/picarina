using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;

namespace Picarina.Studio {
    static class Preferences {
        internal static readonly string[] CopyModes = { "Image", "None", "File", "File path", "Folder path", "OCR text", "QR contents" };

        // Edit a detached copy. Cancel and a failed validation must not alter
        // a running capture workflow.
        internal static void Open(Settings settings, Window owner = null) => Build(settings, owner).ShowDialog();
        internal static Window Build(Settings settings, Window owner = null) {
            var s = Store.Json().Deserialize<Settings>(Store.Json().Serialize(settings));
            var win = UI.Window("Capture settings", 830, 714, owner);
            win.MinWidth = Math.Min(640, win.Width);
            var nav = UI.Col(UI.Label("Capture", 20, "Ink", true), UI.Label("Picarina Studio", 12, "Muted"));
            nav.Width = 186;
            var page = new ContentControl { HorizontalContentAlignment = HorizontalAlignment.Stretch };
            var scroll = UI.Scroll(page);
            var pages = new List<(Button button, StackPanel panel)>();
            var checks = new List<(StackPanel panel, Action apply)>();
            int firstExtra = int.MaxValue, selected = 0;
            void Expand(bool visible) {
                for (int i = firstExtra; i < pages.Count; i++)
                    pages[i].button.Visibility = visible ? Visibility.Visible : Visibility.Collapsed;
            }
            void Select(int n) {
                selected = n;
                if (n >= firstExtra)
                    Expand(true);
                for (int i = 0; i < pages.Count; ++i) {
                    pages[i].button.Background = i == n ? UI.BrushOf("#2C4469") : Brushes.Transparent;
                    pages[i].button.Foreground = UI.B(i == n ? "Tint" : "Muted");
                }
                page.Content = pages[n].panel;
                scroll.ScrollToTop();
            }
            StackPanel Page(string name, string icon, string intro) {
                int index = pages.Count;
                var button = UI.Btn(name, () => Select(index), icon);
                button.HorizontalContentAlignment = HorizontalAlignment.Left;
                button.Margin = new Thickness(1, 4, 1, 1);
                nav.Add(button);
                var panel = UI.Col(UI.Label(name, 21, "Ink", true), UI.Label(intro, 13, "Muted"));
                pages.Add((button, panel));
                return panel;
            }
            void Section(StackPanel panel, string name) => panel.Add(UI.Heading(name));
            void Toggle(StackPanel panel, string label, bool initial, Action<bool> update) {
                var field = UI.Check(label, initial);
                field.Click += (_, __) => update(field.IsChecked == true);
                panel.Add(field);
            }
            void Entry(StackPanel panel, string label, string initial, Action<string> update, Func<string> browse = null) {
                var field = UI.Input(initial);
                field.TextChanged += (_, __) => update(field.Text);
                panel.Add(UI.Field(label, browse == null ? (FrameworkElement)field : UI.Dock(field, right: UI.Btn("Browse", () => {
                    field.Text = browse();
                }, "folder_open"))));
            }
            void Number(StackPanel panel, string label, int value, int low, int high, Action<int> update) {
                var field = UI.Input(value.ToString());
                field.ToolTip = $"{low} to {high}";
                checks.Add((panel, () => update(UI.Number(field, low, high))));
                panel.Add(UI.Field(label, field));
            }
            void SelectValue(StackPanel panel, string label, string[] values, string initial, Action<string> update) {
                var field = UI.Choice(values, Array.IndexOf(values, initial));
                field.SelectionChanged += (_, __) => update((string)field.SelectedItem);
                panel.Add(UI.Field(label, field));
            }
            void Color(StackPanel panel, string label, string initial, Action<string> update) {
                var sample = UI.Box(null, "Panel", 0, 6);
                sample.Width = 48;
                sample.Height = 24;
                sample.Background = UI.BrushOf(initial);
                var button = UI.Btn("Choose color", () => {
                    initial = UI.ChooseColor(initial);
                    update(initial);
                    sample.Background = UI.BrushOf(initial);
                }, "palette");
                panel.Add(UI.Field(label, UI.Row(sample, button)));
            }
            var general = Page("General", "settings_3", "Quick capture copies to the clipboard by default. Assign any action under Picarina Settings, Hotkeys, More capture tools.");
            Section(general, "Selection");
            Toggle(general, "Adjust selection before capturing", s.Adjust, v => s.Adjust = v);
            Toggle(general, "Include the mouse pointer", s.Cursor, v => s.Cursor = v);
            Toggle(general, "Hide the magnifier by default", s.HideLens, v => s.HideLens = v);
            SelectValue(general, "Copy colors as", DataTools.Formats, s.ColorFormat, v => s.ColorFormat = v);
            Number(general, "Delay in seconds", s.Delay, 1, 300, v => s.Delay = v);
            var links = UI.Check("Allow local picarina:// links with confirmation", CaptureCommand.Registered);
            general.Add(links);
            Section(general, "Text recognition");
            var languages = OcrReview.Languages();
            SelectValue(general, "OCR language", languages, string.IsNullOrEmpty(s.OcrLanguage) ? "Automatic" : s.OcrLanguage,
                v => s.OcrLanguage = v == "Automatic" ? "" : v);
            SelectValue(general, "Text scale", OcrReview.Scales, OcrReview.Scales[UI.Clamp(s.OcrScale, 0, 4)], v => s.OcrScale = Array.IndexOf(OcrReview.Scales, v));
            Toggle(general, "Join OCR lines with spaces", s.JoinLines, v => s.JoinLines = v);
            Toggle(general, "Review text after area OCR", s.ReviewOcr, v => s.ReviewOcr = v);
            Toggle(general, "Automatically copy text in the review window", s.CopyReviewedText, v => s.CopyReviewedText = v);
            Section(general, "Saving");
            Entry(general, "Folder", s.Folder, v => s.Folder = v, () => UI.Folder(s.Folder));
            var pattern = UI.Input(s.Pattern);
            var preview = UI.Label("", 12, "Tint");
            SelectValue(general, "File type", Raster.Formats, s.Format, v => { s.Format = v; Preview(); });
            Number(general, "Quality", s.Quality, 1, 100, v => s.Quality = v);
            void Preview() { s.Pattern = pattern.Text; preview.Text = Store.Name(s.Pattern, 1280, 720) + "." + s.Format; }
            pattern.TextChanged += (_, __) => Preview();
            general.Add(UI.Field("Filename", pattern), preview);
            Preview();
            var tokens = UI.Wrap();
            foreach (string token in new[] { "date", "time", "yyyy", "MM", "dd", "HH", "mm", "ss", "fff", "width", "height", "n" })
                tokens.Add(UI.Btn("{" + token + "}", () => {
                    int caret = pattern.SelectionStart;
                    pattern.SelectedText = "{" + token + "}";
                    pattern.Select(caret + token.Length + 2, 0);
                    pattern.Focus();
                }));
            general.Add(tokens);
            Number(general, "History limit", s.HistoryLimit, 1, 200, v => s.HistoryLimit = v);
            general.Add(UI.Label("Editable history is opt-in for each workflow. It stores original pixels, including areas you later cover. Files are protected for your Windows account.", 12, "Muted"));

            var after = Page("After capture", "layers", "Applies to normal captures. Editor and quick actions run before saving or copying.");
            var profiles = Page("Workflows", "flashlight", "Start a workflow from the tray or assign a global hotkey by its number.");
            var chooser = new ComboBox { Name = "ProfilePicker", HorizontalAlignment = HorizontalAlignment.Stretch };
            var details = new ContentControl { HorizontalContentAlignment = HorizontalAlignment.Stretch };
            var editors = new Dictionary<Flow, StackPanel>();
            string Caption(Flow f) => $"{f.Id}. {f.Name}";
            void BuildFlow(StackPanel panel, Flow flow) {
                var title = UI.Input(flow.Name);
                title.MaxLength = 64;
                title.TextChanged += (_, __) => {
                    flow.Name = title.Text.Trim();
                    if (flow.Id != 0 && chooser.SelectedItem is ComboBoxItem item && item.Tag == flow)
                        item.Content = Caption(flow);
                };
                panel.Add(UI.Field("Name", title));
                if (flow.Id != 0)
                    SelectValue(panel, "Source", Workflow.Sources, flow.Source, v => flow.Source = v);
                Toggle(panel, "Ask what to do after each capture", flow.Quick, v => flow.Quick = v);
                Toggle(panel, "Review in the editor first", flow.Editor, v => flow.Editor = v);
                SelectValue(panel, "Clipboard", CopyModes, flow.Clipboard, v => flow.Clipboard = v);
                Section(panel, "Output");
                Toggle(panel, "Save to the capture folder", flow.Save, v => flow.Save = v);
                Toggle(panel, "Ask for a filename", flow.SaveAs, v => flow.SaveAs = v);
                if (flow.Id != 0) {
                    Entry(panel, "Folder", flow.Folder, v => flow.Folder = v.Trim(), () => UI.Folder(string.IsNullOrEmpty(flow.Folder) ? s.Folder : flow.Folder));
                    Entry(panel, "Filename", flow.Pattern, v => flow.Pattern = v.Trim());
                    SelectValue(panel, "File type", new[] { "Use default" }.Concat(Raster.Formats).ToArray(),
                        string.IsNullOrEmpty(flow.Format) ? "Use default" : flow.Format, v => flow.Format = v == "Use default" ? "" : v);
                    panel.Add(UI.Label("Leave the folder and filename blank to use General settings.", 12, "Muted"));
                }
                Toggle(panel, "Save a separate thumbnail", flow.Thumbnail, v => flow.Thumbnail = v);
                Number(panel, "Thumbnail edge", flow.ThumbnailSize, 16, 4096, v => flow.ThumbnailSize = v);
                Toggle(panel, "Show saved file in Explorer", flow.Reveal, v => flow.Reveal = v);
                Toggle(panel, "Pin to screen", flow.Pin, v => flow.Pin = v);
                Toggle(panel, "Print", flow.Print, v => flow.Print = v);
                Toggle(panel, "Keep editable history including originals", flow.History, v => flow.History = v);
                Toggle(panel, "Show completion preview", flow.Notify, v => flow.Notify = v);
                Section(panel, "Inspection");
                Toggle(panel, "Show color analysis", flow.Analyze, v => flow.Analyze = v);
                Toggle(panel, "Show recognized text", flow.ShowText, v => flow.ShowText = v);
                Toggle(panel, "Show QR contents", flow.ShowQR, v => flow.ShowQR = v);
                Section(panel, "Processing");
                SelectValue(panel, "Effect", Filters.Names, flow.Effect, v => flow.Effect = v);
                Number(panel, "Strength", flow.Strength, -100, 100, v => flow.Strength = v);
                var names = new[] { "None" }.Concat(s.Recipes.Select(recipe => recipe.Name)).ToArray();
                SelectValue(panel, "Effects preset", names, string.IsNullOrEmpty(flow.Recipe) ? "None" : flow.Recipe,
                    v => flow.Recipe = v == "None" ? "" : v);
                Toggle(panel, "Apply gradient backdrop", flow.Beautify, v => flow.Beautify = v);
                Color(panel, "Start", flow.Frame.Start, v => flow.Frame.Start = v);
                Color(panel, "End", flow.Frame.End, v => flow.Frame.End = v);
                Number(panel, "Padding", flow.Frame.Padding, 0, 3000, v => flow.Frame.Padding = v);
                Number(panel, "Corners", flow.Frame.Radius, 0, 800, v => flow.Frame.Radius = v);
                Number(panel, "Shadow", flow.Frame.Shadow, 0, 160, v => flow.Frame.Shadow = v);
                Toggle(panel, "Add a text watermark", flow.ApplyWatermark, v => flow.ApplyWatermark = v);
                Entry(panel, "Watermark", flow.Watermark, v => flow.Watermark = v);
                Section(panel, "Local action");
                Toggle(panel, "Run a program with the saved file", flow.RunApp, v => flow.RunApp = v);
                Entry(panel, "Program", flow.ExternalApp, v => flow.ExternalApp = v, () => UI.Open(win, "Application|*.exe"));
                Entry(panel, "Arguments", flow.ExternalArgs, v => flow.ExternalArgs = v);
                panel.Add(UI.Label("Use a trusted local application. Put {file} or {folder} inside double quotes. File actions require saving a copy.", 12, "Muted"));
            }

            BuildFlow(after, s.Flows[0]);
            Flow Current() => (Flow)((ComboBoxItem)chooser.SelectedItem).Tag;
            void ChooseProfile(Flow f) {
                chooser.SelectedIndex = s.Flows.IndexOf(f) - 1;
            }
            void AddProfile(Flow f) {
                chooser.Items.Add(new ComboBoxItem { Content = Caption(f), Tag = f });
            }
            void NewProfile(bool duplicate) {
                Flow original = Current();
                if (duplicate)
                    foreach (var check in checks.Where(c => c.panel == editors[original]))
                        check.apply();
                var added = s.CreateFlow(duplicate ? original : null);
                AddProfile(added);
                ChooseProfile(added);
            }
            var remove = UI.Btn("", () => {
                var f = Current();
                if (f.Id < 4)
                    return;
                int index = chooser.SelectedIndex;
                checks.RemoveAll(c => c.panel == editors[f]);
                editors.Remove(f);
                s.Flows.Remove(f);
                chooser.Items.RemoveAt(index);
                chooser.SelectedIndex = Math.Min(index, chooser.Items.Count - 1);
            }, "delete", tip: "Remove custom workflow");
            chooser.SelectionChanged += (_, __) => {
                if (chooser.SelectedIndex < 0)
                    return;
                var f = Current();
                if (!editors.TryGetValue(f, out var panel)) {
                    panel = UI.Col();
                    BuildFlow(panel, f);
                    editors.Add(f, panel);
                }
                details.Content = panel;
                remove.IsEnabled = f.Id >= 4;
            };
            foreach (var f in s.Flows.Skip(1))
                AddProfile(f);
            profiles.Add(UI.Dock(chooser, right: UI.Row(UI.Btn("New", () => NewProfile(false), "add"),
                UI.Btn("Duplicate", () => NewProfile(true), "copy"), remove)), details);
            ChooseProfile(s.Flows[1]);
            void ShowProfile(Flow f) {
                Select(pages.FindIndex(p => p.panel == (f.Id == 0 ? after : profiles)));
                if (f.Id != 0)
                    ChooseProfile(f);
            }

            var editor = Page("Editor and pins", "pin", "Editor tools stay available after you create a mark. Press V to move and resize layers.");
            Section(editor, "Editor");
            Toggle(editor, "Snap layer centers", s.Snap, v => s.Snap = v);
            Toggle(editor, "Open at 100% zoom", s.OpenActual, v => s.OpenActual = v);
            Toggle(editor, "Confirm before discarding changes", s.ConfirmExit, v => s.ConfirmExit = v);
            Toggle(editor, "Close after copying", s.CloseOnCopy, v => s.CloseOnCopy = v);
            Toggle(editor, "Remember window size and position", s.RememberWindow, v => s.RememberWindow = v);
            Color(editor, "Drawing color", s.Color, v => s.Color = v);
            Entry(editor, "ONNX model", s.OnnxPath, v => s.OnnxPath = v, () => UI.Open(win, "ONNX model|*.onnx"));
            Section(editor, "Pins");
            Number(editor, "Scale (%)", s.PinScale, 20, 500, v => s.PinScale = v);
            Number(editor, "Scale step", s.PinStep, 1, 100, v => s.PinStep = v);
            Number(editor, "Opacity (%)", s.PinOpacity, 10, 100, v => s.PinOpacity = v);
            Number(editor, "Opacity step", s.PinFade, 1, 50, v => s.PinFade = v);
            Number(editor, "Preview size", s.PinMini, 24, 420, v => s.PinMini = v);
            Toggle(editor, "Always on top", s.PinTop, v => s.PinTop = v);
            Toggle(editor, "Smooth scaling", s.PinSmooth, v => s.PinSmooth = v);
            Toggle(editor, "Show border", s.PinBorder, v => s.PinBorder = v);
            Color(editor, "Border", s.PinBorderColor, v => s.PinBorderColor = v);
            Color(editor, "Background", s.PinBackColor, v => s.PinBackColor = v);

            var scrollPage = Page("Scrolling", "screenshot", "Select just the scrolling content. Fixed toolbars and animations can interfere with matching.");
            Section(scrollPage, "Scrolling capture");
            Toggle(scrollPage, "Scroll manually", s.ManualScroll, v => s.ManualScroll = v);
            Toggle(scrollPage, "Capture upwards", s.ReverseScroll, v => s.ReverseScroll = v);
            Number(scrollPage, "Settle time (ms)", s.ScrollDelay, 100, 5000, v => s.ScrollDelay = v);
            Number(scrollPage, "Wheel steps", s.ScrollStep, 1, 20, v => s.ScrollStep = v);
            Number(scrollPage, "Maximum height", s.ScrollLimit, 256, 65535, v => s.ScrollLimit = v);
            Section(scrollPage, "Auto capture");
            Number(scrollPage, "Interval (seconds)", s.Interval, 1, 86400, v => s.Interval = v);
            Number(scrollPage, "Image count", s.AutoCount, 1, 10000, v => s.AutoCount = v);

            firstExtra = pages.Count;
            bool Russian() => System.Globalization.CultureInfo.CurrentCulture.TwoLetterISOLanguageName == "ru";
            var extra = UI.Btn(Russian() ? "Дополнительно" : "Extras", () => {
                bool open = pages[firstExtra].button.Visibility == Visibility.Visible;
                if (open && selected >= firstExtra)
                    Select(0);
                Expand(!open);
            }, "more_3", tip: "Recording and pointer options");
            extra.HorizontalContentAlignment = HorizontalAlignment.Left;
            extra.Background = Brushes.Transparent;
            extra.Foreground = UI.B("Muted");
            nav.Add(extra);
            var p = s.Pointer;
            var pointer = Page("Mouse highlight", "cursor_3", "Use Mouse highlighter in the tray or its shortcut to start. Repeat the command to stop.");
            Toggle(pointer, "Always show a halo", p.Halo, v => p.Halo = v);
            Toggle(pointer, "Primary click", p.Left, v => p.Left = v);
            Toggle(pointer, "Secondary click", p.Right, v => p.Right = v);
            Toggle(pointer, "Middle click", p.Middle, v => p.Middle = v);
            Toggle(pointer, "Expand and fade on press", p.Ripple, v => p.Ripple = v);
            Toggle(pointer, "Crosshair on release", p.Crosshair, v => p.Crosshair = v);
            Number(pointer, "Radius", p.Radius, 8, 72, v => p.Radius = v);
            Number(pointer, "Opacity (%)", p.Opacity, 5, 100, v => p.Opacity = v);
            Number(pointer, "Duration (ms)", p.Duration, 100, 3000, v => p.Duration = v);
            Color(pointer, "Halo", p.Normal, v => p.Normal = v);
            Color(pointer, "Primary", p.Primary, v => p.Primary = v);
            Color(pointer, "Secondary", p.Secondary, v => p.Secondary = v);
            Color(pointer, "Middle button", p.Auxiliary, v => p.Auxiliary = v);
            var recording = Page("Recording", "video", "Recording and video processing use FFmpeg on this computer. No images are sent to a service.");
            Section(recording, "Encoder");
            Entry(recording, "FFmpeg", s.FFmpeg, v => s.FFmpeg = v, () => UI.Open(win, "FFmpeg|ffmpeg.exe"));
            recording.Add(UI.Label("Leave blank to use ffmpeg.exe next to Picarina or on PATH.", 12, "Muted"));
            SelectValue(recording, "H.264 preset", new[] { "ultrafast", "superfast", "veryfast", "faster", "fast", "medium", "slow" }, s.FFmpegPreset, v => s.FFmpegPreset = v);
            Number(recording, "Video FPS", s.Fps, 1, 60, v => s.Fps = v);
            Number(recording, "GIF FPS", s.GifFps, 1, 30, v => s.GifFps = v);
            Number(recording, "Countdown", s.PreRoll, 0, 30, v => s.PreRoll = v);
            Toggle(recording, "Record the pointer", s.CaptureMouse, v => s.CaptureMouse = v);
            Toggle(recording, "Highlight clicks during recording", s.HighlightWhileRecording, v => s.HighlightWhileRecording = v);
            var audio = UI.Input(s.Audio);
            audio.TextChanged += (_, __) => s.Audio = audio.Text.Trim();
            var devices = UI.Btn("Find inputs", () => { }, "video");
            devices.Click += async (_, __) => {
                devices.IsEnabled = false;
                try {
                    var inputs = await Media.AudioInputs(s);
                    if (!win.IsVisible)
                        return;
                    if (inputs.Length == 0)
                        throw new InvalidOperationException("FFmpeg did not find a DirectShow audio input. Leave the field empty for silent recording.");
                    string[] choices = new[] { "No audio" }.Concat(inputs).ToArray();
                    var select = UI.Choice(choices, Array.IndexOf(choices, s.Audio));
                    UI.Form(win, "Recording input", UI.Col(select, UI.Label("Only MP4 recordings use this device.", 12, "Muted")),
                        "Use input", () => audio.Text = select.SelectedIndex == 0 ? "" : choices[select.SelectedIndex], height: 238);
                } catch (Exception ex) { if (win.IsVisible) UI.Error(ex, win); } finally { devices.IsEnabled = true; }
            };
            recording.Add(UI.Field("Audio device", UI.Dock(audio, right: devices)),
                UI.Label("Optional DirectShow input for MP4. Leave blank for silent recording.", 12, "Muted"));

            Expand(false);
            void Save() {
                foreach (var check in checks) {
                    try { check.apply(); } catch {
                        var workflow = editors.FirstOrDefault(pair => pair.Value == check.panel).Key;
                        if (workflow != null)
                            ShowProfile(workflow);
                        else
                            Select(pages.FindIndex(p => p.panel == check.panel));
                        throw;
                    }
                }
                if (!Path.IsPathRooted(s.Folder) || string.IsNullOrWhiteSpace(s.Pattern)) {
                    Select(0);
                    throw new ArgumentException("Enter a full folder path and a filename pattern.");
                }
                foreach (var f in s.Flows) {
                    try {
                        if (string.IsNullOrWhiteSpace(f.Name))
                            throw new ArgumentException("Enter a workflow name.");
                        if (!string.IsNullOrEmpty(f.Folder) && !Path.IsPathRooted(f.Folder))
                            throw new ArgumentException("Enter a full folder path in " + f.Name + ".");
                        if (f.RunApp && (!File.Exists(f.ExternalApp) || !Path.IsPathRooted(f.ExternalApp) ||
                            !string.Equals(Path.GetExtension(f.ExternalApp), ".exe", StringComparison.OrdinalIgnoreCase)))
                            throw new ArgumentException("Choose an executable for the local action in " + f.Name + ".");
                        if (f.ApplyWatermark && string.IsNullOrWhiteSpace(f.Watermark))
                            throw new ArgumentException("Enter a watermark in " + f.Name + ".");
                    } catch { ShowProfile(f); throw; }
                }
                CaptureCommand.Register(links.IsChecked == true);
                s.Save();
                foreach (var field in typeof(Settings).GetFields())
                    field.SetValue(settings, field.GetValue(s));
                win.DialogResult = true;
            }
            var cancel = UI.Btn("Cancel", win.Close);
            cancel.IsCancel = true;
            var commands = UI.Row(cancel, UI.Btn("Save settings", Save, "check", true));
            commands.HorizontalAlignment = HorizontalAlignment.Right;
            commands.Margin = new Thickness(0, 10, 0, 0);
            win.Content = UI.Box(UI.Dock(UI.Box(UI.Dock(scroll, bottom: commands), "Card", 15), left: nav), "Base", 12, 0);
            Select(0);
            return win;
        }
    }
}
