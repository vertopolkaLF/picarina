using System;
using System.IO;
using System.IO.Compression;
using System.Security.Cryptography;
using Microsoft.Win32;

class UpdaterTests {
    static void Check(bool ok) { if (!ok) throw new Exception("Assertion failed"); }
    static void Reject(Action f) {
        try { f(); } catch (InvalidDataException) { return; }
        throw new Exception("Invalid release accepted");
    }
    static string Hash(Stream s) {
        s.Position = 0;
        using (var sha = SHA256.Create())
            return "sha256:" + BitConverter.ToString(sha.ComputeHash(s)).Replace("-", "").ToLowerInvariant();
    }
    static MemoryStream Package(bool unsafePath) {
        var s = new MemoryStream();
        using (var zip = new ZipArchive(s, ZipArchiveMode.Create, true)) {
            foreach (string name in Updater.Files)
                using (var writer = new StreamWriter(zip.CreateEntry(name).Open()))
                    writer.Write(name == "release.txt" ? "1.10.0" : "new");
            if (unsafePath) zip.CreateEntry("../outside");
        }
        return s;
    }
    static int Main(string[] args) {
        string id = Guid.NewGuid().ToString("N");
        string key = @"Software\PicPasterTests-" + id;
        string root = Path.Combine(Path.GetTempPath(), "PicPaster Tests " + id);
        string stage = Path.Combine(root, "stage");
        Directory.CreateDirectory(root);
        try {
            if (args.Length == 2) {
                using (var zip = File.OpenRead(args[0])) Updater.Stage(zip, Hash(zip), stage, args[1]);
                Console.WriteLine("Release archive verified");
                return 0;
            }
            var asset = new Updater.Asset { name = Updater.AssetName, digest = "sha256:" + new string('0',64),
                browser_download_url = "https://github.com/test/app/releases/download/v1.10.0/" + Updater.AssetName };
            var release = new Updater.Release { tag_name = "v1.10.0", assets = new[] {new Updater.Asset {name="setup.exe"}, asset} };
            Check(Updater.Select(release, "test/app", "1.9.9") == asset);
            Check(Updater.Select(release, "test/app", "1.10.0") == null);
            Check(Updater.Select(release, "test/app", "2.0.0") == null);
            Reject(() => Updater.Select(release, "other/app", "1.0.0"));
            release.prerelease = true;
            Reject(() => Updater.Select(release, "test/app", "1.0.0"));
            using (var zip = Package(true)) Reject(() => Updater.Stage(zip, Hash(zip), stage, "1.10.0"));
            using (var zip = Package(false)) {
                Reject(() => Updater.Stage(zip, "bad", stage, "1.10.0"));
                Updater.Stage(zip, Hash(zip), stage, "1.10.0");
            }
            string exe = Path.Combine(root, "picpaster.exe");
            File.WriteAllText(exe, "old");
            File.WriteAllText(Path.Combine(root, "other"), "mine");
            using (var info = Registry.CurrentUser.CreateSubKey(key)) {
                info.SetValue("InstallLocation", root + "\\");
                info.SetValue("DisplayVersion", "1.9.9");
                Check(Updater.Installed(stage, key) == null);
                using (var installed = Updater.Installed(root, key)) {
                    Check(installed != null);
                    Reject(() => Updater.Apply(root, stage, "1.10.0", installed, () => {throw new InvalidDataException();}));
                    Check(File.ReadAllText(exe) == "old" && !File.Exists(Path.Combine(root, "release.txt")));
                    Check((string)info.GetValue("DisplayVersion") == "1.9.9");
                    using (var zip = Package(false)) Updater.Stage(zip, Hash(zip), stage, "1.10.0");
                    Updater.Apply(root, stage, "1.10.0", installed, () => {});
                    Check((string)info.GetValue("DisplayVersion") == "1.10.0");
                    Check(File.ReadAllText(exe) == "new" && File.ReadAllText(Path.Combine(root, "other")) == "mine");
                }
            }
            string portable = Path.Combine(root, "portable");
            using (var zip = Package(false)) Updater.Stage(zip, Hash(zip), stage, "1.10.0");
            Updater.Apply(portable, stage, "1.10.0", null, () => {});
            Check(File.ReadAllText(Path.Combine(portable, "picpaster.exe")) == "new");
            Console.WriteLine("Updater tests passed");
            return 0;
        } catch (Exception e) { Console.Error.WriteLine(e); return 1; }
        finally {
            Registry.CurrentUser.DeleteSubKey(key, false);
            Directory.Delete(root, true);
        }
    }
}
