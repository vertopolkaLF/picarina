using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    sealed class Flow {
        public int Id;
        public string Source = "Area", Folder = "", Pattern = "", Format = "";
        public string Name = "Default", Clipboard = "Image", Effect = "Original", Recipe = "";
        public bool Quick, Editor, Save, SaveAs, Pin, Print, Thumbnail, Reveal, History, Notify = true;
        public int Strength = 20, ThumbnailSize = 320;
        public bool Beautify = false, ApplyWatermark = false, Analyze, ShowText, ShowQR;
        public string Watermark = "", ExternalApp = "", ExternalArgs = "\"{file}\"";
        public bool RunApp;
        public Backdrop Frame = new Backdrop { Mode = 3 };
    }

    sealed class Settings {
        public string Folder = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyPictures), "Picarina");
        public string Pattern = "Screenshot {yyyy}-{MM}-{dd} {HH}-{mm}-{ss}", Format = "png", FFmpeg = "", Audio = "";
        public int Quality = 92, HistoryLimit = 30, Delay = 3, Fps = 30, GifFps = 12, PreRoll = 3;
        public int ScrollDelay = 450, ScrollLimit = 30000, ScrollStep = 3, Interval = 5, AutoCount = 10;
        // These preferences are edited by the native settings form and read from JSON.
        public bool Adjust = false, AutoDetect = false, Cursor = false, HideLens = false, JoinLines = false;
        public bool ManualScroll = false, ReverseScroll = false, CaptureMouse = true, HighlightWhileRecording = false;
        public string OcrLanguage = "";
        public int OcrScale = 0;
        public bool ReviewOcr = false, CopyReviewedText = false;
        public bool Snap = true, ConfirmExit = true, OpenActual = false, RememberWindow = false, CloseOnCopy = false;
        public string Color = "#FF535F", ColorFormat = "HEX", FFmpegPreset = "veryfast", OnnxPath = "";
        public List<string> ToolOrder = new List<string>();
        public List<string> HiddenTools = new List<string>();
        public Dictionary<string, string> ToolKeys = new Dictionary<string, string>();
        public bool SingleColumn;
        public string DefaultAction = "Select";
        public PointerOptions Pointer = new PointerOptions();
        public int PinScale = 100, PinOpacity = 100, PinStep = 10, PinFade = 5, PinMini = 104;
        public bool PinSmooth = true, PinTop = true, PinBorder = false;
        public string PinBorderColor = "#78A8FF", PinBackColor = "#0E1016";
        public List<Recipe> Recipes = new List<Recipe>();
        public int NextFlowId = 4;
        public List<Flow> Flows = new List<Flow> { new Flow(), new Flow { Id=1, Name="Review", Editor=true },
            new Flow { Id=2, Name="Archive", Save=true, Clipboard="File path" },
            new Flow { Id=3, Name="Reference", Pin=true, Clipboard="None" } };

        internal Flow CreateFlow(Flow original = null) {
            if (Flows.Count >= 257 || NextFlowId > 60000)
                throw new InvalidOperationException("Remove a workflow before adding more.");
            var flow = original == null ? new Flow() : Store.Json().Deserialize<Flow>(Store.Json().Serialize(original));
            flow.Id = NextFlowId++;
            flow.Name = original == null ? $"Workflow {flow.Id}" : original.Name.Substring(0, Math.Min(48, original.Name.Length)) + " copy";
            Flows.Add(flow);
            return flow;
        }
        internal Flow FindFlow(int id) => Flows.FirstOrDefault(f => f.Id == id) ??
            throw new InvalidOperationException("This workflow has been removed. Choose a different workflow for this shortcut.");
        internal Settings ForOutput(Flow flow) {
            var output = (Settings)MemberwiseClone();
            if (!string.IsNullOrWhiteSpace(flow.Folder))
                output.Folder = flow.Folder;
            if (!string.IsNullOrWhiteSpace(flow.Pattern))
                output.Pattern = flow.Pattern;
            if (Raster.Formats.Contains(flow.Format))
                output.Format = flow.Format;
            return output;
        }
        public bool HasWorkflow {
            get {
                Flow f = Flows[0];
                return f.Quick || f.Editor || f.Save || f.SaveAs || f.Pin || f.Print || f.History ||
                    f.Thumbnail || f.Reveal || f.Clipboard != "Image" || !f.Notify || f.Effect != "Original" || !string.IsNullOrEmpty(f.Recipe) ||
                    f.Beautify || f.ApplyWatermark || f.RunApp || f.Analyze || f.ShowText || f.ShowQR;
            }
        }
        internal static Settings Load() {
            if (!File.Exists(Store.Config))
                return new Settings();
            var settings = Store.Json().Deserialize<Settings>(File.ReadAllText(Store.Config));
            if (settings?.Flows == null || settings.Flows.Count < 4 || settings.Flows.Count > 257 || settings.Flows.Any(f => f == null))
                throw new InvalidDataException("Capture preferences are incomplete.");
            // Old preferences identified the first three profiles by position.
            for (int i = 0; i < 4; ++i)
                settings.Flows[i].Id = i;
            if (settings.Flows.Any(f => f.Id < 0 || f.Id > 60000) || settings.Flows.Select(f => f.Id).Distinct().Count() != settings.Flows.Count)
                throw new InvalidDataException("Invalid workflow identifiers.");
            settings.NextFlowId = Math.Max(settings.NextFlowId, settings.Flows.Max(f => f.Id) + 1);
            settings.HistoryLimit = UI.Clamp(settings.HistoryLimit, 1, 200);
            settings.Quality = UI.Clamp(settings.Quality, 1, 100);
            if (!Raster.Formats.Contains(settings.Format))
                settings.Format = "png";
            return settings;
        }
        internal void Save() {
            Store.Write(Store.Config, Encoding.UTF8.GetBytes(Store.Json().Serialize(this)));
            // The native tray can read the names without starting the CLR. A UTF-16
            // BOM keeps non-Latin names intact on every Windows code page.
            var names = new StringBuilder("\uFEFF[Workflows]\r\n");
            foreach (var f in Flows.Skip(1)) {
                string name = new string((f.Name ?? "").Where(c => !char.IsControl(c)).Take(64).ToArray()).Trim();
                names.Append(f.Id.ToString(CultureInfo.InvariantCulture)).Append('=').Append(name).Append("\r\n");
            }
            Store.Write(Path.Combine(Store.Root, "Workflows.ini"), Encoding.Unicode.GetBytes(names.ToString()));
            Store.Set("Adjust", Adjust);
            Store.Set("AutoDetect", AutoDetect);
            Store.Set("Cursor", Cursor);
            Store.Set("HideLens", HideLens);
            Store.Set("Workflow", HasWorkflow);
        }
    }

    static class Store {
        internal static string Root = Path.Combine(Environment.GetEnvironmentVariable("LOCALAPPDATA") ??
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Picarina");
        internal static string Config => Path.Combine(Root, "Capture.json");
        static string Ini => Path.Combine(Root, "Capture.ini");
        internal static string Archive => Path.Combine(Root, "History");
        internal static JavaScriptSerializer Json() => new JavaScriptSerializer { MaxJsonLength = 16 * 1024 * 1024, RecursionLimit = 32 };
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
        static extern int GetPrivateProfileString(string section, string name, string fallback, StringBuilder output, int size, string file);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
        static extern bool WritePrivateProfileString(string section, string name, string value, string file);
        internal static void Set(string key, bool value) => Set(key, value ? "1" : "0");
        internal static void Set(string key, string value) {
            Directory.CreateDirectory(Root);
            if (!WritePrivateProfileString("Capture", key, value, Ini))
                throw new IOException("Could not save capture preferences.");
        }
        internal static string Get(string key) {
            var value = new StringBuilder(512);
            GetPrivateProfileString("Capture", key, "", value, value.Capacity, Ini);
            return value.ToString();
        }
        internal static void Write(string file, byte[] data) {
            string dir = Path.GetDirectoryName(Path.GetFullPath(file));
            Directory.CreateDirectory(dir);
            string temp = Path.Combine(dir, ".picarina-" + Guid.NewGuid().ToString("N") + ".tmp");
            try {
                File.WriteAllBytes(temp, data);
                if (File.Exists(file))
                    File.Replace(temp, file, null);
                else
                    File.Move(temp, file);
            } finally {
                if (File.Exists(temp))
                    File.Delete(temp);
            }
        }
        internal static string Name(string pattern, int w, int h, int index = 1, DateTime? time = null) {
            var dt = time ?? DateTime.Now;
            string name = Regex.Replace(pattern ?? "", @"\{(yyyy|yy|MM|dd|HH|mm|ss|fff|width|height|n|date|time)\}", match =>
                match.Groups[1].Value switch {
                    "width" => w.ToString(CultureInfo.InvariantCulture),
                    "height" => h.ToString(CultureInfo.InvariantCulture),
                    "n" => index.ToString("000", CultureInfo.InvariantCulture),
                    "date" => dt.ToString("yyyy-MM-dd"),
                    "time" => dt.ToString("HH-mm-ss"),
                    _ => dt.ToString(match.Groups[1].Value, CultureInfo.InvariantCulture)
                });
            foreach (var c in Path.GetInvalidFileNameChars())
                name = name.Replace(c, '_');
            name = name.Substring(0, Math.Min(140, name.Length)).Trim().TrimEnd('.');
            if (name.Length == 0)
                name = "Screenshot";
            if (Regex.IsMatch(name, @"^(con|prn|aux|nul|com[0-9]|lpt[0-9])(\.|$)", RegexOptions.IgnoreCase))
                name = "_" + name;
            return name;
        }
        // No preflight File.Exists race: two simultaneous hotkeys must produce two files.
        internal static FileStream Reserve(string directory, string name, string suffix) {
            if (string.IsNullOrWhiteSpace(directory))
                throw new ArgumentException("Choose a destination folder.");
            Directory.CreateDirectory(directory);
            for (int i = 1; i <= 10000; ++i) {
                string path = Path.Combine(directory, name + (i == 1 ? "" : $" ({i})") + suffix);
                try { return new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None); } catch (IOException) when (File.Exists(path)) { }
            }
            throw new IOException("Choose a different filename or folder.");
        }
        internal static string Unique(string directory, string name, string suffix, byte[] bytes) {
            using var stream = Reserve(directory, name, suffix);
            try {
                stream.Write(bytes, 0, bytes.Length);
                stream.Flush();
                return stream.Name;
            } catch {
                stream.Dispose();
                File.Delete(stream.Name);
                throw;
            }
        }
        internal static string Save(BitmapSource image, Settings settings, string suffix = "", int index = 1) {
            string name = Name(settings.Pattern, image.PixelWidth, image.PixelHeight, index) + suffix;
            return Unique(settings.Folder, name, "." + settings.Format, Raster.Encode(image, "." + settings.Format, settings.Quality));
        }
        internal static string SaveAs(System.Windows.Window owner, BitmapSource image, Settings settings) {
            string name = Name(settings.Pattern, image.PixelWidth, image.PixelHeight);
            string path = UI.Save(owner, name, Raster.SaveFilter, settings.Folder, Array.IndexOf(Raster.Formats, settings.Format) + 1);
            Write(path, Raster.Encode(image, Path.GetExtension(path), settings.Quality));
            return path;
        }
    }

    static class History {
        const int Version = 2;
        const int MaxBytes = 192 * 1024 * 1024;
        sealed class Description {
            public Backdrop Background;
            public List<Mark> Marks;
        }
        internal static IEnumerable<string> Files() => Directory.Exists(Store.Archive)
            ? Directory.EnumerateFiles(Store.Archive, "*.pic").Where(f => Regex.IsMatch(Path.GetFileName(f), @"^\d{21}-[a-f0-9]{32}\.pic$"))
                .OrderByDescending(f => f, StringComparer.Ordinal).ToArray()
            : Array.Empty<string>();
        internal static byte[] Project(Document doc) {
            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream, Encoding.UTF8, true);
            void Asset(BitmapSource image) {
                if (image == null) { writer.Write(0); return; }
                var bytes = Raster.Encode(image, ".png");
                if (stream.Length + bytes.Length > MaxBytes)
                    throw new InvalidOperationException("This capture is too large for edit history.");
                writer.Write(bytes.Length);
                writer.Write(bytes);
            }
            writer.Write(Version);
            writer.Write(Store.Json().Serialize(new Description { Background = doc.Background, Marks = doc.Marks }));
            Asset(doc.Source);
            Asset(doc.Background.Image);
            foreach (var mark in doc.Marks) { Asset(mark.Asset); Asset(mark.Mask); }
            return stream.ToArray();
        }
        internal static string Save(Document doc, int limit, string replace = null) {
            var bytes = ProtectedData.Protect(Project(doc), null, DataProtectionScope.CurrentUser);
            Directory.CreateDirectory(Store.Archive);
            string name = DateTime.UtcNow.ToString("yyyyMMddHHmmssfffffff", CultureInfo.InvariantCulture)
                       + "-" + Guid.NewGuid().ToString("N") + ".pic";
            string file = Path.Combine(Store.Archive, name);
            Store.Write(file, bytes);
            var files = Files().ToArray();
            if (replace != null && files.Contains(replace))
                File.Delete(replace);
            foreach (var old in files.Where(p => p != replace).Skip(UI.Clamp(limit, 1, 200)))
                File.Delete(old);
            return file;
        }
        internal static Document Read(string file, bool project = false) {
            if (new FileInfo(file).Length > MaxBytes + 1048576)
                throw new InvalidDataException("Invalid project size.");
            byte[] bytes = File.ReadAllBytes(file);
            return Unpack(project ? bytes : ProtectedData.Unprotect(bytes, null, DataProtectionScope.CurrentUser));
        }
        internal static Document Unpack(byte[] payload) {
            using var stream = new MemoryStream(payload);
            using var reader = new BinaryReader(stream);
            int version = reader.ReadInt32();
            if (version < 1 || version > Version)
                throw new InvalidDataException("Unsupported project version.");
            var desc = Store.Json().Deserialize<Description>(reader.ReadString());
            if (desc?.Background == null || desc.Marks == null || desc.Marks.Count > 4096)
                throw new InvalidDataException("Invalid project.");
            int budget = 128 * 1024 * 1024;
            BitmapSource Asset() {
                int length = reader.ReadInt32();
                if (length == 0)
                    return null;
                if (length < 0 || length > stream.Length - stream.Position)
                    throw new InvalidDataException();
                using var input = new MemoryStream(reader.ReadBytes(length));
                var asset = Raster.Decode(input);
                budget -= asset.PixelWidth * asset.PixelHeight;
                if (budget < 0)
                    throw new InvalidDataException("This project contains too many pixels.");
                return asset;
            }
            var doc = new Document(Asset() ?? throw new InvalidDataException()) { Background = desc.Background, Marks = desc.Marks };
            doc.Background.Image = Asset();
            if (doc.Background.Mode < 0 || doc.Background.Mode > 4 || doc.Background.Shadow < 0 || doc.Background.Shadow > 160 ||
                doc.Background.Margin < 0 || doc.Background.Margin > 6000 || doc.Background.Padding < 0 || doc.Background.Padding > 6000 ||
                doc.Background.Radius < 0 || doc.Background.Radius > 6000)
                throw new InvalidDataException("Invalid project frame.");
            Renderer.FrameBounds(doc.W, doc.H, doc.Background);
            foreach (var m in doc.Marks) {
                if (m == null || m.Style == null || m.Points == null || m.Points.Count % 2 != 0 || m.Points.Count > 1000000 ||
                    m.Text == null || m.Text.Length > 65536 || m.Font == null || !Regex.IsMatch(m.Font, @"^[\p{L}0-9 ._-]{1,80}$") ||
                    !Enum.IsDefined(typeof(Tool), m.Kind) || m.Width < 0 || m.Width > 4096 || m.Size < 0 || m.Size > 8192 ||
                    new[] { m.X, m.EndX, m.Y, m.EndY, m.Size, m.Width, m.Bend, m.SourceX, m.SourceY, m.Radius, m.Zoom, m.Opacity }
                        .Concat(m.Points).Any(v => double.IsNaN(v) || Math.Abs(v) > 1000000))
                    throw new InvalidDataException("Invalid layer data.");
                m.Asset = Asset();
                if (version >= 2)
                    m.Mask = Asset();
            }
            if (stream.Position != stream.Length)
                throw new InvalidDataException("Unexpected project data.");
            return doc;
        }
    }
}
