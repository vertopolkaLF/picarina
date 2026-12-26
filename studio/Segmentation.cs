using System;
using System.IO;
using System.Linq;
using System.Windows.Media.Imaging;
using Windows.AI.MachineLearning;

namespace Picarina.Studio {
    // Models are supplied by the user. No model fetch or remote inference.
    static class Segmentation {
        internal static BitmapSource Remove(BitmapSource source, string file, int device) {
            if (!File.Exists(file) || !string.Equals(Path.GetExtension(file), ".onnx", StringComparison.OrdinalIgnoreCase))
                throw new ArgumentException("Choose a local ONNX model first.");
            using var model = LearningModel.LoadFromFilePath(Path.GetFullPath(file));
            if (model.InputFeatures.Count != 1 || !(model.InputFeatures[0] is TensorFeatureDescriptor input) ||
                input.Shape.Count != 4 || input.Shape[1] != 3 || input.TensorKind != TensorKind.Float)
                throw new InvalidDataException("Choose a foreground model with one float RGB input in NCHW order.");
            int w = Dimension(input.Shape[3]), h = Dimension(input.Shape[2]);
            var src = Raster.Pixels(Raster.Scale(source, w, h));
            var floats = new float[w * h * 3];
            for (int i = 0; i < w * h; ++i) {
                floats[i] = (src[i * 4 + 2] / 255f - .485f) / .229f;
                floats[i + w * h] = (src[i * 4 + 1] / 255f - .456f) / .224f;
                floats[i + w * h * 2] = (src[i * 4] / 255f - .406f) / .225f;
            }
            using var data = TensorFloat.CreateFromArray(new long[] { 1, 3, h, w }, floats);
            TensorFloat Run(LearningModelDeviceKind kind) {
                using var session = new LearningModelSession(model, new LearningModelDevice(kind));
                var binding = new LearningModelBinding(session);
                binding.Bind(input.Name, data);
                var result = session.Evaluate(binding, "Picarina");
                return result.Outputs[model.OutputFeatures[0].Name] as TensorFloat ??
                    throw new InvalidDataException("The first model output must be a float mask.");
            }
            TensorFloat mask;
            try { mask = Run(device == 1 ? LearningModelDeviceKind.Cpu : LearningModelDeviceKind.DirectX); } catch when (device == 0) { mask = Run(LearningModelDeviceKind.Cpu); }
            using (mask) {
                if (mask.Shape.Count < 2)
                    throw new InvalidDataException("Invalid foreground mask.");
                int width = Dimension(mask.Shape[mask.Shape.Count - 1]), height = Dimension(mask.Shape[mask.Shape.Count - 2]);
                var output = mask.GetAsVectorView().ToArray();
                if (output.Length != width * height)
                    throw new InvalidDataException("Expected a single foreground mask.");
                var pixels = new byte[Raster.Size(width, height)];
                float low = output.Min(), high = output.Max();
                if (high - low < 1e-6)
                    throw new InvalidDataException("The model did not find a foreground subject.");
                for (int i = 0; i < output.Length; ++i) {
                    byte shade = (byte)UI.Clamp(255 * (output[i] - low) / (high - low), 0, 255);
                    pixels[i * 4] = pixels[i * 4 + 1] = pixels[i * 4 + 2] = shade;
                    pixels[i * 4 + 3] = 255;
                }
                var alpha = Raster.Pixels(Raster.Scale(Raster.From(pixels, width, height), source.PixelWidth, source.PixelHeight));
                var result = Raster.Pixels(source);
                for (int i = 0; i < result.Length; i += 4) {
                    result[i + 3] = (byte)((result[i + 3] * alpha[i] + 127) / 255);
                    if (result[i + 3] == 0)
                        result[i] = result[i + 1] = result[i + 2] = 0;
                }
                return Raster.From(result, source.PixelWidth, source.PixelHeight);
            }
        }
        static int Dimension(long value) {
            if (value == -1)
                return 1024;
            if (value < 1 || value > 4096)
                throw new InvalidDataException("Unsupported model dimensions.");
            return (int)value;
        }
    }
}
