using System;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;
using Microsoft.Win32;

internal static class Updater {
    // Older clients enforce a fixed filename and an exact ZIP manifest.
#if LEGACY
    internal const string AssetName = "PicPaster-portable.zip";
#else
    internal const string AssetName = "Picarina-portable.zip";
#endif
    internal const string UninstallKey = @"Software\Microsoft\Windows\CurrentVersion\Uninstall\PicPaster_is1";
    const int Limit = 256 * 1024 * 1024;
    internal static readonly string[] Files = {
#if LEGACY
        "picpaster.exe", "PicPaster.Update.exe", "picpaster_codecs.dll",
#else
        "picarina.exe", "Picarina.Update.exe", "picarina_codecs.dll",
#endif
        "Codecs-LICENSES.txt", "release.txt",
        "assets/fonts/GoogleSans-Regular.ttf", "assets/fonts/GoogleSans-Medium.ttf",
        "assets/fonts/GoogleSans-SemiBold.ttf", "assets/fonts/GoogleSans-Bold.ttf",
        "assets/fonts/GoogleSans-OFL.txt"
    };
    internal class Asset {
        public string name { get; set; }
        public string digest { get; set; }
        public string browser_download_url { get; set; }
    }
    internal class Release {
        public string tag_name { get; set; }
        public bool draft { get; set; }
        public bool prerelease { get; set; }
        public Asset[] assets { get; set; }
    }

    static void Require(bool ok) {
        if (!ok) throw new InvalidDataException();
    }

    internal static Asset Select(Release release, string repo, string current) {
        Require(!release.draft && !release.prerelease &&
            Regex.IsMatch(release.tag_name, @"\Av(0|[1-9]\d{0,4})(\.(0|[1-9]\d{0,4})){2}\z"));
        if (new Version(release.tag_name.Substring(1)) <= new Version(current)) return null;
        Asset asset = release.assets.Single(a => a.name == AssetName);
        Require(asset.browser_download_url == "https://github.com/" + repo + "/releases/download/" +
            release.tag_name + "/" + AssetName && Regex.IsMatch(asset.digest, @"\Asha256:[a-f0-9]{64}\z"));
        return asset;
    }

    static void Download(string url, Stream dest, int limit) {
        var request = (HttpWebRequest)WebRequest.Create(url);
        request.UserAgent = "Picarina/" + Build.Version;
        request.Timeout = 30000;
        request.ReadWriteTimeout = 30000;
        using (var response = request.GetResponse())
        using (var input = response.GetResponseStream()) {
            Require(response.ResponseUri.Scheme == "https" && response.ContentLength <= limit);
            var buffer = new byte[65536];
            int count;
            while ((count = input.Read(buffer, 0, buffer.Length)) > 0) {
                limit -= count;
                Require(limit >= 0);
                dest.Write(buffer, 0, count);
            }
        }
    }

    internal static void Stage(Stream zip, string digest, string dir, string version) {
        zip.Position = 0;
        using (var sha = SHA256.Create())
            Require("sha256:" + BitConverter.ToString(sha.ComputeHash(zip)).Replace("-", "").ToLowerInvariant() == digest);
        zip.Position = 0;
        using (var archive = new ZipArchive(zip, ZipArchiveMode.Read, true)) {
            Require(archive.Entries.Count == Files.Length && archive.Entries.Sum(e => e.Length) <= Limit);
            foreach (string name in Files) {
                var entry = archive.Entries.Single(e => e.FullName == name);
                Require(entry.Length > 0);
                string target = Path.Combine(dir, name);
                Directory.CreateDirectory(Path.GetDirectoryName(target));
                using (var output = new FileStream(target, FileMode.CreateNew))
                using (var input = entry.Open()) input.CopyTo(output);
            }
        }
        Require(File.ReadAllText(Path.Combine(dir, "release.txt")).Trim() == version);
    }

    internal static RegistryKey Installed(string root, string key) {
        using (var hkcu = RegistryKey.OpenBaseKey(RegistryHive.CurrentUser, RegistryView.Registry64))
        using (var info = hkcu.OpenSubKey(key)) {
            if (info == null) return null;
            string path = info.GetValue("InstallLocation") as string;
            if (String.IsNullOrEmpty(path) || !String.Equals(Path.GetFullPath(path).TrimEnd('\\'),
                Path.GetFullPath(root).TrimEnd('\\'), StringComparison.OrdinalIgnoreCase)) return null;
            return hkcu.OpenSubKey(key, true);
        }
    }

