using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    static class Native {
        [StructLayout(LayoutKind.Sequential)]
        struct Rect { public int Left, Top, Right, Bottom; }
        [StructLayout(LayoutKind.Sequential)]
        struct CursorInfo { public int Size, Flags; public IntPtr Handle; public Point Position; }
        [StructLayout(LayoutKind.Sequential)]
        struct IconInfo { public int Icon, X, Y; public IntPtr Mask, Color; }
        internal delegate bool EnumCallback(IntPtr window, IntPtr state);
        [DllImport("user32.dll")] internal static extern IntPtr GetForegroundWindow();
        [DllImport("user32.dll")] internal static extern uint GetClipboardSequenceNumber();
        [DllImport("user32.dll")] internal static extern bool EnumWindows(EnumCallback callback, IntPtr data);
        [DllImport("user32.dll")] internal static extern bool IsWindowVisible(IntPtr hwnd);
        [DllImport("user32.dll")] internal static extern bool IsWindow(IntPtr hwnd);
        [DllImport("user32.dll")] internal static extern bool IsIconic(IntPtr hwnd);
        [DllImport("user32.dll")] internal static extern IntPtr GetShellWindow();
        [DllImport("user32.dll")] internal static extern IntPtr WindowFromPoint(Point pt);
        [DllImport("user32.dll")] internal static extern IntPtr GetAncestor(IntPtr hwnd, int flags);
        [DllImport("user32.dll")] internal static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint process);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] internal static extern int GetWindowText(IntPtr hwnd, StringBuilder title, int size);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] internal static extern int GetClassName(IntPtr hwnd, StringBuilder name, int size);
        [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr hwnd, out Rect rect);
        [DllImport("user32.dll")] internal static extern bool SetWindowDisplayAffinity(IntPtr hwnd, uint affinity);
        [DllImport("user32.dll")] internal static extern bool SetWindowPos(IntPtr hwnd, IntPtr after, int x, int y, int width, int height, uint flags);
        [DllImport("user32.dll", EntryPoint = "GetWindowLongPtrW")] internal static extern IntPtr GetStyle(IntPtr hwnd, int index);
        [DllImport("user32.dll", EntryPoint = "SetWindowLongPtrW")] internal static extern IntPtr SetStyle(IntPtr hwnd, int index, IntPtr value);
        [DllImport("user32.dll")] internal static extern bool PostMessage(IntPtr hwnd, uint msg, IntPtr wp, IntPtr lp);
        [DllImport("user32.dll")] internal static extern bool RegisterHotKey(IntPtr hwnd, int id, uint modifiers, uint vk);
        [DllImport("user32.dll")] internal static extern bool UnregisterHotKey(IntPtr hwnd, int id);
        [DllImport("user32.dll")] internal static extern short GetAsyncKeyState(int vk);
        [DllImport("user32.dll")] static extern bool GetCursorInfo(ref CursorInfo info);
        [DllImport("user32.dll")] static extern bool GetIconInfo(IntPtr handle, out IconInfo info);
        [DllImport("user32.dll")] static extern bool DrawIconEx(IntPtr dc, int x, int y, IntPtr icon, int w, int h, int step, IntPtr brush, uint flags);
        [DllImport("user32.dll")] static extern IntPtr GetDC(IntPtr window);
        [DllImport("user32.dll")] static extern int ReleaseDC(IntPtr window, IntPtr dc);
        [DllImport("gdi32.dll")] static extern bool DeleteObject(IntPtr bitmap);
        [DllImport("gdi32.dll")] static extern bool BitBlt(IntPtr dest, int x, int y, int w, int h, IntPtr src, int sx, int sy, uint op);
        [DllImport("dwmapi.dll")] static extern int DwmGetWindowAttribute(IntPtr hwnd, int key, out Rect area, int bytes);
        [DllImport("dwmapi.dll", EntryPoint = "DwmGetWindowAttribute")] static extern int DwmCloaked(IntPtr hwnd, int key, out int flag, int bytes);
        [DllImport("dwmapi.dll")] internal static extern int DwmFlush();
        [DllImport("dwmapi.dll")] static extern int DwmSetWindowAttribute(IntPtr hwnd, int key, ref int value, int bytes);
        internal static bool Cloak(System.Windows.Window window, bool hidden) {
            int value = hidden ? 1 : 0;
            bool applied = DwmSetWindowAttribute(new System.Windows.Interop.WindowInteropHelper(window).Handle, 13, ref value, 4) == 0;
            if (!applied)
                window.Opacity = hidden ? 0 : 1;
            DwmFlush();
            return applied;
        }
        [DllImport("kernel32.dll")] internal static extern IntPtr MapViewOfFile(IntPtr mapping, uint access, uint hi, uint lo, UIntPtr count);
        [DllImport("kernel32.dll")] internal static extern bool UnmapViewOfFile(IntPtr address);
        [DllImport("kernel32.dll")] internal static extern bool CloseHandle(IntPtr handle);
        internal static Rectangle Bounds(IntPtr hwnd, bool raw = false) {
            if (!IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd) || hwnd == GetShellWindow()
                || DwmCloaked(hwnd, 14, out var cloaked, 4) == 0 && cloaked != 0)
                return Rectangle.Empty;
            Rect r;
            if ((raw || DwmGetWindowAttribute(hwnd, 9, out r, 16) != 0) && !GetWindowRect(hwnd, out r))
                return Rectangle.Empty;
            return Rectangle.FromLTRB(r.Left, r.Top, r.Right, r.Bottom);
        }
        internal static string Title(IntPtr hwnd) {
            var title = new StringBuilder(512);
            GetWindowText(hwnd, title, title.Capacity);
            return title.ToString();
        }
        internal static IntPtr CaptureTarget(IntPtr handle) {
            // Opening a notification-area menu can make Explorer's taskbar
            // the foreground window. Use the next visible app in Z order.
            bool Shell(IntPtr window) {
                var name = new StringBuilder(128);
                GetClassName(window, name, name.Capacity);
                return name.ToString() switch {
                    "Shell_TrayWnd" or "Shell_SecondaryTrayWnd" or "NotifyIconOverflowWindow" or
                    "TopLevelWindowForOverflowXamlIsland" or "Progman" or "WorkerW" => true,
                    _ => false
                };
            }
            if (handle != IntPtr.Zero && !Shell(handle))
                return handle;
            return Windows().FirstOrDefault(h => !Shell(h) && (GetStyle(h, -20).ToInt64() & 0x80) == 0);
        }
        internal static IntPtr[] Windows() {
            var result = new List<IntPtr>();
            EnumWindows((hwnd, _) => {
                var r = Bounds(hwnd);
                if (r.Width > 1 && r.Height > 1 && Title(hwnd).Length > 0)
                    result.Add(hwnd);
                return true;
            }, IntPtr.Zero);
            return result.ToArray();
        }
        internal static byte[] ScreenPixels(Rectangle rect, bool cursor) {
            var data = new byte[Raster.Size(rect.Width, rect.Height)];
            using var bmp = new Bitmap(rect.Width, rect.Height, PixelFormat.Format32bppArgb);
            using (var g = Graphics.FromImage(bmp)) {
                IntPtr desktop = GetDC(IntPtr.Zero), target = g.GetHdc();
                try {
                    if (desktop == IntPtr.Zero || !BitBlt(target, 0, 0, rect.Width, rect.Height, desktop, rect.X, rect.Y, 0x40cc0020))
                        throw new InvalidOperationException("Unable to capture this screen.");
                    var info = new CursorInfo { Size = Marshal.SizeOf(typeof(CursorInfo)) };
                    if (cursor && GetCursorInfo(ref info) && (info.Flags & 1) != 0 && GetIconInfo(info.Handle, out var icon)) {
                        DrawIconEx(target, info.Position.X - rect.X - icon.X, info.Position.Y - rect.Y - icon.Y, info.Handle, 0, 0, 0, IntPtr.Zero, 3);
                        if (icon.Color != IntPtr.Zero)
                            DeleteObject(icon.Color);
                        if (icon.Mask != IntPtr.Zero)
                            DeleteObject(icon.Mask);
                    }
                } finally { g.ReleaseHdc(target); ReleaseDC(IntPtr.Zero, desktop); }
            }
            var bits = bmp.LockBits(new Rectangle(0, 0, rect.Width, rect.Height), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
            try { Marshal.Copy(bits.Scan0, data, 0, data.Length); } finally { bmp.UnlockBits(bits); }
            for (int i = 3; i < data.Length; i += 4)
                data[i] = 255;
            return data;
        }
    }

    sealed class CaptureFrame {
        internal readonly Rectangle Region;
        internal readonly BitmapSource Image;
        internal readonly string Override;
        internal CaptureFrame(Rectangle r, BitmapSource bitmap, string command = null) {
            Region = r;
            Image = bitmap;
            Override = command;
        }
    }

    static class Capture {
        static readonly string[] Modes = { null, "capture-edit", "capture-pin", "ocr", "qr", "color", "quick", "capture-save", "text-color", "annotate" };
        internal static Rectangle ScreenArea => SystemInformation.VirtualScreen;
        internal static Rectangle Monitor => Screen.FromPoint(Cursor.Position).Bounds;
        internal static CaptureFrame Parse(Stream pipe) {
            using var reader = new BinaryReader(pipe, Encoding.UTF8, true);
            var r = new Rectangle(reader.ReadInt32(), reader.ReadInt32(), reader.ReadInt32(), reader.ReadInt32());
            int mode = reader.ReadInt32();
            if (mode == -1)
                throw new InvalidOperationException("Windows could not read this desktop. Check the active display and try again.");
            if (mode < 0 || mode >= Modes.Length)
                throw new InvalidDataException("Unknown capture mode.");
            int size = Raster.Size(r.Width, r.Height);
            var data = reader.ReadBytes(size);
            if (data.Length != size)
                throw new InvalidDataException("Incomplete capture.");
            for (int i = 3; i < data.Length; i += 4)
                data[i] = 255;
            return new CaptureFrame(r, Raster.From(data, r.Width, r.Height), Modes[mode]);
        }
        internal static CaptureFrame Select(string command = "area") {
            int mode = command switch {
                "color" => 1,
                "scroll" => 2,
                "record" => 3,
                "gif" => 4,
                "capture-edit" => 5,
                "ocr" => 6,
                "qr" => 7,
                "capture-pin" => 8,
                _ => 0
            };
            var info = new ProcessStartInfo(Path.Combine(UI.Directory, "picarina.exe"), "--grab " + mode) {
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardOutput = true
            };
            Native.DwmFlush();
            using var app = Process.Start(info);
            try { return Parse(app.StandardOutput.BaseStream); } catch (EndOfStreamException) { throw new OperationCanceledException(); }
        }
        internal static CaptureFrame Mapped(string[] args) {
            if (args.Length != 7)
                throw new ArgumentException("Invalid capture arguments.");
            int N(int i) => int.Parse(args[i], CultureInfo.InvariantCulture);
            var rect = new Rectangle(N(2), N(3), N(4), N(5));
            byte[] data = new byte[Raster.Size(rect.Width, rect.Height)];
            var handle = new IntPtr(long.Parse(args[6], CultureInfo.InvariantCulture));
            var view = Native.MapViewOfFile(handle, 4, 0, 0, (UIntPtr)data.Length);
            if (view == IntPtr.Zero)
                throw new InvalidDataException("Could not read the captured frame.");
            try { Marshal.Copy(view, data, 0, data.Length); } finally { Native.UnmapViewOfFile(view); Native.CloseHandle(handle); }
            return new CaptureFrame(rect, Raster.From(data, rect.Width, rect.Height));
        }
        internal static Rectangle Last() {
            var parts = Store.Get("LastRegion").Split(',');
            if (parts.Length != 4 || parts.Any(v => !int.TryParse(v, out _)))
                throw new InvalidOperationException("Capture an area first.");
            var v = parts.Select(int.Parse).ToArray();
            var r = new Rectangle(v[0], v[1], v[2], v[3]);
            Validate(r);
            return r;
        }
        internal static void Remember(Rectangle r) => Store.Set("LastRegion", $"{r.X},{r.Y},{r.Width},{r.Height}");
        internal static void Validate(Rectangle r) {
            Raster.Size(r.Width, r.Height);
            var screen = ScreenArea;
            if (r.Left < screen.Left || r.Top < screen.Top || (long)r.X + r.Width > screen.Right || (long)r.Y + r.Height > screen.Bottom)
                throw new InvalidOperationException("The selected area is outside your current desktop. Select another area.");
        }
        internal static CaptureFrame Grab(Rectangle r, bool cursor, bool remember = false) {
            Validate(r);
            Native.DwmFlush();
            var image = Raster.From(Native.ScreenPixels(r, cursor), r.Width, r.Height);
            if (remember)
                Remember(r);
            return new CaptureFrame(r, image);
        }
        internal static IntPtr ChooseWindow() {
            var handles = Native.Windows();
            if (handles.Length == 0)
                throw new InvalidOperationException("No visible window was found.");
            var select = UI.Choice(handles.Select(Native.Title));
            if (!UI.Form(null, "Choose window", UI.Col(UI.Label("Captures visible pixels. Covered areas remain covered.", 12, "Muted"), select),
                "Select", width: 628, height: 244))
                throw new OperationCanceledException();
            return handles[select.SelectedIndex];
        }
        static Rectangle ChooseMonitor() {
            var screens = Screen.AllScreens;
            var select = UI.Choice(screens.Select((m, i) => $"Display {i + 1}    {m.Bounds.Width} × {m.Bounds.Height}    {(m.Primary ? "Primary" : "")}"));
            if (!UI.Form(null, "Choose monitor", select, "Capture", height: 225))
                throw new OperationCanceledException();
            return screens[select.SelectedIndex].Bounds;
        }
        static Rectangle Custom() {
            Rectangle r;
            try { r = Last(); } catch { r = Monitor; }
            var x = UI.Input(r.X.ToString());
            var y = UI.Input(r.Y.ToString());
            var width = UI.Input(r.Width.ToString());
            var height = UI.Input(r.Height.ToString());
            var body = UI.Col(UI.Label("Enter physical screen coordinates. Other monitors can have negative origins.", 12, "Muted"),
                UI.Field("Left", x), UI.Field("Top", y), UI.Field("Width", width), UI.Field("Height", height));
            if (!UI.Form(null, "Custom region", body, "Capture", () => {
                r = new Rectangle(UI.Number(x, -65535, 65535), UI.Number(y, -65535, 65535), UI.Number(width, 1, 65535), UI.Number(height, 1, 65535));
                Validate(r);
            }, height: 376))
                throw new OperationCanceledException();
            return r;
        }
        internal static void Countdown(int seconds) {
            var timer = Stopwatch.StartNew();
            while (timer.Elapsed.TotalSeconds < seconds) {
                if (Native.GetAsyncKeyState(27) < 0)
                    throw new OperationCanceledException();
                Thread.Sleep(40);
            }
        }
        internal static CaptureFrame Get(string command, IntPtr active, Settings prefs) {
            if (command == "delay") {
                var delay = UI.Input(prefs.Delay.ToString());
                var mode = UI.Choice(new[] { "Area", "Active monitor", "Active window", "Full desktop", "Last region" });
                int seconds = 0;
                if (!UI.Form(null, "Delayed capture", UI.Col(UI.Field("Capture", mode), UI.Field("Delay in seconds", delay),
                    UI.Label("Switch to the target. Hold Esc to cancel.", 12, "Muted")), "Start",
                    () => seconds = UI.Number(delay, 1, 300), height: 272))
                    throw new OperationCanceledException();
                command = new[] { "area", "monitor", "window", "desktop", "last" }[mode.SelectedIndex];
                Countdown(seconds);
                active = Native.GetForegroundWindow();
            }
            switch (command) {
                case "file":
                case "clipboard": {
                        var image = command == "clipboard" ? Raster.ClipboardImage() : Raster.Load(UI.Open());
                        return new CaptureFrame(new Rectangle(0, 0, image.PixelWidth, image.PixelHeight), image);
                    }
                case "window":
                case "windows": {
                        var hwnd = command == "windows" ? ChooseWindow() : Native.CaptureTarget(active);
                        var bounds = Rectangle.Intersect(Native.Bounds(hwnd), ScreenArea);
                        if (bounds.Width <= 0 || bounds.Height <= 0)
                            throw new InvalidOperationException("The target window is not visible. Try Choose window.");
                        return Grab(bounds, prefs.Cursor, true);
                    }
                case "desktop":
                case "annotate":
                    return Grab(ScreenArea, prefs.Cursor);
                case "monitor":
                    return Grab(Monitor, prefs.Cursor);
                case "monitors":
                    return Grab(ChooseMonitor(), prefs.Cursor);
                case "last":
                    return Grab(Last(), prefs.Cursor);
                case "custom":
                    return Grab(Custom(), prefs.Cursor, true);
                default:
                    return Select(command);
            }
        }
    }
}
