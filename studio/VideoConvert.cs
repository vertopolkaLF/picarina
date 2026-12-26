using System;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Controls;

namespace Picarina.Studio {
    static partial class Media {
        // Expose known encoder/extension pairs, not a free-form FFmpeg command.
        internal static readonly (string name, string codec, string ext)[] Encoders ={
            ("H.264  ·  MP4","libx264","mp4"), ("H.265 / HEVC  ·  MP4","libx265","mp4"),
            ("VP9  ·  WebM","libvpx-vp9","webm"), ("VP8  ·  WebM","libvpx","webm"),
            ("AV1  ·  MKV","libaom-av1","mkv"), ("H.264  ·  MKV","libx264","mkv"),
            ("MPEG-4 / Xvid  ·  AVI","libxvid","avi"),
            ("Animated GIF","gif","gif"), ("Animated WebP","libwebp_anim","webp"), ("Animated PNG","apng","apng"),
            ("NVIDIA NVENC  ·  H.264","h264_nvenc","mp4"), ("NVIDIA NVENC  ·  HEVC","hevc_nvenc","mp4"),
            ("Intel Quick Sync  ·  H.264","h264_qsv","mp4"), ("Intel Quick Sync  ·  HEVC","hevc_qsv","mp4"),
            ("AMD AMF  ·  H.264","h264_amf","mp4"), ("AMD AMF  ·  HEVC","hevc_amf","mp4")
        };

        internal static string ConvertArgs(string source, string output, string format, double start, double duration,
                                           int width, int fps, int quality, string codec = null, int bitrate = 0, bool mute = false) {
            string Num(double n) => n.ToString("0.###", CultureInfo.InvariantCulture);
            if (start < 0 || duration < 0 || width < 0 || width > 8192 || fps < 1 || fps > 120 || quality < 0 || quality > 51 ||
                bitrate < 0 || bitrate > 1000000)
                throw new ArgumentOutOfRangeException("Invalid video settings.");
            string seek = start > 0 ? "-ss " + Num(start) + " " : "";
            string limit = duration > 0 ? "-t " + Num(duration) + " " : "";
            string common = seek + "-protocol_whitelist file,pipe -i " + Quote(source) + " " + limit;
            string scale = width > 0 ? $"scale={width}:-2," : "";
            string filter = scale + "pad=ceil(iw/2)*2:ceil(ih/2)*2";
            if (format == "png")
                return common + $"-vf \"thumbnail=24,scale={Math.Max(80, width)}:-1,tile=4x3:padding=5:margin=5\" -frames:v 1 " + Quote(output);
            codec ??= format == "mkv" ? "libx264" : Encoders.FirstOrDefault(c => c.ext == format).codec;
            if (codec == null || !Encoders.Any(e => e.ext == format && e.codec == codec))
                throw new ArgumentException("Select an encoder for this container.");
            string options;
            if (format == "gif")
                options = $"-an -filter_complex \"fps={fps},{scale}{GifFilter}\" -loop 0";
            else if (format == "webp")
                options = $"-an -vf \"fps={fps},{filter}\" -c:v libwebp_anim -loop 0";
            else if (format == "apng")
                options = $"-an -vf \"fps={fps},{scale}format=rgba\" -c:v apng -plays 0 -f apng";
            else {
                string rate = bitrate > 0 ? $"-b:v {bitrate}k" : codec switch {
                    "libx264" or "libx265" => $"-crf {quality}",
                    "libaom-av1" or "libvpx-vp9" => $"-crf {quality} -b:v 0",
                    "libvpx" => $"-crf {Math.Max(4, quality)} -b:v 4M",
                    "libxvid" => $"-q:v {UI.Clamp(quality / 2, 1, 31)}",
                    "h264_nvenc" or "hevc_nvenc" => $"-rc vbr -cq {Math.Max(1, quality)} -b:v 0",
                    "h264_qsv" or "hevc_qsv" => $"-global_quality {Math.Max(1, quality)}",
                    "h264_amf" or "hevc_amf" => $"-rc cqp -qp_i {quality} -qp_p {quality}",
                    _ => throw new ArgumentException("Unsupported video encoder.")
                };
                string speed = codec switch {
                    "libaom-av1" => " -cpu-used 6 -row-mt 1 -threads 4",
                    "libx265" => " -x265-params pools=4:log-level=error",
                    _ => ""
                };
                string audio = mute ? "-an" : format == "webm" ? "-c:a libopus" : format == "avi" ? "-c:a libmp3lame" : "-c:a aac";
                string pixel = codec.EndsWith("_qsv", StringComparison.Ordinal) ? "nv12" : "yuv420p";
                options = $"-vf \"{filter}\" -c:v {codec} -pix_fmt {pixel} {rate}{speed} {audio}";
            }
            return common + options + " " + Quote(output);
        }

