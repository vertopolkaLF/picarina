using Microsoft.Win32;
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Windows;

namespace Picarina.Studio {
    // Local integration for launchers. Accept a small command vocabulary only.
    // A URL can never supply a file path, executable, program arguments or a
    // destination. External links always require an interactive confirmation.
    sealed class CaptureCommand {
        internal string Task;
        internal int Delay;
        internal Flow Then;
        const string SchemeKey = @"Software\Classes\picarina";
        static string Handler => "\"" + Path.Combine(UI.Directory, "Picarina.Studio.exe") + "\" --link \"%1\"";
        internal static bool Registered {
            get {
                using var key = Registry.CurrentUser.OpenSubKey(SchemeKey + @"\shell\open\command");
                return string.Equals(key?.GetValue("") as string, Handler, StringComparison.OrdinalIgnoreCase);
            }
        }
        internal static void Register(bool enabled) {
            if (enabled == Registered)
                return;
            if (!enabled) {
                Registry.CurrentUser.DeleteSubKeyTree(SchemeKey, false);
                return;
            }
            using (var other = Registry.CurrentUser.OpenSubKey(SchemeKey))
                if (other != null)
                    throw new InvalidOperationException("Another application or installation already handles Picarina links.");
            using var key = Registry.CurrentUser.CreateSubKey(SchemeKey);
            key.SetValue("", "URL:Picarina");
            key.SetValue("URL Protocol", "");
            using var open = key.CreateSubKey(@"shell\open\command");
            open.SetValue("", Handler);
        }

        internal static CaptureCommand Parse(string value) {
            if (value.Length > 512 || !Uri.TryCreate(value, UriKind.Absolute, out var uri) || uri.Scheme != "picarina" ||
                uri.UserInfo.Length != 0 || uri.Fragment.Length != 0 || !uri.IsDefaultPort)
                throw new ArgumentException("Expected a local picarina:// command.");
            var c = new CaptureCommand();
            string action = (uri.Host + uri.AbsolutePath.TrimEnd('/')).ToLowerInvariant();
            var parts = action.Split('=');
            c.Task = parts[0] switch {
                "show" => "editor",
                "settings" => "settings",
                "grab/fullscreen" => "monitor",
                "grab/desktop" => "desktop",
                "grab/area" => "area",
                "grab/repeat" => "last",
                "grab/window" => "window",
                "grab/scrolling" => "scroll",
                "grab/scrolling/reverse" => "scroll-up",
                "grab/delayed" => "delayed",
                "grab/append" => "append",
                "ocr" => "ocr",
                "load/clipboard" => "clipboard",
                "load/file" => "open",
                "history" => "history",
                _ => throw new ArgumentException("Unknown Picarina command.")
            };
            if (c.Task == "delayed") {
                c.Delay = 3;
                if (parts.Length > 2 || parts.Length == 2 && (!int.TryParse(parts[1], out c.Delay) || c.Delay < 1 || c.Delay > 300))
                    throw new ArgumentException("Use a delay from 1 to 300 seconds.");
                c.Task = "area";
            } else if (parts.Length > 1)
                throw new ArgumentException("This command takes no parameters.");
            if (uri.Query.Length > 0) {
                if (!uri.Query.StartsWith("?then=", StringComparison.OrdinalIgnoreCase) ||
                    new[] { "editor", "settings", "history", "ocr", "append" }.Contains(c.Task))
                    throw new ArgumentException("Only capture and load commands accept a then list.");
                c.Then = new Flow { Clipboard = "None", Notify = false };
                foreach (string verb in Uri.UnescapeDataString(uri.Query.Substring(6)).ToLowerInvariant().Split(',')) {
                    switch (verb) {
                        case "copy":
                            c.Then.Clipboard = "Image";
                            break;
                        case "save":
                            c.Then.Save = true;
                            break;
                        case "pin":
                            c.Then.Pin = true;
                            break;
                        case "edit":
                            c.Then.Editor = true;
                            break;
                        case "thumbnail":
                            c.Then.Notify = true;
                            break;
                        default:
                            throw new ArgumentException("Use copy, save, pin, edit or thumbnail.");
                    }
                }
            }
            return c;
        }
        internal static void Run(string url, Settings settings, bool external) {
            var command = Parse(url);
            var active = Native.GetForegroundWindow();
            if (external && MessageBox.Show("Run this local Picarina action?\n\n" + url,
                "Picarina", MessageBoxButton.YesNo, MessageBoxImage.Question, MessageBoxResult.No) != MessageBoxResult.Yes)
                return;
            if (command.Then == null && external && !new[] { "settings", "editor", "history", "open", "append", "clipboard" }.Contains(command.Task))
                command.Then = new Flow { Editor = true, Clipboard = "None", Notify = false };
            switch (command.Task) {
                case "editor":
                    Workspace.Start(settings);
                    return;
                case "settings":
                    Preferences.Open(settings);
                    return;
                case "history":
                    Workspace.Browse(settings);
                    return;
                case "scroll":
                case "scroll-up":
                    LiveCapture.Scroll(settings, command.Task == "scroll-up", command.Then);
                    return;
                case "append": {
                        var original = new Document(Raster.ClipboardImage());
                        var extra = Capture.Select();
                        Workspace.Edit(settings, original, onOpen: editor => editor.AddImage(extra.Image, null));
                        return;
                    }
                case "open":
                case "clipboard": {
                        var image = command.Task == "open" ? Raster.Load(UI.Open()) : Raster.ClipboardImage();
                        if (command.Then == null)
                            Workspace.Edit(settings, new Document(image));
                        else
                            Workflow.Start("area", new CaptureFrame(new System.Drawing.Rectangle(0, 0, image.PixelWidth, image.PixelHeight), image), settings, command.Then);
                        return;
                    }
            }
            if (command.Delay != 0)
                Capture.Countdown(command.Delay);
            Workflow.Start(command.Task, Capture.Get(command.Task, active, settings), settings, command.Then);
        }
    }
}
