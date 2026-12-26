using System;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Threading;
using System.Text;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    sealed class ClipboardBusyException : Exception {
        internal ClipboardBusyException() : base("The clipboard is busy. Try again in a moment.") { }
    }

    static class ClipboardAccess {
        const int CannotOpen = unchecked((int)0x800401D0);

        // Some WPF calls already wait for OLE. Bound both the number of
        // attempts and the time spent starting new attempts on the STA.
        internal static T Retry<T>(Func<T> operation) {
            var elapsed = Stopwatch.StartNew();
            for (int delay = 25; ; delay *= 2) {
                try { return operation(); }
                catch (ExternalException e) when (e.ErrorCode == CannotOpen) {
                    if (delay > 400 || elapsed.ElapsedMilliseconds + delay > 1200)
                        throw new ClipboardBusyException();
                    Thread.Sleep(delay);
                }
            }
        }

        internal static void Retry(Action operation) =>
            Retry(() => { operation(); return true; });

        // Publish fully rendered data in one Win32 transaction. With delayed
        // OLE rendering, a reader could paste between SetDataObject and Flush
        // and make a successful copy look like an OpenClipboard failure.
        const uint CF_DIB = 8, CF_UNICODETEXT = 13, CF_HDROP = 15;
        const uint GHND = 0x42; // Movable, zero-initialized global memory.
        static readonly IntPtr HWND_MESSAGE = new IntPtr(-3);

        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        static extern IntPtr CreateWindowEx(int styleEx, string cls, string title, int style, int x, int y,
            int width, int height, IntPtr parent, IntPtr menu, IntPtr instance, IntPtr param);
        [DllImport("user32.dll")] static extern bool DestroyWindow(IntPtr window);
        [DllImport("user32.dll")] static extern bool OpenClipboard(IntPtr owner);
        [DllImport("user32.dll")] static extern bool EmptyClipboard();
        [DllImport("user32.dll")] static extern IntPtr SetClipboardData(uint format, IntPtr data);
        [DllImport("user32.dll")] static extern bool CloseClipboard();
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern uint RegisterClipboardFormat(string name);
        [DllImport("kernel32.dll")] static extern IntPtr GlobalAlloc(uint flags, UIntPtr size);
        [DllImport("kernel32.dll")] static extern IntPtr GlobalLock(IntPtr mem);
        [DllImport("kernel32.dll")] static extern bool GlobalUnlock(IntPtr mem);
        [DllImport("kernel32.dll")] static extern IntPtr GlobalFree(IntPtr mem);

        internal interface IClipboard {
            bool Open(IntPtr owner);
            bool Empty();
            IntPtr Set(uint format, IntPtr data);
            void Close();
        }

        sealed class WindowsClipboard : IClipboard {
            public bool Open(IntPtr owner) => OpenClipboard(owner);
            public bool Empty() => EmptyClipboard();
            public IntPtr Set(uint format, IntPtr data) => SetClipboardData(format, data);
            public void Close() => CloseClipboard();
        }

        static readonly IClipboard SystemClipboard = new WindowsClipboard();

        static void Publish(IClipboard clipboard, params (uint format, byte[] bytes, int offset)[] formats) {
            var blocks = new IntPtr[formats.Length];
            IntPtr owner = IntPtr.Zero;
            try {
                // Prepare all formats before touching the previous clipboard contents.
                for (int i = 0; i < formats.Length; i++) {
                    var (_, bytes, offset) = formats[i];
                    int length = bytes.Length - offset;
                    blocks[i] = GlobalAlloc(GHND, (UIntPtr)length);
                    if (blocks[i] == IntPtr.Zero) throw new OutOfMemoryException();
                    var ptr = GlobalLock(blocks[i]);
                    if (ptr == IntPtr.Zero) throw new OutOfMemoryException();
                    try { Marshal.Copy(bytes, offset, ptr, length); }
                    finally { GlobalUnlock(blocks[i]); }
                }

                // EmptyClipboard requires a real owner. A message-only window
                // is sufficient, including for captures with no visible UI.
                owner = CreateWindowEx(0, "STATIC", null, 0, 0, 0, 0, 0, HWND_MESSAGE, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
                if (owner == IntPtr.Zero) throw new InvalidOperationException("Cannot create a clipboard owner.");
                for (int delay = 25; !clipboard.Open(owner); delay *= 2) {
                    if (delay > 400) throw new ClipboardBusyException();
                    Thread.Sleep(delay);
                }
                try {
                    if (!clipboard.Empty()) throw new InvalidOperationException("Cannot clear the clipboard.");
                    bool copied = false;
                    for (int i = 0; i < formats.Length; i++) {
                        if (formats[i].format == 0 || clipboard.Set(formats[i].format, blocks[i]) == IntPtr.Zero) continue;
                        blocks[i] = IntPtr.Zero; // Ownership transferred to Windows.
                        copied = true;
                    }
                    if (!copied) throw new InvalidOperationException("Cannot write to the clipboard.");
                } finally { clipboard.Close(); }
            } finally {
                if (owner != IntPtr.Zero) DestroyWindow(owner);
                foreach (var block in blocks)
                    if (block != IntPtr.Zero) GlobalFree(block);
            }
        }

        internal static void SetImage(BitmapSource bitmap, IClipboard clipboard = null) {
            // A CF_DIB starts at the bitmap info header, after the 14-byte BMP file header.
            Publish(clipboard ?? SystemClipboard, (RegisterClipboardFormat("PNG"), Raster.Encode(bitmap, ".png"), 0),
                (CF_DIB, Raster.Encode(bitmap, ".bmp"), 14));
        }

        internal static void SetText(string text, IClipboard clipboard = null) =>
            Publish(clipboard ?? SystemClipboard, (CF_UNICODETEXT, Encoding.Unicode.GetBytes(text + "\0"), 0));

        internal static void SetFile(string path, IClipboard clipboard = null) {
            // DROPFILES with fWide set, then a double-NUL-terminated list.
            var names = Encoding.Unicode.GetBytes(path + "\0\0");
            var drop = new byte[20 + names.Length];
            drop[0] = 20;
            drop[16] = 1;
            names.CopyTo(drop, 20);
            Publish(clipboard ?? SystemClipboard, (CF_HDROP, drop, 0));
        }
    }
}
