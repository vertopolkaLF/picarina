using System;
using System.IO;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Web.Script.Serialization;

class TestFeed {
    static int Main(string[] args) {
        using (var archive = new MemoryStream()) {
            using (var zip = new ZipArchive(archive, ZipArchiveMode.Create, true)) {
                foreach (string file in Updater.Files) {
                    using (var output = zip.CreateEntry(file).Open()) {
                        if (file.EndsWith(".exe")) {
                            using (var src = File.OpenRead(file)) src.CopyTo(output);
                        } else using (var text = new StreamWriter(output)) text.Write("1.1.0");
                    }
                }
            }
            var bytes = archive.ToArray();
            using (var hash = SHA256.Create()) {
                var release = new Updater.Release { tag_name = "v1.1.0", assets = new[] {
                    new Updater.Asset { name = Updater.AssetName,
                        digest = "sha256:" + BitConverter.ToString(hash.ComputeHash(bytes)).Replace("-", "").ToLowerInvariant(),
                        browser_download_url = "https://github.com/test/app/releases/download/v1.1.0/" + Updater.AssetName }
                }};
                return Updater.Run(args, "test/app", "1.0.0", (url, dest, limit) => {
                    if (url.EndsWith(".zip")) dest.Write(bytes, 0, bytes.Length);
                    else {
                        var json = System.Text.Encoding.UTF8.GetBytes(new JavaScriptSerializer().Serialize(release));
                        dest.Write(json, 0, json.Length);
                    }
                });
            }
        }
    }
}