    // Stage and backups are on the same volume as the destination. Roll back in reverse order.
    internal static void Apply(string root, string stage, string version, RegistryKey installed, Action restart) {
        string backup = Path.Combine(stage, "previous");
        string old = installed == null ? null : (string)installed.GetValue("DisplayVersion");
        int done = 0;
        try {
            foreach (string name in Files) {
                string dest = Path.Combine(root, name), source = Path.Combine(stage, name);
                string saved = Path.Combine(backup, name);
                Directory.CreateDirectory(Path.GetDirectoryName(saved));
                Directory.CreateDirectory(Path.GetDirectoryName(dest));
                if (File.Exists(dest)) File.Replace(source, dest, saved);
                else File.Move(source, dest);
                done++;
            }
            if (installed != null) installed.SetValue("DisplayVersion", version);
            restart();
        } catch {
            while (done > 0) {
                string name = Files[--done], dest = Path.Combine(root, name), saved = Path.Combine(backup, name);
                if (File.Exists(saved)) File.Replace(saved, dest, null);
                else File.Delete(dest);
            }
            if (installed != null) {
                if (old == null) installed.DeleteValue("DisplayVersion", false);
                else installed.SetValue("DisplayVersion", old);
            }
            throw;
        }
    }

    static void Signal(string value) {
        byte[] bytes = Encoding.ASCII.GetBytes(value);
        var stdout = Console.OpenStandardOutput();
        stdout.Write(bytes, 0, bytes.Length);
        stdout.Flush();
    }

    static int Main(string[] args) {
        return Run(args, Build.Repo, Build.Version, Download);
    }

    internal static int Run(string[] args, string repo, string current, Action<string, Stream, int> download) {
        string root = AppDomain.CurrentDomain.BaseDirectory;
        string stage = null;
        bool committing = false;
        try {
            Require(args.Length == 3 && args[2] == current && (args[0] == "install" || args[0] == "check"));
            Require(Regex.IsMatch(repo, @"\A[A-Za-z0-9-]+/[A-Za-z0-9_.-]+\z"));
            using (var parent = Process.GetProcessById(Int32.Parse(args[1]))) {
                string exe = parent.MainModule.FileName;
                Require(String.Equals(Path.Combine(root, Files[0]), exe, StringComparison.OrdinalIgnoreCase));
                ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
                Release release;
                using (var json = new MemoryStream()) {
                    download("https://api.github.com/repos/" + repo + "/releases/latest", json, 2097152);
                    release = new JavaScriptSerializer().Deserialize<Release>(Encoding.UTF8.GetString(json.ToArray()));
                }
                Asset asset = Select(release, repo, current);
                if (asset == null) return 0;
                string version = release.tag_name.Substring(1);
                if (args[0] == "check") { Signal(version); return 0; }
                stage = Path.Combine(root, ".update-" + Guid.NewGuid().ToString("N"));
                Directory.CreateDirectory(stage);
                using (var zip = new FileStream(Path.Combine(stage, "release.zip"), FileMode.CreateNew)) {
                    download(asset.browser_download_url, zip, Limit);
                    Stage(zip, asset.digest, stage, version);
                }
                foreach (string dir in new[] { "assets", "assets/fonts" }) {
                    string path = Path.Combine(root, dir);
                    if (Directory.Exists(path)) Require((File.GetAttributes(path) & FileAttributes.ReparsePoint) == 0);
                }
                using (var key = Installed(root, UninstallKey)) {
                    Signal("R");
                    int answer = Console.OpenStandardInput().ReadByte();
                    if (answer != 'V' && answer != 'B') return 1;
                    Require(parent.WaitForExit(120000));
                    committing = true;
                    Action<string> start = flags => Process.Start(new ProcessStartInfo(exe, flags) {
                        WorkingDirectory = root, UseShellExecute = false, CreateNoWindow = true
                    });
                    try {
                        Apply(root, stage, version, key, () => start(answer == 'V' ? "" : "--background"));
                        committing = false;
                    } catch {
                        start("--update-failed --background");
                        throw;
                    }
                }
            }
            return 0;
        } catch { return 1; }
        finally {
            if (!committing && stage != null && Directory.Exists(stage))
                try { Directory.Delete(stage, true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        }
    }
}
