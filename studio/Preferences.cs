using System;
using System.IO;
using System.Windows;

namespace Picarina.Studio {
    static class Preferences {
        internal static readonly string[] CopyModes = { "Image", "None", "File", "File path", "Folder path", "OCR text", "QR contents" };

        internal static void Open() {
            using var process = System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(
                Path.Combine(UI.Directory, "picarina.exe"), "--capture-settings") { UseShellExecute = false });
        }

        // Keep existing editor and pin windows in sync with the separate settings process.
        internal static void Listen(Window owner, Settings settings, Action refresh = null) {
            owner.Loaded += Start;
            void Start(object sender, RoutedEventArgs args) {
                owner.Loaded -= Start;
                Directory.CreateDirectory(Store.Root);
                var watcher = new FileSystemWatcher(Store.Root, Path.GetFileName(Store.Config));
                void Reload(object source, FileSystemEventArgs e) {
                    owner.Dispatcher.BeginInvoke(new Action(() => {
                        if (!owner.IsLoaded) return;
                        try {
                            var current = Settings.Load();
                            foreach (var field in typeof(Settings).GetFields())
                                field.SetValue(settings, field.GetValue(current));
                            refresh?.Invoke();
                        } catch (IOException) { }
                    }));
                }
                watcher.Created += Reload;
                watcher.Changed += Reload;
                watcher.Renamed += Reload;
                owner.Closed += (_, __) => watcher.Dispose();
                watcher.EnableRaisingEvents = true;
            }
        }
    }
}
