"""Check real viewer windows and rendered pixels on an inactive desktop."""
import argparse
import ctypes
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
from time import sleep

import win32api
import win32con as wc
import win32gui as gui
from PIL import Image

from Benchmark import Bench, wait_for
from ViewerBench import open_once

WM_MOUSEHWHEEL = getattr(wc, "WM_MOUSEHWHEEL", 0x020E)


def check_gif(bench, folder):
    folder.mkdir()
    animated = folder / "animation.gif"
    still = folder / "still.gif"
    finite = folder / "finite.gif"
    once = folder / "once.gif"

    def frame(i):
        image = Image.new("P", (120, 60))
        image.putpalette([0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 0])
        x = [0, 40, 80, 40][i - 1]
        image.paste(i, (x, 0, x + 40, 60))
        return image

    # On an inactive desktop, a full-content PrintWindow read can cost 250 ms.
    # Leave room for two independent samples per frame and pause for longer
    # than a full frame, so a missed pause can never count as a passing test.
    # Transparent subframes. Green restores the previous canvas, then blue
    # clears its rectangle. The left red block must survive both operations.
    frame(1).save(animated, save_all=True, append_images=[frame(i) for i in (2, 3, 4)],
                  duration=[730, 690, 730, 690], loop=0, disposal=[1, 3, 2, 1],
                  transparency=0, optimize=False)
    Image.new("RGB", (120, 60), "white").save(still)
    for file, options in [(finite, {"loop": 1}), (once, {})]:
        Image.new("RGB", (120, 60), "red").save(
            file, save_all=True, append_images=[Image.new("RGB", (120, 60), "blue")],
            duration=[680, 640], **options)
    for i, file in enumerate((animated, still, finite, once)):
        os.utime(file, (1700000000 + i, 1700000000 + i))

    def check(hwnd):
        import win32ui
        hdc = gui.GetDC(hwnd)
        dc = win32ui.CreateDCFromHandle(hdc)
        memory = dc.CreateCompatibleDC()
        _, _, w, h = gui.GetClientRect(hwnd)
        bitmap = win32ui.CreateBitmap()
        bitmap.CreateCompatibleBitmap(dc, w, h)
        old = memory.SelectObject(bitmap)
        dpi = ctypes.windll.user32.GetDpiForWindow(hwnd)
        dp = lambda n: (n * dpi + 48) // 96
        rotated = False

        def sample():
            _, _, w, h = gui.GetClientRect(hwnd)
            cx, cy = w // 2, (h - dp(34) - dp(82) + dp(46)) // 2
            assert ctypes.windll.user32.PrintWindow(hwnd, memory.GetSafeHdc(), 3)
            return tuple(gui.GetPixel(memory.GetSafeHdc(), cx if rotated else cx + d,
                                      cy + d if rotated else cy) for d in (-40, 0, 40))

        def expect(*colors):
            wait_for(lambda: sample() == colors, 3)

        def key(vk):
            gui.SendMessage(hwnd, wc.WM_KEYDOWN, vk, 0)

        red, green, blue = win32api.RGB(255, 0, 0), win32api.RGB(0, 255, 0), win32api.RGB(0, 0, 255)
        bg, yellow = win32api.RGB(20, 20, 23), win32api.RGB(255, 255, 0)
        try:
            expect(red, green, bg)
            key(wc.VK_SPACE)
            moved = animated.rename(folder / "renamed.tmp")
            sleep(.85)
            assert sample() == (red, green, bg)
            key(ord("R"))
            rotated = True
            expect(red, green, bg)
            key(wc.VK_SPACE)
            expect(red, bg, blue)
            expect(red, yellow, bg)
            expect(red, bg, bg)
            moved.rename(animated)
            key(wc.VK_F11)
            expect(red, green, bg)
            key(wc.VK_RIGHT)
            rotated = False
            expect(0xffffff, 0xffffff, 0xffffff)
            sleep(.85)
            assert sample() == (0xffffff,) * 3
            key(wc.VK_LEFT)
            expect(red, green, bg)
            expect(red, bg, blue)
            key(wc.VK_RIGHT)
            expect(0xffffff, 0xffffff, 0xffffff)
            key(wc.VK_RIGHT)
            for color in [red, blue, red, blue]:
                expect(color, color, color)
            sleep(.8)
            assert sample() == (blue,) * 3
            key(wc.VK_SPACE)
            expect(red, red, red)
            key(wc.VK_RIGHT)
            wait_for(lambda: gui.GetWindowText(hwnd) == once.name)
            expect(blue, blue, blue)
            sleep(.8)
            assert sample() == (blue,) * 3
        finally:
            memory.SelectObject(old)
            gui.DeleteObject(bitmap.GetHandle())
            memory.DeleteDC()
            gui.ReleaseDC(hwnd, hdc)

    open_once(bench, animated, True, check)


