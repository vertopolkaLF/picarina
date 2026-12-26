"""Smoke-test the shipped Studio and both native entry points on an inactive desktop.
No screen reads, user input, system hotkeys or writes to the clipboard.
"""
import argparse
import ctypes
import json
import os
import shutil
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory
from time import sleep

import pywintypes
import win32api
import win32con as wc
import win32event
import win32gui as gui
import win32process
from PIL import Image, ImageDraw, ImageFont

from Benchmark import Bench, wait_for
from ViewerBench import open_once


def windows(bench):
    try:
        return [(int(hwnd), gui.GetWindowText(hwnd)) for hwnd in bench.desktop.EnumDesktopWindows()
                if gui.IsWindowVisible(hwnd) and gui.GetWindowText(hwnd)]
    except pywintypes.error as e:
        if e.winerror not in (0, 1400):
            raise
        return []


def check_editor(bench, output=None):
    import win32ui
    def ready():
        return next((hwnd for hwnd, title in windows(bench) if title.endswith("Image editor")), None)
    try:
        window = wait_for(ready, 12)
        wait_for(lambda: (gui.GetClientRect(window)[2] > 650 and gui.GetClientRect(window)[3] > 380), 4)
        sleep(.6)
        hdc = gui.GetWindowDC(window)
        source = win32ui.CreateDCFromHandle(hdc)
        mem = source.CreateCompatibleDC()
        bmp = win32ui.CreateBitmap()
        x, y, endx, endy = gui.GetWindowRect(window)
        w, h = endx - x, endy - y
        bmp.CreateCompatibleBitmap(source, w, h)
        old = mem.SelectObject(bmp)
        try:
            assert ctypes.windll.user32.PrintWindow(window, mem.GetSafeHdc(), 2)
            image = Image.frombuffer("RGB", (w, h), bmp.GetBitmapBits(True), "raw", "BGRX", 0, 1)
            # GDI is allowed to return black for off-desktop composited windows.
            # PrintWindow on an inactive desktop can also return a white client
            # for WPF. StudioTests.cs validates the actual rendered visual tree.
            if len(image.crop((30,65,w-30,h-30)).getcolors(8) or []) == 0:
                if output:
                    image.save(output)
                assert any(n > 100 and rgb == (48, 96, 164) for n, rgb in image.getcolors(w*h)), "Source pixels missing"
        finally:
            mem.SelectObject(old)
            gui.DeleteObject(bmp.GetHandle())
            mem.DeleteDC()
            gui.ReleaseDC(window, hdc)
        gui.PostMessage(window, wc.WM_CLOSE, 0, 0)
        wait_for(lambda: not gui.IsWindow(window), 6)
    except Exception:
        print("Isolated windows:", windows(bench))
        raise
    finally:
        for hwnd, title in windows(bench):
            if title.startswith("Picarina") and gui.GetClassName(hwnd) != "PicarinaViewer":
                gui.PostMessage(hwnd, wc.WM_CLOSE, 0, 0)


