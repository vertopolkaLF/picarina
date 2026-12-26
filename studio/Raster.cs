using System;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    // All document coordinates are physical pixels. Never inherit the DPI or
    // metadata of a source file when rendering/exporting a new bitmap.
    static class Raster {
        public const int MaxPixels = 64 * 1024 * 1024;
        internal const string SaveFilter = "PNG|*.png|JPEG|*.jpg;*.jpeg|WebP|*.webp|BMP|*.bmp|GIF|*.gif|TIFF|*.tif;*.tiff|AVIF|*.avif|JPEG XL|*.jxl|Windows icon|*.ico";
        public static readonly string[] Formats = { "png", "jpg", "webp", "bmp", "gif", "tiff", "avif", "jxl", "ico" };

        internal static int Size(int w, int h) {
            if (w < 1 || h < 1 || (long)w * h > MaxPixels || w > 65535 || h > 65535)
                throw new ArgumentException("Choose an image up to 64 megapixels and 65,535 pixels per side.");
            return w * h * 4;
        }
        internal static BitmapSource From(byte[] data, int w, int h) {
            if (Size(w, h) != data.Length)
                throw new InvalidDataException("Unexpected image size.");
            var bitmap = BitmapSource.Create(w, h, 96, 96, PixelFormats.Bgra32, null, data, w * 4);
            bitmap.Freeze();
            return bitmap;
        }
        internal static BitmapSource Draw(int width, int height, Action<DrawingContext> draw) {
            Size(width, height);
            var dv = new DrawingVisual();
            using (var dc = dv.RenderOpen())
                draw(dc);
            var image = new RenderTargetBitmap(width, height, 96, 96, PixelFormats.Pbgra32);
            image.Render(dv);
            image.Freeze();
            return image;
        }
        internal static byte[] Pixels(BitmapSource source) {
            var data = new byte[Size(source.PixelWidth, source.PixelHeight)];
            if (source.Format != PixelFormats.Bgra32)
                source = new FormatConvertedBitmap(source, PixelFormats.Bgra32, null, 0);
            source.CopyPixels(data, source.PixelWidth * 4, 0);
            return data;
        }
        internal static BitmapSource Clean(BitmapSource source) => From(Pixels(source), source.PixelWidth, source.PixelHeight);
        internal static BitmapSource Solid(int w, int h, Color color) =>
            Draw(w, h, dc => dc.DrawRectangle(new SolidColorBrush(color), null, new Rect(0, 0, w, h)));
        internal static BitmapSource Scale(BitmapSource bitmap, int w, int h) {
            Size(w, h);
            if (w == bitmap.PixelWidth && h == bitmap.PixelHeight)
                return bitmap;
            var resized = new TransformedBitmap(bitmap, new ScaleTransform((double)w / bitmap.PixelWidth, (double)h / bitmap.PixelHeight));
            return Clean(resized);
        }
        internal static BitmapSource Fit(BitmapSource bitmap, int edge, bool enlarge = false) {
            double factor = (double)edge / Math.Max(bitmap.PixelWidth, bitmap.PixelHeight);
            if (factor >= 1 && !enlarge)
                return bitmap;
            return Scale(bitmap, Math.Max(1, (int)Math.Round(bitmap.PixelWidth * factor)),
                                  Math.Max(1, (int)Math.Round(bitmap.PixelHeight * factor)));
        }
        internal static BitmapSource Crop(BitmapSource src, Int32Rect region) {
            Size(region.Width, region.Height);
            return Clean(new CroppedBitmap(src, region));
        }
        internal static BitmapSource Rotate(BitmapSource src, int degrees) =>
            Clean(new TransformedBitmap(src, new RotateTransform(degrees)));
        internal static BitmapSource Flip(BitmapSource src, bool horizontal) =>
            Clean(new TransformedBitmap(src, new ScaleTransform(horizontal ? -1 : 1, horizontal ? 1 : -1)));

        [DllImport("picarina_codecs.dll", CallingConvention = CallingConvention.Cdecl)]
        static extern UIntPtr pp_convert(int format, int quality, byte[] input, UIntPtr length, [In, Out] int[] dimensions);
        [DllImport("picarina_codecs.dll", CallingConvention = CallingConvention.Cdecl)]
        static extern int pp_take([Out] byte[] output, UIntPtr length);
        static byte[] Convert(int format, byte[] data, int[] dimensions, int quality = 90) {
            var length = pp_convert(format, quality, data, (UIntPtr)data.Length, dimensions);
            if (length.ToUInt64() == 0 || length.ToUInt64() > MaxPixels * 4L)
                throw new InvalidDataException("The image codec could not process this image.");
            var result = new byte[(int)length.ToUInt32()];
            if (pp_take(result, length) == 0)
                throw new InvalidDataException("Could not read image data.");
            return result;
        }
        static void Swap(byte[] data) {
            for (int i = 0; i < data.Length; i += 4) {
                byte b = data[i];
                data[i] = data[i + 2];
                data[i + 2] = b;
            }
        }
        static int Codec(string ext) => ext.ToLowerInvariant() switch {
            ".avif" => 1,
            ".tiff" => 2,
            ".tif" => 2,
            ".jxl" => 3,
            ".webp" => 4,
            ".svg" => 5,
            _ => 0
        };
        internal static BitmapSource Load(string path) {
            var fi = new FileInfo(path);
            if (!fi.Exists || fi.Length > MaxPixels * 4L)
                throw new InvalidDataException("Choose an image file up to 256 MB.");
            string ext = fi.Extension;
            int id = Codec(ext);
            if (id != 0 && id != 2) {
                var sizes = new int[2];
                var data = Convert(id, File.ReadAllBytes(path), sizes);
                Swap(data);
                return From(data, sizes[0], sizes[1]);
            }
            using var file = fi.OpenRead();
            return Decode(file);
        }
        internal static BitmapSource Decode(Stream file) {
            var decoder = BitmapDecoder.Create(file, BitmapCreateOptions.PreservePixelFormat, BitmapCacheOption.OnDemand);
            var frame = decoder.Frames.OrderByDescending(x => (long)x.PixelWidth * x.PixelHeight).First();
            var bitmap = Clean(frame);
            try {
                if (frame.Metadata is BitmapMetadata meta && meta.GetQuery("/app1/ifd/{ushort=274}") is ushort orientation) {
                    if (orientation == 2 || orientation == 5 || orientation == 7)
                        bitmap = Flip(bitmap, true);
                    if (orientation == 4)
                        bitmap = Flip(bitmap, false);
                    if (orientation == 3)
                        bitmap = Rotate(bitmap, 180);
                    if (orientation == 5 || orientation == 8)
                        bitmap = Rotate(bitmap, -90);
                    if (orientation == 6 || orientation == 7)
                        bitmap = Rotate(bitmap, 90);
                }
            } catch (Exception e) when (e is NotSupportedException || e is ArgumentException || e is COMException) { }
            return bitmap;
        }
        internal static BitmapSource ClipboardImage() {
            var data = Clipboard.GetDataObject();
            if (data?.GetData("PNG") is Stream png) {
                if (png.CanSeek)
                    png.Position = 0;
                return Decode(png);
            }
            if (data?.GetData(DataFormats.FileDrop) is string[] files && files.Length != 0)
                return Load(files[0]);
            var image = Clipboard.GetImage();
            if (image == null)
                throw new InvalidOperationException("Copy an image or an image file first.");
            return Clean(image);
        }
        internal static void Copy(BitmapSource bitmap) {
            var data = new DataObject();
            data.SetData("PNG", new MemoryStream(Encode(bitmap, ".png")));
            data.SetImage(Flatten(bitmap));
            Clipboard.SetDataObject(data, true);
        }
        static BitmapSource Flatten(BitmapSource bitmap) => Draw(bitmap.PixelWidth, bitmap.PixelHeight, dc => {
            var r = new Rect(0, 0, bitmap.PixelWidth, bitmap.PixelHeight);
            dc.DrawRectangle(Brushes.White, null, r);
            dc.DrawImage(bitmap, r);
        });
        internal static byte[] Encode(BitmapSource bitmap, string ext, int quality = 92) {
            ext = ext.ToLowerInvariant();
            int codec = Codec(ext);
            if (codec > 0 && codec < 5) {
                var data = Pixels(bitmap);
                Swap(data);
                return Convert(codec, data, new[] { bitmap.PixelWidth, bitmap.PixelHeight }, quality);
            }
            if (ext == ".ico")
                return Icon(bitmap);
            BitmapEncoder encoder = ext switch {
                ".png" => new PngBitmapEncoder(),
                ".jpg" or ".jpeg" => new JpegBitmapEncoder { QualityLevel = UI.Clamp(quality, 1, 100) },
                ".gif" => new GifBitmapEncoder(),
                ".bmp" => new BmpBitmapEncoder(),
                _ => throw new ArgumentException("Unsupported output extension. Pick one of the listed formats.")
            };
            if (encoder is JpegBitmapEncoder || encoder is BmpBitmapEncoder)
                bitmap = Flatten(bitmap);
            using var stream = new MemoryStream();
            encoder.Frames.Add(BitmapFrame.Create(bitmap));
            encoder.Save(stream);
            return stream.ToArray();
        }
        static byte[] Icon(BitmapSource src) {
            int[] sides = { 16, 24, 32, 48, 64, 128, 256 };
            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream);
            writer.Write((ushort)0);
            writer.Write((ushort)1);
            writer.Write((ushort)sides.Length);
            int offset = 6 + 16 * sides.Length;
            foreach (int side in sides) {
                var scaled = Fit(src, side, true);
                var image = Draw(side, side, dc => dc.DrawImage(scaled, new Rect(
                    (side - scaled.PixelWidth) / 2, (side - scaled.PixelHeight) / 2, scaled.PixelWidth, scaled.PixelHeight)));
                var png = Encode(image, ".png");
                writer.Write((byte)side);
                writer.Write((byte)side);
                writer.Write((ushort)0);
                writer.Write((ushort)1);
                writer.Write((ushort)32);
                writer.Write(png.Length);
                writer.Write(offset);
                var index = stream.Position;
                stream.Position = offset;
                writer.Write(png);
                offset += png.Length;
                stream.Position = index;
            }
            return stream.ToArray();
        }

        internal static void Print(BitmapSource bitmap) {
            var dlg = new PrintDialog();
            if (dlg.ShowDialog() != true)
                throw new OperationCanceledException();
            var image = new Image { Source = bitmap, Stretch = Stretch.Uniform };
            var size = new Size(dlg.PrintableAreaWidth, dlg.PrintableAreaHeight);
            image.Measure(size);
            image.Arrange(new Rect(size));
            dlg.PrintVisual(image, "Picarina capture");
        }
    }
}