def check_gallery(bench, folder, count=80):
    # Deliberately oppose alphabetical and modification order. Equal
    # timestamps use natural name order, including numeric components.
    folder.mkdir()
    files = []
    for i in range(count):
        file = folder / f"Photo {count - i}.png"
        if i == count - 2:
            file = file.with_suffix(".svg")
            file.write_text('<svg xmlns="http://www.w3.org/2000/svg" width="50" height="50">'
                            '<rect width="50" height="50" fill="blue"/></svg>', encoding="utf-8")
        else:
            Image.new("RGB", (80, 60), (3 * i, 255 - 3 * i, 60)).save(file)
        os.utime(file, (1700000000 + i, 1700000000 + i))
        files.append(file)
    (folder / "ignore.txt").write_text("Not an image", encoding="utf-8")
    (folder / "nested").mkdir()
    Image.new("RGB", (1, 1)).save(folder / "nested" / "nested.png")

    def check(hwnd):
        import win32ui
        dpi = ctypes.windll.user32.GetDpiForWindow(hwnd)
        def dp(value):
            return (value * dpi + 48) // 96

        def click(x, y):
            point = win32api.MAKELONG(x, y)
            gui.SendMessage(hwnd, wc.WM_LBUTTONDOWN, wc.MK_LBUTTON, point)
            gui.SendMessage(hwnd, wc.WM_LBUTTONUP, 0, point)

        def selected(index):
            return gui.GetWindowText(hwnd) == files[index].name

        def wheel(delta, horizontal=False):
            _, _, w, h = gui.GetClientRect(hwnd)
            pos = win32api.MAKELONG(*gui.ClientToScreen(hwnd, (w // 2, h - dp(75))))
            gui.SendMessage(hwnd, WM_MOUSEHWHEEL if horizontal else wc.WM_MOUSEWHEEL,
                            delta << 16, pos)

        def centered(index):
            if not selected(index):
                return False
            _, _, w, h = gui.GetClientRect(hwnd)
            hdc = gui.GetDC(hwnd)
            dc = win32ui.CreateDCFromHandle(hdc)
            memory = dc.CreateCompatibleDC()
            bitmap = win32ui.CreateBitmap()
            bitmap.CreateCompatibleBitmap(dc, w, h)
            old = memory.SelectObject(bitmap)
            try:
                assert ctypes.windll.user32.PrintWindow(hwnd, memory.GetSafeHdc(), 3)
                cx, cy = w // 2, h - dp(34) - dp(82) + dp(82) // 2
                top = cy - dp(58) // 2
                i = index % count
                expected = (0, 0, 255) if i == count - 2 else (3 * i, 255 - 3 * i, 60)
                pixel = lambda x, y: gui.GetPixel(memory.GetSafeHdc(), x, y)
                return (pixel(cx, top - 2) == win32api.RGB(120, 168, 255)
                        and pixel(cx, cy) == win32api.RGB(*expected))
            finally:
                memory.SelectObject(old)
                gui.DeleteObject(bitmap.GetHandle())
                memory.DeleteDC()
                gui.ReleaseDC(hwnd, hdc)

        def key(vk):
            gui.SendMessage(hwnd, wc.WM_KEYDOWN, vk, 0)

        full = gui.GetWindowRect(hwnd)
        assert gui.GetWindowLong(hwnd, wc.GWL_EXSTYLE) & wc.WS_EX_LAYERED
        assert full == win32api.GetMonitorInfo(win32api.MonitorFromWindow(hwnd))["Monitor"]
        _, _, w, h = gui.GetClientRect(hwnd)
        wait_for(lambda: centered(-1))
        # Wheel alone must change the file, including while the scan starts.
        wheel(120)
        wait_for(lambda: centered(-2))
        wheel(120)
        wait_for(lambda: centered(-3))
        wheel(120 * 90)
        wait_for(lambda: centered(0))
        wheel(60, horizontal=True)
        assert selected(0)
        wheel(60, horizontal=True)
        wait_for(lambda: centered(1))
        click(w // 2 + dp(86), h - dp(75))
        wait_for(lambda: centered(2))
        wheel(-120 * 90)
        wait_for(lambda: centered(-1))
        key(wc.VK_LEFT)
        wait_for(lambda: centered(-2))
        key(wc.VK_RIGHT)
        wait_for(lambda: centered(-1))
        for _ in range(8):
            wheel(120)
        target = max(0, count - 9)
        wait_for(lambda: centered(target))
        # Clicking the picture does not exit the overlay. Clicking a
        # margin does, and neither operation changes the selected file.
        click(w // 2, (h - dp(34) - dp(82) + dp(46)) // 2)
        assert gui.GetWindowRect(hwnd) == full
        click(dp(15), h // 2)
        assert not gui.GetWindowLong(hwnd, wc.GWL_EXSTYLE) & wc.WS_EX_LAYERED
        assert gui.GetWindowRect(hwnd) != full
        wait_for(lambda: centered(target))
        # Expanding a strip near the end of the folder must never read
        # beyond the final thumbnail, even during the resize itself.
        gui.ShowWindow(hwnd, wc.SW_MAXIMIZE)
        wait_for(lambda: gui.GetWindowPlacement(hwnd)[1] == wc.SW_SHOWMAXIMIZED)
        wait_for(lambda: centered(target))
        wheel(-120)
        wait_for(lambda: centered(target + 1))
        key(wc.VK_F11)
        assert gui.GetWindowRect(hwnd) == full
        wait_for(lambda: centered(target + 1))

    open_once(bench, files[-1], False, check)


def check_live_folder(bench, folder):
    import win32ui
    folder.mkdir()
    a, b, c = [folder / name for name in ("a.png", "b.png", "c.png")]
    Image.new("RGB", (160, 100), "red").save(a)
    Image.new("RGB", (160, 100), "blue").save(c)

    def check(hwnd):
        def key(vk):
            gui.SendMessage(hwnd, wc.WM_KEYDOWN, vk, 0)
        def selected(file):
            wait_for(lambda: gui.GetWindowText(hwnd) == file.name, 5)

        _, _, w, h = gui.GetClientRect(hwnd)
        hdc = gui.GetDC(hwnd)
        dc = win32ui.CreateDCFromHandle(hdc)
        memory = dc.CreateCompatibleDC()
        bitmap = win32ui.CreateBitmap()
        bitmap.CreateCompatibleBitmap(dc, w, h)
        old = memory.SelectObject(bitmap)
        def sample(x, y):
            assert ctypes.windll.user32.PrintWindow(hwnd, memory.GetSafeHdc(), 3)
            return gui.GetPixel(memory.GetSafeHdc(), x, y)
        try:
            sleep(.45)
            bar = sample(2, 2)
            key(ord("H"))
            wait_for(lambda: sample(2, 2) != bar, 3)
            key(wc.VK_RIGHT)
            selected(c)
            key(wc.VK_ESCAPE)
            wait_for(lambda: sample(2, 2) == bar, 3)
            key(wc.VK_LEFT)
            selected(a)
            Image.new("RGB", (160, 100), "green").save(b)
            sleep(.8)
            key(wc.VK_RIGHT)
            selected(b)
            renamed = b.rename(folder / "new.png")
            selected(renamed)
            Image.new("RGB", (160, 100), "magenta").save(renamed)
            wait_for(lambda: sample(w//2, h//2 - 35) == win32api.RGB(255, 0, 255), 5)
            renamed.unlink()
            selected(c)
            # A native rename prompt is confined to this test desktop.
            gui.PostMessage(hwnd, wc.WM_KEYDOWN, wc.VK_F2, 0)
            def dialog():
                return next((win for win in bench.desktop.EnumDesktopWindows()
                             if gui.GetClassName(win) == "#32770" and gui.GetWindow(win, wc.GW_OWNER) == hwnd
                             and gui.IsWindowVisible(win)), 0)
            # Enumeration also sees dialogs before WM_INITDIALOG adds their controls.
            dlg = wait_for(dialog, 4)
            edit = gui.GetDlgItem(dlg, 101)
            gui.SendMessage(edit, wc.WM_SETTEXT, 0, "test-renamed.png")
            gui.PostMessage(dlg, wc.WM_COMMAND, wc.IDOK, 0)
            selected(folder / "test-renamed.png")
            assert not c.exists()
            # Test cancellation only. Never put a fixture in the real Recycle Bin.
            gui.PostMessage(hwnd, wc.WM_KEYDOWN, wc.VK_DELETE, 0)
            wait_for(dialog, 4)
            gui.PostMessage(dialog(), wc.WM_COMMAND, wc.IDNO, 0)
            wait_for(lambda: not dialog())
            assert (folder / "test-renamed.png").exists()
        finally:
            memory.SelectObject(old)
            gui.DeleteObject(bitmap.GetHandle())
            memory.DeleteDC()
            gui.ReleaseDC(hwnd, hdc)
    config = bench.folder / "Picarina" / "config.json"
    config.parent.mkdir(exist_ok=True)
    config.write_text(json.dumps(dict(viewer=dict(sort_by="Name"))), encoding="utf-8")
    try:
        open_once(bench, a, True, check)
    finally:
        config.unlink()


def check_details(bench, folder):
    # Use the real Windows property handler. Only the camera model differs.
    import win32ui
    folder.mkdir()
    for name, model in [("a.jpg", "A"), ("b.jpg", "Picarina Camera Mark II")]:
        exif = Image.Exif()
        exif[0x0110] = model
        image = Image.new("RGB", (160, 100), "red")
        image.save(folder / name, exif=exif)
        os.utime(folder / name, (1700000000, 1700000000))

    def check(hwnd):
        def key(vk):
            gui.SendMessage(hwnd, wc.WM_KEYDOWN, vk, 0)
        key(wc.VK_F11)
        key(ord("M"))
        _, _, w, h = gui.GetClientRect(hwnd)
        dpi = ctypes.windll.user32.GetDpiForWindow(hwnd)
        dp = lambda n: (n * dpi + 48) // 96
        hdc = gui.GetDC(hwnd)
        dc = win32ui.CreateDCFromHandle(hdc)
        memory = dc.CreateCompatibleDC()
        bitmap = win32ui.CreateBitmap()
        bitmap.CreateCompatibleBitmap(dc, w, h)
        old = memory.SelectObject(bitmap)

        def camera_ink():
            gui.RedrawWindow(hwnd, None, None, wc.RDW_UPDATENOW | wc.RDW_NOCHILDREN)
            assert ctypes.windll.user32.PrintWindow(hwnd, memory.GetSafeHdc(), 3)
            # First four fields are immediate. A fifth value in bold confirms
            # the background job completed, independent of the UI language.
            y = dp(46) + dp(58) + dp(4) + 4 * dp(56) + dp(56) // 2
            pixels = bitmap.GetBitmapBits(True)
            return sum(b > 200 for j in range(y, y + dp(20))
                       for b in pixels[(j*w + w - dp(274))*4:(j*w + w - dp(32))*4:4])

        try:
            wait_for(lambda: camera_ink() > 10)
            first = camera_ink()
            key(wc.VK_RIGHT)
            wait_for(lambda: gui.GetWindowText(hwnd) == "b.jpg" and camera_ink() > first * 3)
            key(wc.VK_ESCAPE)
            assert gui.IsWindow(hwnd)
        finally:
            if gui.IsWindow(hwnd):
                memory.SelectObject(old)
                gui.DeleteObject(bitmap.GetHandle())
                memory.DeleteDC()
                gui.ReleaseDC(hwnd, hdc)

    open_once(bench, folder / "a.jpg", False, check)


def check_viewer_options(bench, folder):
    folder.mkdir()
    config = bench.folder / "Picarina" / "config.json"
    config.parent.mkdir(exist_ok=True)
    files = []
    # Each field gives a different order. The middle file has no EXIF.
    for name, year, modified, width in [
            ("Photo 10", 2019, 2024, 320), ("Photo 2", None, 2021, 640), ("Photo 1", 2023, 2020, 160)]:
        path = folder / (name + ".jpg")
        exif = Image.Exif()
        if year:
            exif[0x8769] = {0x9003: f"{year}:06:01 12:00:00"}
        Image.new("RGB", (width, 100), "red").save(path, exif=exif)
        timestamp = (modified - 1970) * 31557600
        os.utime(path, (timestamp, timestamp))
        files.append(path)
        sleep(.025)  # Ensure distinct creation times.

    def run(sort_by, descending, order):
        options = dict(sort_by=sort_by, descending=descending, wrap=True,
                       wheel_browse=True, fullscreen=False)
        config.write_text(json.dumps(dict(viewer=options)), encoding="utf-8")

        def check(hwnd):
            assert not gui.GetWindowLong(hwnd, wc.GWL_EXSTYLE) & wc.WS_EX_LAYERED
            _, _, w, h = gui.GetClientRect(hwnd)
            pos = win32api.MAKELONG(*gui.ClientToScreen(hwnd, (w // 2, h // 2)))
            def selected(index):
                wait_for(lambda: gui.GetWindowText(hwnd) == files[order[index]].name, 4)
            def wheel(delta):
                gui.SendMessage(hwnd, wc.WM_MOUSEWHEEL, delta << 16, pos)
            wheel(-120)
            selected(1)
            gui.SendMessage(hwnd, wc.WM_KEYDOWN, wc.VK_RIGHT, 0)
            selected(2)
            gui.SendMessage(hwnd, wc.WM_KEYDOWN, wc.VK_RIGHT, 0)
            selected(0)
            wheel(120)
            selected(2)
            wheel(-120 * 5)
            selected(1)

        open_once(bench, files[order[0]], True, check)

    run("Name", False, [2, 1, 0])
    run("Name", True, [0, 1, 2])
    run("Modified", True, [0, 1, 2])
    run("Created", False, [0, 1, 2])
    run("Size", False, [2, 0, 1])
    run("Taken", True, [2, 1, 0])

    # At 100%, a 200 px central stripe extends past x + 90. After one
    # Ctrl+wheel step it extends past x + 110, including on the next image.
    zoom = folder / "zoom"
    zoom.mkdir()
    for name in ("a.png", "b.png"):
        image = Image.new("RGB", (5000, 200), "blue")
        image.paste("red", (2400, 0, 2600, 200))
        image.save(zoom / name)
    options = dict(sort_by="Name", fullscreen=False, actual_size=True, keep_zoom=True, wheel_browse=True)
    config.write_text(json.dumps(dict(viewer=options)), encoding="utf-8")

    def check_zoom(hwnd):
        import win32ui
        _, _, w, h = gui.GetClientRect(hwnd)
        cx, cy = w // 2, h // 2
        hdc = gui.GetDC(hwnd)
        dc = win32ui.CreateDCFromHandle(hdc)
        memory = dc.CreateCompatibleDC()
        bitmap = win32ui.CreateBitmap()
        bitmap.CreateCompatibleBitmap(dc, w, h)
        old = memory.SelectObject(bitmap)
        def sample():
            gui.RedrawWindow(hwnd, None, None, wc.RDW_UPDATENOW | wc.RDW_NOCHILDREN)
            assert ctypes.windll.user32.PrintWindow(hwnd, memory.GetSafeHdc(), 3)
            return tuple(gui.GetPixel(memory.GetSafeHdc(), cx + x, cy) for x in (90, 110))
        try:
            red, blue = win32api.RGB(255, 0, 0), win32api.RGB(0, 0, 255)
            wait_for(lambda: sample() == (red, blue))
            pos = win32api.MAKELONG(*gui.ClientToScreen(hwnd, (cx, cy)))
            gui.SendMessage(hwnd, wc.WM_MOUSEWHEEL, (120 << 16) | wc.MK_CONTROL, pos)
            wait_for(lambda: sample() == (red, red))
            gui.SendMessage(hwnd, wc.WM_MOUSEWHEEL, -120 << 16, pos)
            wait_for(lambda: gui.GetWindowText(hwnd) == "b.png" and sample() == (red, red))
        finally:
            memory.SelectObject(old)
            gui.DeleteObject(bitmap.GetHandle())
            memory.DeleteDC()
            gui.ReleaseDC(hwnd, hdc)

    open_once(bench, zoom / "a.png", False, check_zoom)


def check_controls(hwnd):
    # Importing win32ui creates a hidden window, so switch desktops first.
    import win32ui
    _, _, w, h = gui.GetClientRect(hwnd)
    dpi = ctypes.windll.user32.GetDpiForWindow(hwnd)
    bar_top = h - (34 * dpi + 48) // 96
    def dp(value):
        return (value * dpi + 48) // 96

    cx, cy = w // 2, (bar_top - dp(82) + dp(46)) // 2
    hdc = gui.GetDC(hwnd)
    dc = win32ui.CreateDCFromHandle(hdc)
    memory = dc.CreateCompatibleDC()
    bitmap = win32ui.CreateBitmap()
    bitmap.CreateCompatibleBitmap(dc, w, h)
    old = memory.SelectObject(bitmap)

    def sample():
        # PW_CLIENTONLY | PW_RENDERFULLCONTENT works without activating the desktop.
        # Flush any invalidated client area first. Windowed painting after F11
        # is asynchronous and can otherwise leave the old status strip in the copy.
        if not gui.GetWindowLong(hwnd, wc.GWL_EXSTYLE) & wc.WS_EX_LAYERED:
            gui.RedrawWindow(hwnd, None, None, wc.RDW_UPDATENOW | wc.RDW_NOCHILDREN)
        assert ctypes.windll.user32.PrintWindow(hwnd, memory.GetSafeHdc(), 3)
        return [gui.GetPixel(memory.GetSafeHdc(), cx + x, cy + y)
                for x, y in [(-115, 0), (-50, 0), (5, 0), (105, 0), (0, -65)]]

    def bar_pixels():
        sample()
        return bitmap.GetBitmapBits(True)[bar_top * w * 4:]

    def post_mouse(message, x, y, buttons=0):
        # Route through hit testing and the viewer's real message loop on
        # the private desktop. Never move the physical pointer.
        screen = gui.ClientToScreen(hwnd, (x, y))
        target = gui.WindowFromPoint(screen)
        assert target == hwnd
        pos = win32api.MAKELONG(*screen)
        assert gui.SendMessageTimeout(target, wc.WM_NCHITTEST, 0, pos, 2, 2000)[1] == wc.HTCLIENT
        gui.PostMessage(target, message, buttons, pos if message == wc.WM_MOUSEWHEEL
                        else win32api.MAKELONG(x, y))

    def wheel(delta, y=cy):
        post_mouse(wc.WM_MOUSEWHEEL, cx - 50, y, delta << 16)

    def click(x):
        post_mouse(wc.WM_LBUTTONDOWN, dp(x), dp(23), wc.MK_LBUTTON)
        post_mouse(wc.WM_LBUTTONUP, dp(x), dp(23))

    def expect_swatch(x, y, expected):
        # Keep the move behind any posted toolbar click (e.g. rotate).
        gui.PostMessage(hwnd, wc.WM_MOUSEMOVE, 0, win32api.MAKELONG(cx + x, cy + y))
        # WM_MOUSEMOVE invalidates the toolbar. PrintWindow can still return
        # the previous frame, especially just after the F11 surface change.
        # Send one move and wait for its exact color before moving again.
        colors = (win32api.RGB(255, 0, 0), win32api.RGB(0, 255, 0))

        def painted():
            sample()
            # The readout grows with the selected format.
            for col in range(w - dp(430), w - dp(120), 4):
                value = gui.GetPixel(memory.GetSafeHdc(), col, dp(23))
                if value in colors:
                    return value == expected
            return False

        wait_for(painted, 2)

    try:
        red, green = win32api.RGB(255, 0, 0), win32api.RGB(0, 255, 0)
        # F11 changes the backing surface. Wait for its initial windowed paint.
        def badge_visible():
            # Sample the blue tile gradient in the badge's left padding.
            color = gui.GetPixel(memory.GetSafeHdc(), dp(17), (bar_top + h) // 2)
            r, g, b = color & 255, (color >> 8) & 255, (color >> 16) & 255
            return 22 <= r <= 27 and 33 <= g <= 45 and 52 <= b <= 74 and b > r + 30

        if not gui.GetWindowLong(hwnd, wc.GWL_EXSTYLE) & wc.WS_EX_LAYERED:
            wait_for(lambda: sample() and badge_visible())
        start = sample()
        assert badge_visible()
        assert any((gui.GetPixel(memory.GetSafeHdc(), x, dp(23)) & 255) > 120
                   for x in range(dp(13), dp(42)))
        bg = start[0]
        assert bg not in (red, green) and start == [bg, red, green, bg, green]
        if not gui.GetWindowLong(hwnd, wc.GWL_EXSTYLE) & wc.WS_EX_LAYERED:
            assert bg == win32api.RGB(20, 20, 23)
        # Pin and unpin from both a layered overlay and a regular window.
        original = gui.GetWindowRect(hwnd)
        for _ in range(2):
            gui.SendMessage(hwnd, wc.WM_KEYDOWN, ord("P"), 0)
            assert gui.GetWindowLong(hwnd, wc.GWL_EXSTYLE) & wc.WS_EX_TOPMOST
            assert gui.GetClientRect(hwnd)[2:] == (200, 150)
            gui.SendMessage(hwnd, wc.WM_LBUTTONDOWN, wc.MK_LBUTTON, win32api.MAKELONG(30, 30))
            before = gui.GetWindowRect(hwnd)
            gui.SendMessage(hwnd, wc.WM_MOUSEMOVE, wc.MK_LBUTTON, win32api.MAKELONG(40, 50))
            gui.SendMessage(hwnd, wc.WM_LBUTTONUP, 0, win32api.MAKELONG(30, 30))
            assert gui.GetWindowRect(hwnd)[:2] == (before[0]+10, before[1]+20)
            gui.SendMessage(hwnd, wc.WM_KEYDOWN, ord("P"), 0)
            assert not gui.GetWindowLong(hwnd, wc.GWL_EXSTYLE) & wc.WS_EX_TOPMOST
            assert gui.GetWindowRect(hwnd) == original
            wait_for(lambda: sample() == start)
        initial = bar_pixels()
        expect_swatch(-45, 0, red)
        expect_swatch(45, 0, green)
        click(125)  # zoom in
        wait_for(lambda: sample() == [red, red, green, green, green])
        click(73)  # actual size
        wait_for(lambda: sample() == start)
        click(208)  # rotate clockwise
        expect_swatch(0, -50, red)
        expect_swatch(0, 50, green)
        for _ in range(3):
            gui.SendMessage(hwnd, wc.WM_KEYDOWN, ord("R"), 0)
        wait_for(lambda: sample() == start)
        gui.SendMessage(hwnd, wc.WM_KEYDOWN, ord("I"), 0)
        gui.SendMessage(hwnd, wc.WM_KEYDOWN, wc.VK_ESCAPE, 0)
        assert gui.IsWindow(hwnd)
        assert gui.GetPixel(memory.GetSafeHdc(), cx, h - 2) != bg
        # The status bar is outside the interactive image area.
        wheel(120, h - 2)
        assert sample() == start and bar_pixels() == initial
        # Zoom around -50. Edges move to -110 and +130, the colour split to +10.
        wheel(120)
        wait_for(lambda: sample() == [bg, red, red, green, red])
        zoomed = bar_pixels()
        assert zoomed != initial
        # Left-side metadata is independent of zoom.
        for row in range(h - bar_top):
            left = slice(row * w * 4, (row * w + cx) * 4)
            assert zoomed[left] == initial[left]
        wheel(-120)
        wait_for(lambda: sample() == start)
        center = win32api.MAKELONG(cx, cy)
        end = win32api.MAKELONG(cx + 80, cy + 40)
        post_mouse(wc.WM_LBUTTONDOWN, cx, cy, wc.MK_LBUTTON)
        for step in range(1, 9):
            post_mouse(wc.WM_MOUSEMOVE, cx + 10 * step, cy + 5 * step, wc.MK_LBUTTON)
        post_mouse(wc.WM_LBUTTONUP, cx + 80, cy + 40)
        post_mouse(wc.WM_MOUSEMOVE, cx, cy)
        wait_for(lambda: sample() == [bg, bg, red, green, bg])
        gui.SendMessage(hwnd, wc.WM_LBUTTONDBLCLK, wc.MK_LBUTTON, center)
        wait_for(lambda: sample() == start)
        assert bar_pixels() == initial
        # Magnify far beyond the window and drag the cropped colour boundary.
        gui.SendMessage(hwnd, wc.WM_MOUSEWHEEL, (120 * 24) << 16,
                        win32api.MAKELONG(*gui.ClientToScreen(hwnd, (cx, cy))))
        wait_for(lambda: sample() == [red, red, green, green, green])
        before_drag = bar_pixels()
        gui.SendMessage(hwnd, wc.WM_LBUTTONDOWN, wc.MK_LBUTTON, center)
        gui.SendMessage(hwnd, wc.WM_MOUSEMOVE, wc.MK_LBUTTON, end)
        gui.SendMessage(hwnd, wc.WM_LBUTTONUP, 0, end)
        wait_for(lambda: sample() == [red, red, red, green, red])
        expect_swatch(10, 0, red)
        expect_swatch(120, 0, green)
        assert bar_pixels() == before_drag
        click(170)  # fit
        wait_for(lambda: sample() == start)
    finally:
        memory.SelectObject(old)
        gui.DeleteObject(bitmap.GetHandle())
        memory.DeleteDC()
        gui.ReleaseDC(hwnd, hdc)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    args = parser.parse_args()
    ctypes.windll.user32.SetThreadDpiAwarenessContext(ctypes.c_void_p(-4))
    with TemporaryDirectory(prefix="picarina-controls-") as tmp:
        folder = Path(tmp)
        os.environ.update(APPDATA=tmp, LOCALAPPDATA=tmp)
        bench = Bench(args.exe.resolve(strict=True), folder, 0)
        sizes = set()
        check_gif(bench, folder / "GIF")
        print("GIF playback, disposal, pause, rotation, gallery and repeat counts passed")

        def size(hwnd):
            assert gui.GetWindowLong(hwnd, wc.GWL_EXSTYLE) & wc.WS_EX_LAYERED
            gui.SendMessage(hwnd, wc.WM_KEYDOWN, wc.VK_F11, 0)
            assert not gui.GetWindowLong(hwnd, wc.GWL_EXSTYLE) & wc.WS_EX_LAYERED
            sizes.add(gui.GetClientRect(hwnd)[2:])

        for dims in [(24, 24), (1000, 2400), (3840, 2160)]:
            path = folder / "sample.jpg"
            Image.new("RGB", dims, "orange").save(path)
            open_once(bench, path, False, size)
        assert len(sizes) == 1, sizes
        path = folder / "pan.png"
        image = Image.new("RGB", (200, 150), "red")
        image.paste((0, 255, 0), (100, 0, 200, 150))
        image.save(path)
        open_once(bench, path, True, check_controls)
        def windowed(hwnd):
            gui.SendMessage(hwnd, wc.WM_KEYDOWN, wc.VK_F11, 0)
            wait_for(lambda: not gui.GetWindowLong(hwnd, wc.GWL_EXSTYLE) & wc.WS_EX_LAYERED)
            check_controls(hwnd)
        open_once(bench, path, True, windowed)
        check_gallery(bench, folder / "Gallery")
        check_gallery(bench, folder / "Short gallery", 3)
        print("Centering, file order, wheel, clicks, keyboard and resize passed for 3 and 80 images")
        print(f"Fixed client size {sizes.pop()}, status bar, zoom, drag, reset and Esc passed")
        check_live_folder(bench, folder / "Live")
        print("Hidden controls, live folder, refresh, rename and delete cancellation passed")
        check_details(bench, folder / "Details")
        print("EXIF panel and camera model refresh passed")
        check_viewer_options(bench, folder / "Options")
        print("All five sort keys, EXIF fallback, wrap, windowed startup, wheel and zoom options passed")
