using System;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    static class Pins {
        const string Flag = "Picarina.PinnedImage.v1";
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool SetProp(IntPtr h, string property, IntPtr value);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr GetProp(IntPtr h, string property);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr RemoveProp(IntPtr h, string property);

        internal static void Choose(Settings settings) {
            var source = UI.Choice(new[] { "Screen region", "Clipboard", "File" });
            if (!UI.Form(null, "Pin to screen", UI.Field("Source", source), "Pin", height: 210))
                return;
            if (source.SelectedIndex == 0) {
                var capture = Capture.Select("capture-pin");
                Show(capture.Image, settings, capture.Region);
            } else
                Show(source.SelectedIndex == 1 ? Raster.ClipboardImage() : Raster.Load(UI.Open()), settings);
        }
        internal static void CloseAll() {
            Native.EnumWindows((h, _) => {
                if (GetProp(h, Flag) == new IntPtr(1))
                    Native.PostMessage(h, 0x10, IntPtr.Zero, IntPtr.Zero);
                return true;
            }, IntPtr.Zero);
        }
        internal static Window Show(BitmapSource bitmap, Settings settings, System.Drawing.Rectangle? location = null) {
            var win = UI.Window("Pinned image", 450, 340);
            win.WindowStyle = WindowStyle.None;
            win.ResizeMode = ResizeMode.NoResize;
            win.AllowsTransparency = true;
            win.Topmost = settings.PinTop;
            win.ShowInTaskbar = false;
            win.ShowActivated = false;
            win.MinWidth = win.MinHeight = 1;
            win.Background = Brushes.Transparent;
            win.WindowStartupLocation = WindowStartupLocation.Manual;
            var view = new Image { Source = bitmap, Stretch = Stretch.Fill };
            var frame = new Border { Child = view };
            double scale = settings.PinScale / 100.0;
            double oldScale = scale;
            bool mini = false;
            IntPtr handle = IntPtr.Zero;
            void Size(double factor, bool first = false) {
                scale = UI.Clamp(factor, .02, 5);
                double dpi = VisualTreeHelper.GetDpi(win).DpiScaleX;
                double width = Math.Max(16, bitmap.PixelWidth * scale / dpi), height = Math.Max(16, bitmap.PixelHeight * scale / dpi);
                double left = win.Left, top = win.Top;
                if (first) {
                    var area = SystemParameters.WorkArea;
                    left = area.Left + (area.Width - width) / 2;
                    top = area.Top + (area.Height - height) / 2;
                } else { left += (win.Width - width) / 2; top += (win.Height - height) / 2; }
                win.Width = width;
                win.Height = height;
                win.Left = left;
                win.Top = top;
                if (first && location.HasValue && handle != IntPtr.Zero)
                    Native.SetWindowPos(handle, IntPtr.Zero, location.Value.X, location.Value.Y,
                        (int)Math.Round(width * dpi), (int)Math.Round(height * dpi), 0x14);
            }
            void Apply() {
                win.Topmost = settings.PinTop;
                win.Opacity = UI.Clamp(settings.PinOpacity / 100.0, .1, 1);
                frame.BorderBrush = UI.BrushOf(settings.PinBorderColor);
                frame.BorderThickness = new Thickness(settings.PinBorder ? 1 : 0);
                frame.Background = UI.BrushOf(settings.PinBackColor);
                RenderOptions.SetBitmapScalingMode(view, settings.PinSmooth ? BitmapScalingMode.HighQuality : BitmapScalingMode.NearestNeighbor);
            }
            void Reset() { mini = false; Size(1); win.Opacity = 1; }
            void Step(int direction, bool fade) {
                if (fade)
                    win.Opacity = UI.Clamp(win.Opacity + direction * settings.PinFade / 100.0, .1, 1);
                else { mini = false; Size(UI.Clamp(scale + direction * settings.PinStep / 100.0, .2, 5)); }
            }
            void Edit() => Workspace.Edit(settings, new Document(bitmap));
            void Copy() => Raster.Copy(bitmap);
            var tools = UI.Box(UI.Row(
                UI.Btn("", Copy, "copy", tip: "Copy original"),
                UI.Btn("", Reset, "restore", tip: "Reset scale and opacity"),
                UI.Btn("", Edit, "edit", tip: "Open editor"),
                UI.Btn("", Preferences.Open, "settings_3", tip: "Pin options"),
                UI.Btn("", win.Close, "close", tip: "Close")), "Panel", 3, 10);
            tools.Visibility = Visibility.Collapsed;
            tools.VerticalAlignment = VerticalAlignment.Top;
            tools.HorizontalAlignment = HorizontalAlignment.Center;
            tools.Margin = new Thickness(4);
            win.Content = new Grid().Add(frame, tools);
            Preferences.Listen(win, settings, Apply);
            win.SourceInitialized += (_, __) => {
                handle = new WindowInteropHelper(win).Handle;
                SetProp(handle, Flag, new IntPtr(1));
                Apply();
                Size(scale, true);
            };
            win.Closed += (_, __) => { if (handle != IntPtr.Zero) RemoveProp(handle, Flag); };
            win.MouseEnter += (_, __) => { if (win.Width >= 226 && win.Height >= 80) tools.Visibility = Visibility.Visible; };
            win.MouseLeave += (_, __) => tools.Visibility = Visibility.Collapsed;
            view.MouseLeftButtonDown += (_, e) => {
                if (e.ClickCount == 2) {
                    if (!mini) { oldScale = scale; Size((double)settings.PinMini / Math.Max(bitmap.PixelWidth, bitmap.PixelHeight)); } else
                        Size(oldScale);
                    mini = !mini;
                    tools.Visibility = Visibility.Collapsed;
                } else if (e.LeftButton == MouseButtonState.Pressed)
                    win.DragMove();
            };
            view.MouseDown += (_, e) => { if (e.ChangedButton == MouseButton.Middle) Reset(); };
            view.MouseRightButtonUp += (_, __) => win.Close();
            win.MouseWheel += (_, e) => Step(Math.Sign(e.Delta), Keyboard.Modifiers.HasFlag(ModifierKeys.Control));
            win.KeyDown += (_, e) => UI.Try(() => {
                bool ctrl = Keyboard.Modifiers.HasFlag(ModifierKeys.Control);
                int by = Keyboard.Modifiers.HasFlag(ModifierKeys.Shift) ? 10 : 1;
                switch (e.Key) {
                    case Key.Escape:
                        win.Close();
                        break;
                    case Key.C when ctrl:
                        Copy();
                        break;
                    case Key.S when ctrl:
                        Store.SaveAs(win, bitmap, settings);
                        break;
                    case Key.E:
                        Edit();
                        break;
                    case Key.D0:
                        Reset();
                        break;
                    case Key.Left:
                        win.Left -= by;
                        break;
                    case Key.Right:
                        win.Left += by;
                        break;
                    case Key.Up:
                        win.Top -= by;
                        break;
                    case Key.Down:
                        win.Top += by;
                        break;
                    case Key.OemPlus:
                    case Key.Add:
                        Step(1, ctrl);
                        break;
                    case Key.OemMinus:
                    case Key.Subtract:
                        Step(-1, ctrl);
                        break;
                }
            }, win);
            win.Show();
            return win;
        }
    }
}
