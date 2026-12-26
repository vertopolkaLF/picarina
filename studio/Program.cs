using System;
using System.IO;
using System.Linq;
using System.Windows;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Media.Imaging;

[assembly: DefaultDllImportSearchPaths(DllImportSearchPath.ApplicationDirectory | DllImportSearchPath.System32)]

namespace Picarina.Studio {
    internal static partial class Program {
        [STAThread]
        public static int Main(string[] args) {
            var app = new Application { ShutdownMode = ShutdownMode.OnExplicitShutdown };
            try {
                UI.Initialize(app);
                app.DispatcherUnhandledException += (_, e) => {
                    e.Handled = true;
                    if (!(e.Exception is OperationCanceledException))
                        UI.Error(e.Exception, app.Windows.OfType<Window>().FirstOrDefault(x => x.IsActive));
                };
                Dispatch(args);
                return BloodUI.Run(app);
            } catch (OperationCanceledException) { return 0; } catch (Exception ex) { UI.Error(ex); return 1; }
        }

        // Commands with no frame are also available from the main executable.
        static void Dispatch(string[] args) {
            var prefs = Settings.Load();
            if (args.Length == 2 && (args[0] == "--run" || args[0] == "--link")) {
                CaptureCommand.Run(args[1], prefs, args[0] == "--link");
                return;
            }
            if (args.Length == 2 && args[0] == "--edit") { Workspace.Open(prefs, args[1]); return; }
            if (args.Length == 7 && args[0] == "--frame") {
                var frame = Capture.Mapped(args);
                if (args[1].StartsWith("card-", StringComparison.Ordinal) && int.TryParse(args[1].Substring(5), out int choice))
                    Workflow.Start("area", frame, prefs, Workflow.CardFlow(choice, prefs));
                else
                    Workflow.Start(args[1], frame, prefs);
                return;
            }
            string command = args.Length == 0 ? "editor" : args[0] == "--task" && args.Length >= 2 ? args[1] : args[0].TrimStart('-');
            IntPtr active = args.Length == 3 && long.TryParse(args[2], out long hwnd) ? new IntPtr(hwnd) : Native.GetForegroundWindow();
            if (command.StartsWith("workflow-", StringComparison.Ordinal) && int.TryParse(command.Substring(9), out var profileId) && profileId > 0) {
                Workflow.RunProfile(profileId, active, prefs);
                return;
            }
            switch (command) {
                case "capture-edit":
                case "quick":
                case "capture-save":
                case "capture-pin":
                case "window":
                case "windows":
                case "monitor":
                case "monitors":
                case "last":
                case "custom":
                case "delay":
                case "area":
                case "desktop":
                case "annotate":
                case "ocr":
                case "qr":
                case "color":
                case "ruler":
                    Workflow.Start(command, Capture.Get(command, active, prefs), prefs);
                    break;
                case "scroll-up":
                    LiveCapture.Scroll(prefs, true);
                    break;
                case "delay3":
                    Capture.Countdown(3);
                    Workflow.Start("area", Capture.Select(), prefs);
                    break;
                case "scroll":
                    LiveCapture.Scroll(prefs);
                    break;
                case "auto":
                    LiveCapture.Auto(prefs);
                    break;
                case "record":
                case "gif":
                    Media.Record(prefs, command == "gif");
                    break;
                case "editor":
                    Workspace.Start(prefs);
                    break;
                case "project":
                    Workspace.Open(prefs, UI.Open(null, "Picarina project|*.picarina"));
                    break;
                case "save-clipboard": {
                        var image = Raster.ClipboardImage();
                        string path = Store.Save(image, prefs);
                        Workflow.Toast(image, Path.GetFileName(path), prefs, file: path);
                        break;
                    }
                case "analyze":
                    ImageTools.Analyze(Raster.Load(UI.Open()));
                    break;
                case "contact-sheet":
                    ImageTools.ContactSheet(prefs);
                    break;
                case "batch-effects":
                    EffectPresets.Batch(prefs);
                    break;
                case "remove-meta":
                    ImageTools.Strip(prefs);
                    break;
                case "clipboard":
                    Workspace.Edit(prefs, new Document(Raster.ClipboardImage()));
                    break;
                case "history":
                    Workspace.Browse(prefs);
                    break;
                case "restore":
                    Workspace.Restore(prefs);
                    break;
                case "pin":
                    Pins.Choose(prefs);
                    break;
                case "pin-clipboard":
                    Pins.Show(Raster.ClipboardImage(), prefs);
                    break;
                case "pin-file":
                    Pins.Show(Raster.Load(UI.Open()), prefs);
                    break;
                case "unpin":
                    Pins.CloseAll();
                    break;
                case "combine":
                    ImageTools.Combine(prefs);
                    break;
                case "compare":
                    ImageTools.Compare(prefs);
                    break;
                case "split":
                    ImageTools.Split(prefs);
                    break;
                case "batch":
                case "thumbnails":
                case "watermark":
                case "icon":
                    ImageTools.Batch(prefs, command);
                    break;
                case "remove-background":
                case "effects":
                case "beautify":
                    Workspace.Edit(prefs, new Document(Raster.Load(UI.Open())), onOpen: editor => {
                        if (command == "remove-background")
                            editor.RemoveBackground();
                        else if (command == "effects")
                            editor.Effects();
                        else
                            editor.BackdropDialog();
                    });
                    break;
                case "video-thumbs":
                    Media.VideoSheet(prefs);
                    break;
                case "video":
                case "trim":
                    Media.ConvertVideo(command, prefs);
                    break;
                case "gif-trim":
                    GifTrim.Open(prefs);
                    break;
                case "gif-maker":
                    Media.MakeGif(prefs);
                    break;
                case "play":
                    Media.Play();
                    break;
                case "qr-file":
                case "qr-screen":
                case "screen-text":
                case "clipboard-ocr": {
                        var image = command == "qr-file" ? Raster.Load(UI.Open()) : command == "clipboard-ocr" ? Raster.ClipboardImage() :
                            Capture.Grab(Capture.ScreenArea, false).Image;
                        bool qr = command == "qr-file" || command == "qr-screen";
                        if (!qr) { OcrReview.Show(image, prefs); break; }
                        string value = Recognition.QR(image);
                        if (string.IsNullOrWhiteSpace(value))
                            throw new InvalidOperationException("No QR code found.");
                        UI.Report(null, "QR contents", value);
                        break;
                    }
                case "qr-make":
                    DataTools.GenerateQR(prefs);
                    break;
                case "palette":
                    DataTools.ColorPicker(prefs);
                    break;
                case "highlighter":
                    PointerHighlight.Toggle(prefs.Pointer);
                    break;
                case "hash":
                    DataTools.HashDialog();
                    break;
                case "index":
                    DirectoryIndex.Show();
                    break;
                case "metadata":
                    DataTools.Metadata(prefs);
                    break;
                case "clipboard-view":
                    DataTools.ClipboardView(prefs);
                    break;
                case "inspect":
                    SystemTools.Inspect();
                    break;
                case "borderless":
                    SystemTools.Borderless();
                    break;
                case "monitor-test":
                    SystemTools.MonitorTest();
                    break;
                case "network":
                    SystemTools.Network();
                    break;
                case "watch":
                    SystemTools.Watch(prefs);
                    break;
                case "capture-settings":
                    Preferences.Open();
                    break;
                case "local-ocr":
                    string input = UI.Open();
                    OcrReview.Show(Raster.Load(input), prefs, sourcePath: input);
                    break;
                default:
                    throw new ArgumentException("Unknown capture command.");
            }
        }
    }
}