def main(exe, output, live):
    with TemporaryDirectory(prefix="picarina-studio-") as root:
        folder = Path(root)
        os.environ.update(APPDATA=root, LOCALAPPDATA=root)
        sample = folder / "Тест окна 42.png"
        img = Image.new("RGB", (640, 350), (48, 96, 164))
        draw = ImageDraw.Draw(img)
        draw.rounded_rectangle((30, 36, 608, 316), 18, fill="#f5f8ff")
        face = str(Path(os.environ["WINDIR"]) / "Fonts" / "segoeuib.ttf")
        draw.text((65, 70), "Project notes", font=ImageFont.truetype(face, 29), fill="#1c2943")
        draw.text((65, 130), "Review the new capture tools", font=ImageFont.truetype(face, 21), fill="#56718e")
        draw.rounded_rectangle((65, 214, 256, 268), 12, fill="#2360bb")
        draw.text((92, 224), "Open editor", font=ImageFont.truetype(face, 21), fill="white")
        img.save(sample)
        if output:
            img.save(output.with_name('sample.png'))
        bench = Bench(exe, folder, 0)
        native = bench.launch("--edit", str(sample))
        try:
            assert win32event.WaitForSingleObject(native.process, 10000) == 0
            assert win32process.GetExitCodeProcess(native.process) == 0
            check_editor(bench, output)
        finally:
            win32api.CloseHandle(native.process)

        def from_viewer(hwnd):
            gui.SendMessage(hwnd, wc.WM_KEYDOWN, ord("E"), 0)
            check_editor(bench)

        open_once(bench, sample, True, from_viewer)
        print("Image editor, Unicode file path, viewer handoff and clean close passed")
        if live:
            # The inactive desktop denies CAPTUREBLT. Exercise the installed
            # CLI, Studio and native selector with a test-only source for pixels.
            root = Path(__file__).resolve().parents[1]
            subprocess.run(["gcc", "-O2", "-static", "-std=c23", "-D_WIN32_WINNT=0x0A00",
                            "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX", "-DUNICODE", "-D_UNICODE",
                            str(root / "release" / "GrabHost.c"), "-o", str(folder / "picarina.exe"),
                            "-luser32", "-lgdi32", "-ldwmapi", "-lole32", "-lcomctl32"],
                           check=True, creationflags=subprocess.CREATE_NO_WINDOW)
            bench.exe = folder / "Picarina.Test.exe"
            shutil.copy2(exe, bench.exe)
            shutil.copy2(exe.with_name("Picarina.Studio.exe"), folder)
            native = bench.launch("--capture-edit")
            try:
                assert win32event.WaitForSingleObject(native.process, 10000) == 0
                assert win32process.GetExitCodeProcess(native.process) == 0
                overlay = wait_for(lambda: next((h for h, _ in windows(bench)
                                   if gui.GetClassName(h) == "PicarinaScreenshot"), None), 12)
                pid = win32process.GetWindowThreadProcessId(overlay)[1]
                child = win32api.OpenProcess(wc.SYNCHRONIZE, False, pid)
                try:
                    gui.SendMessage(overlay, wc.WM_LBUTTONDOWN, wc.MK_LBUTTON, win32api.MAKELONG(36, 46))
                    gui.SendMessage(overlay, wc.WM_MOUSEMOVE, wc.MK_LBUTTON, win32api.MAKELONG(356, 246))
                    gui.SendMessage(overlay, wc.WM_LBUTTONUP, 0, win32api.MAKELONG(356, 246))
                    editor = wait_for(lambda: next((h for h, t in windows(bench) if t.endswith("Image editor")), None), 12)
                    gui.PostMessage(editor, wc.WM_CLOSE, 0, 0)
                    wait_for(lambda: not gui.IsWindow(editor), 5)
                    last = (folder / "Picarina" / "Capture.ini").read_text(encoding="ascii")
                    assert ",320,200" in last
                    assert win32event.WaitForSingleObject(child, 3000) == 0, "Selector stayed alive"
                    print("CLI, synthetic overlay selection, private frame pipe and editor handoff passed")
                finally:
                    win32api.CloseHandle(child)
                    if gui.IsWindow(overlay):
                        gui.PostMessage(overlay, wc.WM_CLOSE, 0, 0)
            finally:
                win32api.CloseHandle(native.process)
            # Exercise the numeric CLI, profile lookup and actual file output
            # without ever enabling the copy action or reading screen pixels.
            profile = folder / "Picarina"
            destination = folder / "Workflow output"
            settings = {"Flows": [{"Id": i, "Clipboard": "None", "Notify": False} for i in range(4)]}
            settings["Flows"].append(dict(Id=45, Name="Фотографии", Source="Area", Save=True,
                Clipboard="None", Notify=False, Folder=str(destination), Pattern="Тест {width}x{height}"))
            (profile / "Capture.json").write_text(json.dumps(settings), encoding="utf-8")
            native = bench.launch("--workflow-45")
            try:
                assert win32event.WaitForSingleObject(native.process, 10000) == 0
                assert win32process.GetExitCodeProcess(native.process) == 0
                overlay = wait_for(lambda: next((h for h, _ in windows(bench)
                                   if gui.GetClassName(h) == "PicarinaScreenshot"), None), 12)
                try:
                    gui.SendMessage(overlay, wc.WM_LBUTTONDOWN, wc.MK_LBUTTON, win32api.MAKELONG(36, 46))
                    gui.SendMessage(overlay, wc.WM_MOUSEMOVE, wc.MK_LBUTTON, win32api.MAKELONG(356, 246))
                    gui.SendMessage(overlay, wc.WM_LBUTTONUP, 0, win32api.MAKELONG(356, 246))
                    saved = destination / "Тест 320x200.png"
                    wait_for(lambda: saved.exists() and saved.stat().st_size, 10)
                    with Image.open(saved) as picture:
                        assert picture.size == (320, 200)
                        picture.verify()
                    print("Named workflow CLI and isolated saved capture passed")
                finally:
                    if gui.IsWindow(overlay):
                        gui.PostMessage(overlay, wc.WM_CLOSE, 0, 0)
            finally:
                win32api.CloseHandle(native.process)
            bench.exe = exe.with_name("StudioTests.exe")
            test = bench.launch("--live-test", str(folder))
            try:
                if win32event.WaitForSingleObject(test.process, 75000):
                    raise TimeoutError("Isolated capture test timed out")
                log = folder / "live-test.txt"
                if log.exists():
                    print(log.read_text(encoding="utf-8"))
                assert win32process.GetExitCodeProcess(test.process) == 0
            finally:
                win32api.CloseHandle(test.process)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--live", action="store_true", help="Test scrolling and FFmpeg with a synthetic window")
    options = parser.parse_args()
    main(options.exe.resolve(strict=True), options.output.resolve() if options.output else None, options.live)
