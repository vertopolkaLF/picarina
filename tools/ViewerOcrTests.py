"""Exercise Windows OCR, encrypted cache and real viewer on an inactive desktop.
Requires the English and Russian Windows OCR packs. Never uses the clipboard.
"""
import argparse
import ctypes as c
import os
from pathlib import Path
from tempfile import TemporaryDirectory

import win32api
import win32con as wc
import win32gui as gui
from PIL import Image, ImageDraw, ImageFont

from Benchmark import Bench, wait_for
from ViewerBench import open_once


def recognize(dll, image):
    callback = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_uint, c.POINTER(c.c_float),
                           c.c_void_p, c.c_size_t)
    dll.pp_ocr.argtypes = [c.c_char_p, c.c_uint, c.c_uint, c.c_void_p, callback]
    words = []

    @callback
    def add(ctx, line, bounds, text, size):
        words.append((line, c.wstring_at(text, size), bounds[:4]))
        return 1

    assert dll.pp_ocr(image.tobytes(), *image.size, None, add)
    return words


def check_selection(hwnd):
    import win32ui
    _, _, w, h = gui.GetClientRect(hwnd)
    dpi = c.windll.user32.GetDpiForWindow(hwnd)
    dp = lambda n: (n * dpi + 48) // 96
    x = w // 2 - 300
    y = (dp(46) + h - dp(34) - dp(82)) // 2 - 90
    hdc = gui.GetDC(hwnd)
    dc = win32ui.CreateDCFromHandle(hdc)
    memory = dc.CreateCompatibleDC()
    bitmap = win32ui.CreateBitmap()
    bitmap.CreateCompatibleBitmap(dc, w, h)
    old = memory.SelectObject(bitmap)

    def highlighted(include, exclude):
        assert c.windll.user32.PrintWindow(hwnd, memory.GetSafeHdc(), 3)
        # A blue tint over grayscale pixels is visible even over black ink.
        def blue(dx, dy):
            color = gui.GetPixel(memory.GetSafeHdc(), x + dx, y + dy)
            return (color >> 16) - (color & 255) > 40
        return all(blue(*p) for p in include) and not any(blue(*p) for p in exclude)

    try:
        start = win32api.MAKELONG(x + 60, y + 35)
        end = win32api.MAKELONG(x + 210, y + 95)

        def ready():
            gui.SendMessage(hwnd, wc.WM_LBUTTONDOWN, wc.MK_LBUTTON, start)
            gui.SendMessage(hwnd, wc.WM_LBUTTONUP, 0, start)
            gui.SendMessage(hwnd, wc.WM_LBUTTONDOWN, wc.MK_LBUTTON, start)
            gui.SendMessage(hwnd, wc.WM_MOUSEMOVE, wc.MK_LBUTTON, end)
            gui.SendMessage(hwnd, wc.WM_LBUTTONUP, 0, end)
            if highlighted([(60, 35), (210, 95)], [(33, 35), (260, 95), (350, 95)]):
                return True
            gui.SendMessage(hwnd, wc.WM_KEYDOWN, ord("0"), 0)
            return False

        wait_for(ready)
        # A click on selected text clears it and a second click stays clear.
        for p in (start, end):
            gui.SendMessage(hwnd, wc.WM_LBUTTONDOWN, wc.MK_LBUTTON, p)
            gui.SendMessage(hwnd, wc.WM_LBUTTONUP, 0, p)
            wait_for(lambda: highlighted([], [(60, 35), (210, 95)]))
        # Probe actual glyph centres. In particular, the two narrow i's in
        # Picarina should be selectable without including either neighbour.
        font = ImageFont.truetype("arial.ttf", 42)
        for word, dy in [("Привет", 35), ("Picarina", 95)]:
            edges = [font.getlength(word[:i]) for i in range(len(word) + 1)]
            centres = [(20 + int((a + b) / 2), dy) for a, b in zip(edges, edges[1:])]
            for i, (dx, _) in enumerate(centres):
                p = win32api.MAKELONG(x + dx, y + dy)
                # Drag vertically within the same glyph, even for a narrow i.
                q = win32api.MAKELONG(x + dx, y + dy + dp(3))
                gui.SendMessage(hwnd, wc.WM_LBUTTONDOWN, wc.MK_LBUTTON, p)
                gui.SendMessage(hwnd, wc.WM_MOUSEMOVE, wc.MK_LBUTTON, q)
                gui.SendMessage(hwnd, wc.WM_LBUTTONUP, 0, q)
                wait_for(lambda: highlighted([centres[i]], centres[:i] + centres[i+1:]))
            gui.SendMessage(hwnd, wc.WM_LBUTTONDBLCLK, wc.MK_LBUTTON, p)
            gui.SendMessage(hwnd, wc.WM_LBUTTONUP, 0, p)
            wait_for(lambda: highlighted(centres, []))
        gui.SendMessage(hwnd, wc.WM_KEYDOWN, wc.VK_ESCAPE, 0)
        wait_for(lambda: highlighted([], centres))
        assert gui.IsWindow(hwnd)
    finally:
        memory.SelectObject(old)
        gui.DeleteObject(bitmap.GetHandle())
        memory.DeleteDC()
        gui.ReleaseDC(hwnd, hdc)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    args = parser.parse_args()
    c.windll.user32.SetThreadDpiAwarenessContext(c.c_void_p(-4))
    with TemporaryDirectory(prefix="picarina-ocr-") as tmp:
        folder = Path(tmp)
        os.environ.update(APPDATA=tmp, LOCALAPPDATA=tmp)
        bench = Bench(args.exe.resolve(strict=True), folder, 0)
        dll = c.CDLL(str(bench.exe.with_name("picarina_codecs.dll")))
        image = Image.new("L", (600, 180), 255)
        ImageDraw.Draw(image).multiline_text((20, 10), "Привет мир 123\nPicarina Copy Text",
            fill=0, font=ImageFont.truetype("arial.ttf", 42), spacing=20)
        file = folder / "sample.png"
        image.save(file)
        open_once(bench, file, True, check_selection)
        entry, = folder.rglob("*.ocr")
        data = entry.read_bytes()
        assert b"Picarina" not in data and "Привет".encode() not in data
        stamp = entry.stat().st_mtime_ns
        words = recognize(dll, image)
        assert [w[1] for w in words] == "Привет мир 123 Picarina Copy Text".split(), words
        assert words[0][0] != words[-1][0]
        assert entry.stat().st_mtime_ns == stamp
        entry.write_bytes(b"damaged")
        assert recognize(dll, image) == words and entry.stat().st_size > 7
        image.putpixel((0, 0), 0)
        assert recognize(dll, image) and len(list(folder.rglob("*.ocr"))) == 2
        for i in range(130):
            (entry.parent / f"{i:064x}.ocr").touch()
        image.putpixel((0, 0), 96)
        assert recognize(dll, image) and len(list(folder.rglob("*.ocr"))) == 128
        print("Bilingual OCR, selection, cache reuse, corruption and pixel changes passed")
