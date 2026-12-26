using System;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    static class Recognition {
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        delegate int Word(IntPtr ctx, uint line, IntPtr rect, IntPtr word, UIntPtr count);
        [DllImport("picarina_codecs.dll", CallingConvention = CallingConvention.Cdecl)]
        static extern int pp_ocr_options(byte[] gray, int w, int h, IntPtr ctx, Word emit, byte[] language, UIntPtr count, int factor);
        [DllImport("picarina_codecs.dll", CallingConvention = CallingConvention.Cdecl)]
        static extern int pp_qr(byte[] gray, int w, int h, [Out] ushort[] result, UIntPtr capacity);
        [DllImport("picarina_codecs.dll", CallingConvention = CallingConvention.Cdecl)]
        static extern int pp_qr_make(byte[] input, UIntPtr length, int level, [Out] byte[] output, UIntPtr capacity);

        static byte[] Gray(BitmapSource src) {
            var data = Raster.Pixels(src);
            var result = new byte[data.Length / 4];
            for (int i = 0; i < data.Length; i += 4) {
                int y = (data[i + 2] * 77 + data[i + 1] * 150 + data[i] * 29 + 128) >> 8;
                result[i / 4] = (byte)(255 - (255 - y) * data[i + 3] / 255);
            }
            return result;
        }
        internal static string QR(BitmapSource src) {
            if (src.PixelWidth < 8 || src.PixelHeight < 8)
                return "";
            var image = Raster.Fit(src, 4096);
            var output = new ushort[65536];
            int n = pp_qr(Gray(image), image.PixelWidth, image.PixelHeight, output, (UIntPtr)output.Length);
            if (n < 0)
                throw new InvalidOperationException("QR reader unavailable.");
            var strings = new string(output.Select(c => (char)c).ToArray());
            return string.Join(Environment.NewLine, strings.Split(new[] { '\0' }, StringSplitOptions.RemoveEmptyEntries).Take(n));
        }

        internal static string Text(BitmapSource source, Settings prefs) =>
            Text(source, prefs.JoinLines, null, prefs.OcrLanguage, prefs.OcrScale);
        internal static string Text(BitmapSource source, bool join, List<Rect> rectangles = null, string language = "", int factor = 0) {
            var image = Raster.Fit(source, 4096);
            var gray = Gray(image);
            // Windows OCR and its DPAPI cache use WinRT async operations.
            // Complete them in the MTA, outside WPF's single-threaded apartment.
            return System.Threading.Tasks.Task.Run(() => ReadWords(gray, image.PixelWidth, image.PixelHeight,
                (double)source.PixelWidth / image.PixelWidth, join, rectangles, language, factor)).GetAwaiter().GetResult();
        }
        static string ReadWords(byte[] gray, int width, int height, double scale, bool join, List<Rect> rectangles, string tag, int factor) {
            var language = Encoding.UTF8.GetBytes(tag ?? "");
            var text = new StringBuilder();
            uint previous = 0;
            if (pp_ocr_options(gray, width, height, IntPtr.Zero, (_, line, box, value, count) => {
                if (text.Length != 0)
                    text.Append(join || line == previous ? " " : Environment.NewLine);
                previous = line;
                text.Append(Marshal.PtrToStringUni(value, (int)count.ToUInt32()));
                if (rectangles != null) {
                    var coords = new float[4];
                    Marshal.Copy(box, coords, 0, 4);
                    rectangles.Add(new Rect(scale * coords[0], scale * coords[1], scale * Math.Max(0, coords[2] - coords[0]), scale * Math.Max(0, coords[3] - coords[1])));
                }
                return 1;
            }, language, (UIntPtr)language.Length, UI.Clamp(factor, 0, 4)) == 0)
                throw new InvalidOperationException("Windows OCR could not read this image. Select an installed recognition language or try Automatic.");
            return text.ToString();
        }

        internal static BitmapSource Generate(string text, int level = 1, int scale = 8) {
            var utf8 = Encoding.UTF8.GetBytes(text);
            var code = new byte[177 * 177];
            int n = pp_qr_make(utf8, (UIntPtr)utf8.Length, level, code, (UIntPtr)code.Length);
            if (n == 0)
                throw new ArgumentException("Enter some text or shorten the QR payload.");
            int side = (n + 8) * UI.Clamp(scale, 1, 32);
            scale = side / (n + 8);
            var pixels = new byte[Raster.Size(side, side)];
            for (int y = 0; y < side; ++y)
                for (int x = 0; x < side; ++x) {
                    int row = y / scale - 4, col = x / scale - 4;
                    byte c = (byte)(row >= 0 && col >= 0 && row < n && col < n && code[row * n + col] != 0 ? 0 : 255);
                    int i = (y * side + x) * 4;
                    pixels[i] = pixels[i + 1] = pixels[i + 2] = c;
                    pixels[i + 3] = 255;
                }
            return Raster.From(pixels, side, side);
        }
    }
}