        internal static void ConvertVideo(string command, Settings prefs) {
            string source = UI.Open(null, Videos);
            if (command == "trim" && Path.GetExtension(source).Equals(".gif", StringComparison.OrdinalIgnoreCase)) {
                GifTrim.Open(prefs, source);
                return;
            }
            string exe = Encoder(prefs);
            if (command == "trim") {
                TrimVideo(exe, source);
                return;
            }
            var encoder = UI.Choice(Encoders.Select(e => e.name));
            var start = UI.Input("0");
            var duration = UI.Input("0");
            var width = UI.Input("0");
            var fps = UI.Input(prefs.GifFps.ToString());
            var quality = UI.Input("20");
            var rateControl = UI.Choice(new[] { "Constant quality", "Target bitrate" });
            var kbps = UI.Input("4000");
            var mute = UI.Check("Remove audio");
            var reveal = UI.Check("Show output file in Explorer");
            var help = UI.Label("", 12, "Muted");
            void Refresh() {
                string ext = Encoders[encoder.SelectedIndex].ext;
                bool animated = ext == "apng" || ext == "webp" || ext == "gif";
                rateControl.IsEnabled = mute.IsEnabled = !animated;
                kbps.IsEnabled = !animated && rateControl.SelectedIndex == 1;
                quality.IsEnabled = !animated && rateControl.SelectedIndex == 0;
                fps.IsEnabled = animated;
                help.Text = animated ? "Animation has no sound. FPS controls its playback sampling rate." :
                    encoder.SelectedIndex >= 10 ? "Hardware encoding requires a compatible device, driver and FFmpeg build." :
                    "A lower quality number increases visual quality. Start and length accept seconds or hh:mm:ss.fff.";
            }
            encoder.SelectionChanged += (_, __) => Refresh();
            rateControl.SelectionChanged += (_, __) => Refresh();
            Refresh();
            var panel = UI.Col(UI.Label(Path.GetFileName(source), 13, "Tint"), UI.Field("Video encoder", encoder),
                UI.Field("Rate control", rateControl), UI.Field("Quality (0–51)", quality), UI.Field("Bitrate (kb/s)", kbps),
                UI.Field("Animation FPS", fps), help, UI.Field("Start", start), UI.Field("Length (0 = all)", duration),
                UI.Field("Width (0 = source)", width), mute, reveal);
            double from = 0, length = 0;
            int size = 0, rate = 0, crf = 0, bitrate = 0;
            if (!UI.Form(null, "Convert video", panel, "Save as", () => {
                if (!ReadTime(start.Text, out from) || !ReadTime(duration.Text, out length))
                    throw new ArgumentException("Enter non-negative times in seconds or hh:mm:ss.fff.");
                size = UI.Number(width, 0, 8192);
                rate = fps.IsEnabled ? UI.Number(fps, 1, 120) : 12;
                crf = quality.IsEnabled ? UI.Number(quality, 0, 51) : 20;
                bitrate = kbps.IsEnabled ? UI.Number(kbps, 1, 1000000) : 0;
            }, width: 598, height: 630))
                return;
            var choice = Encoders[encoder.SelectedIndex];
            string output = UI.Save(null, Path.GetFileNameWithoutExtension(source) + "-processed",
                choice.ext.ToUpperInvariant() + "|*." + choice.ext, Path.GetDirectoryName(source));
            ExportWithProgress(exe, source, output, choice.ext,
                temp => ConvertArgs(source, temp, choice.ext, from, length, size, rate, crf, choice.codec, bitrate, mute.IsChecked == true), reveal.IsChecked == true);
        }
    }
}
