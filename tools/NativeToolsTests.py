"""Smoke-test the native tool worker and Blood UI on an inactive desktop.
No screen reads, user input, system hotkeys or writes to the clipboard.
"""
import argparse
import ctypes
import json
import mmap
import struct
import uuid
import os
import re
import shutil
import subprocess
import time
from contextlib import contextmanager
from pathlib import Path
from tempfile import TemporaryDirectory
from time import sleep

import psutil
import pywintypes
import win32api
import win32con as wc
import win32event
import win32gui as gui
import win32process
from PIL import Image, ImageDraw, ImageFont

from Benchmark import Bench, wait_for
from ViewerBench import open_once


def check_commands():
    root = Path(__file__).resolve().parents[1]
    header = (root / "native/studio.h").read_text(encoding="utf-8")
    labels = (root / "src/studio.blood").read_text(encoding="utf-8")
    tray = json.loads((root / "locales/tray.json").read_text(encoding="utf-8"))
    dispatcher = (root / "codecs/src/tools.rs").read_text(encoding="utf-8")
    commands = re.findall(r'^\s*L"([^"]+)", // (\d+)', header, re.MULTILINE)
    ids = [int(number) for _, number in commands]
    assert ids == [i for i in range(1, 76) if i not in (19, 22, 23, 59, 74, 75)]
    for key, number in commands:
        entry = tray[f"tray.task_{number}"]
        assert entry["en"].strip() and entry["ru"].strip(), key
        assert f"{number}u32 => tr_tray_task_{number}(lang)" in labels, key
        verb = "workflow-" if key.startswith("workflow-") else key
        assert f'"{verb}"' in dispatcher, key
    print(f"Verified {len(commands)} stable shortcut identifiers and native dispatch commands")


def windows(bench):
    ctypes.windll.kernel32.SetLastError(0)
    try:
        return [(int(hwnd), gui.GetWindowText(hwnd)) for hwnd in bench.desktop.EnumDesktopWindows()
                if gui.IsWindowVisible(hwnd) and gui.GetWindowText(hwnd)]
    except pywintypes.error as e:
        if e.winerror not in (0, 1400):
            raise
        return []


def assert_native(*processes):
    forbidden = {"mscoree", "clr", "coreclr", "presentationcore", "presentationframework",
                 "windowsbase", "system.xaml", "wpfgfx_v0400"}
    for process in processes:
        loaded = {Path(entry.path).name.lower().split(".dll")[0].removesuffix(".ni")
                  for entry in process.memory_maps()}
        assert not loaded.intersection(forbidden), loaded.intersection(forbidden)


@contextmanager
def synthetic_frame(bench, image, mode, inherited=None):
    kernel = ctypes.windll.kernel32
    kernel.CreateFileMappingW.restype = kernel.MapViewOfFile.restype = ctypes.c_void_p
    pixels = image.convert("RGBA").tobytes("raw", "BGRA")
    handle = kernel.CreateFileMappingW(ctypes.c_void_p(-1), None, 4, 0, len(pixels), None)
    assert handle
    view = kernel.MapViewOfFile(ctypes.c_void_p(handle), 2, 0, 0, len(pixels))
    assert view
    try:
        ctypes.memmove(view, pixels, len(pixels))
        assert kernel.SetHandleInformation(ctypes.c_void_p(handle), 1, 1)
        si = win32process.STARTUPINFO()
        si.lpDesktop = bench.desktop_name
        args = [str(bench.exe), "--native-tool", "--frame", mode, "0", "0",
                str(image.width), str(image.height), str(handle)]
        env = os.environ.copy()
        if inherited is None:
            env.pop("PICARINA_UI_LANGUAGE", None)
        else:
            env["PICARINA_UI_LANGUAGE"] = inherited
        hp, thread, pid, _ = win32process.CreateProcess(
            str(bench.exe), subprocess.list2cmdline(args), None, None, True,
            subprocess.CREATE_NO_WINDOW | wc.CREATE_UNICODE_ENVIRONMENT, env, str(bench.exe.parent), si)
        try:
            yield psutil.Process(pid)
        finally:
            for hwnd, title in windows(bench):
                if title.startswith("Picarina"):
                    gui.PostMessage(hwnd, wc.WM_CLOSE, 0, 0)
            try:
                assert win32event.WaitForSingleObject(hp, 6000) == 0
                assert win32process.GetExitCodeProcess(hp) == 0
            finally:
                hp.Close()
                thread.Close()
    finally:
        kernel.UnmapViewOfFile(ctypes.c_void_p(view))
        win32api.CloseHandle(handle)


def localized_title(catalog, key, language):
    directory = Path(__file__).resolve().parents[1] / "locales"
    return json.loads((directory / f"{catalog}.json").read_text(encoding="utf8"))[key][language]


def check_first_dialog(bench):
    """The first tool of a hidden tray launch must be visible on the first attempt."""
    token = uuid.uuid4().hex
    name = f"Local\\Picarina.UI.{token}"
    data = json.dumps(dict(kind="dialog", title="First tool", width=580, height=360,
                           body="", fields=[], buttons=["Close"]), separators=(",", ":")).encode()
    with mmap.mmap(-1, 4096, tagname=name) as request:
        request.write(struct.pack("<10I", 0x32554950, len(data), *([0] * 8)) + data)
        si = win32process.STARTUPINFO()
        si.lpDesktop = bench.desktop_name
        si.dwFlags = wc.STARTF_USESHOWWINDOW
        si.wShowWindow = wc.SW_HIDE
        args = [str(bench.exe), "--tool-ui", token]
        hp, thread, pid, _ = win32process.CreateProcess(
            str(bench.exe), subprocess.list2cmdline(args), None, None, False,
            subprocess.CREATE_NO_WINDOW, None, str(bench.exe.parent), si)
        hwnd = None
        try:
            hwnd = wait_for(lambda: bench.window("Picarina   ·   First tool"), 8)
            assert win32process.GetWindowThreadProcessId(hwnd)[1] == pid
            wait_for(lambda: gui.IsWindowVisible(hwnd), 3)
        finally:
            if hwnd and gui.IsWindow(hwnd):
                gui.PostMessage(hwnd, wc.WM_CLOSE, 0, 0)
            closed = win32event.WaitForSingleObject(hp, 6000)
            hp.Close()
            thread.Close()
            assert closed == 0
        assert struct.unpack_from("<I", request, 16)[0] == 5
    print("First tool of hidden launch appeared and closed normally")


def check_pinned_editor(bench, image, language):
    def find(catalog, key):
        title = localized_title(catalog, key, language) + "   ["
        return wait_for(lambda: next((h for h, t in windows(bench) if title in t), None), 8)

    with synthetic_frame(bench, image, "capture-pin", language) as worker:
        pin = find("recognition", "ocr.pinned")
        gui.PostMessage(pin, wc.WM_KEYDOWN, ord("E"), 1)
        gui.PostMessage(pin, wc.WM_KEYUP, ord("E"), 0xc0000001)
        editor = find("editor", "editor.title")
        gui.PostMessage(pin, wc.WM_CLOSE, 0, 0)
        wait_for(lambda: not gui.IsWindow(pin))
        # A surviving editor window alone is not proof that the worker lives.
        gui.PostMessage(editor, wc.WM_KEYDOWN, wc.VK_F1, 1)
        help_window = find("editor", "editor.help.title")
        assert worker.is_running()
        for hwnd in (help_window, editor):
            gui.PostMessage(hwnd, wc.WM_CLOSE, 0, 0)
            wait_for(lambda: not gui.IsWindow(hwnd))
    print("Editor opened from a pin remains responsive after the pin closes")


def check_frames(bench, image, folder, language="en"):
    profile = folder / "Picarina"
    profile.mkdir(exist_ok=True)
    (profile / "config.json").write_text(json.dumps({
        "schema_version": 1, "hotkeys": [], "language": language, "auto_update": False,
        "launch_with_windows": False, "card_duration_secs": 4
    }), encoding="utf-8")
    flows = [dict(Id=i, Clipboard="None", Save=True, Notify=True) for i in range(4)]
    settings = dict(Flows=flows, Folder=str(folder), Pattern="Test-{width}x{height}")
    (profile / "Capture.json").write_text(json.dumps(settings), encoding="utf-8")
    # Simulate a live language change that could not be written to config.json.
    other = "ru" if language == "en" else "en"
    for mode, title, inherited in [
        ("area", "Picarina Card ", None), ("quick", "Picarina Card ", None),
        ("capture-pin", localized_title("recognition", "ocr.pinned", language), None),
        ("capture-pin", localized_title("recognition", "ocr.pinned", other), other),
    ]:
        with synthetic_frame(bench, image, mode, inherited) as worker:
            handle = wait_for(lambda: next((hw for hw, t in windows(bench) if title in t), None), 10)
            time.sleep(1 if mode == "capture-pin" else .15)
            assert gui.IsWindowVisible(handle)
            client = psutil.Process(win32process.GetWindowThreadProcessId(handle)[1])
            assert client.exe() == worker.exe()
            assert_native(worker, client)
            if mode == "area":
                with Image.open(folder / f"Test-{image.width}x{image.height}.png") as result:
                    assert result.convert("RGB").tobytes() == image.tobytes()
            gui.PostMessage(handle, wc.WM_CLOSE, 0, 0)
            wait_for(lambda: not gui.IsWindow(handle))
            client.wait(6)
    # Use the same name twice, preserve the first capture and keep clipboard
    # publication disabled throughout the isolated workflow.
    flows[0].update(Notify=False, Effect="Invert", Thumbnail=True, ThumbnailSize=96, History=True, ShowText=True)
    (profile / "Capture.json").write_text(json.dumps(settings), encoding="utf-8")
    with synthetic_frame(bench, image, "area") as worker:
        worker.wait(8)
    stem = f"Test-{image.width}x{image.height}"
    with Image.open(folder / f"{stem} (2).png") as result:
        from PIL import ImageChops
        assert result.convert("RGB").tobytes() == ImageChops.invert(image).tobytes()
    with Image.open(folder / f"{stem} (2)-thumb.png") as thumb:
        assert max(thumb.size) == 96
    # Even a profile from an older version must only produce the requested files.
    assert not (profile / "History").exists()
    print("Native frame, exact PNG, cards, pin, unique naming, filters and thumbnail passed")


def check_editor(bench, output=None, expected=(48, 96, 164), language="en"):
    caption = localized_title("editor", "editor.title", language) + "   ["
    import win32ui
    def ready():
        return next((hwnd for hwnd, title in windows(bench) if caption in title), None)
    try:
        window = wait_for(ready, 12)
        wait_for(lambda: (gui.GetClientRect(window)[2] > 650 and gui.GetClientRect(window)[3] > 380), 4)
        sleep(.6)
        client = psutil.Process(win32process.GetWindowThreadProcessId(window)[1])
        controller = client.parent()
        assert client.name().lower() == "picarina.exe", client.name()
        assert controller and controller.exe() == client.exe()
        assert "--native-tool" in controller.cmdline()
        assert_native(controller, client)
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
            assert not gui.GetClassName(window).startswith("HwndWrapper"), "WPF editor window"
            if len(image.crop((30,65,w-30,h-30)).getcolors(8) or []) == 0:
                if output:
                    image.save(output)
                assert any(n > 100 and rgb == expected for n, rgb in image.getcolors(w*h)), "Source pixels missing"
        finally:
            mem.SelectObject(old)
            gui.DeleteObject(bmp.GetHandle())
            mem.DeleteDC()
            gui.ReleaseDC(window, hdc)
        gui.PostMessage(window, wc.WM_CLOSE, 0, 0)
        wait_for(lambda: not gui.IsWindow(window), 6)
        client.wait(6)
    except Exception:
        print("Isolated windows:", windows(bench))
        raise
    finally:
        for hwnd, title in windows(bench):
            if title.startswith("Picarina") and gui.GetClassName(hwnd) != "PicarinaViewer":
                gui.PostMessage(hwnd, wc.WM_CLOSE, 0, 0)


def check_cancelled_selectors(bench):
    # Only the synthetic build may reach this test. Stop before an action
    # can publish a frame, or a recording can start.
    for command in ("area", "quick", "capture-save", "capture-pin", "ocr", "qr", "delay3"):
        proc = bench.launch("--native-tool", "--task", command, "0")
        try:
            overlay = wait_for(lambda: next((h for h, _ in windows(bench)
                               if gui.GetClassName(h) == "PicarinaScreenshot"), None), 12)
            gui.PostMessage(overlay, wc.WM_CLOSE, 0, 0)
            assert win32event.WaitForSingleObject(proc.process, 8000) == 0, command
            assert win32process.GetExitCodeProcess(proc.process) == 0, command
            assert not gui.IsWindow(overlay)
        finally:
            win32api.CloseHandle(proc.process)
    print("Synthetic area, action chooser, save, pin, OCR, QR and delayed selectors passed")


def mark_and_select(overlay):
    # Exercise the exact same in-process editor in the tray/CLI selector.
    # The synthetic desktop is white and neither task publishes to Clipboard.
    def drag(x, y, right, bottom):
        gui.SendMessage(overlay, wc.WM_LBUTTONDOWN, wc.MK_LBUTTON, win32api.MAKELONG(x, y))
        gui.SendMessage(overlay, wc.WM_MOUSEMOVE, wc.MK_LBUTTON, win32api.MAKELONG(right, bottom))
        gui.SendMessage(overlay, wc.WM_LBUTTONUP, 0, win32api.MAKELONG(right, bottom))

    gui.SendMessage(overlay, wc.WM_KEYDOWN, ord("R"), 1)
    drag(76, 106, 316, 216)
    assert gui.IsWindow(overlay), "An annotation must not finish the region"
    gui.SendMessage(overlay, wc.WM_KEYDOWN, wc.VK_TAB, 1)
    drag(36, 46, 356, 246)


def main(exe, output, live, language="en", frames_only=False):
    ctypes.windll.user32.SetThreadDpiAwarenessContext(ctypes.c_void_p(-4))
    with TemporaryDirectory(prefix="picarina-studio-") as root:
        folder = Path(root)
        if live:
            project = Path(__file__).resolve().parents[1]
            fixture = folder / "picarina.exe"
            subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                            str(project / "tools" / "Build.ps1"), "-SyntheticCapture", "-Output", str(fixture)],
                           check=True, creationflags=subprocess.CREATE_NO_WINDOW)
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
        check_frames(bench, img, folder, language)
        if frames_only:
            return
        check_first_dialog(bench)
        check_pinned_editor(bench, img, language)
        native = bench.launch("--edit", str(sample))
        try:
            assert win32event.WaitForSingleObject(native.process, 10000) == 0
            assert win32process.GetExitCodeProcess(native.process) == 0
            check_editor(bench, output, language=language)
        finally:
            win32api.CloseHandle(native.process)

        def from_viewer(hwnd):
            gui.SendMessage(hwnd, wc.WM_KEYDOWN, ord("E"), 0)
            check_editor(bench, language=language)

        open_once(bench, sample, True, from_viewer)
        print("Image editor, Unicode file path, viewer handoff and clean close passed")
        if live:
            bench.exe = fixture
            shutil.copy2(exe.with_name("picarina_codecs.dll"), folder)
            check_cancelled_selectors(bench)
            native = bench.launch("--capture-edit")
            try:
                assert win32event.WaitForSingleObject(native.process, 10000) == 0
                assert win32process.GetExitCodeProcess(native.process) == 0
                overlay = wait_for(lambda: next((h for h, _ in windows(bench)
                                   if gui.GetClassName(h) == "PicarinaScreenshot"), None), 12)
                pid = win32process.GetWindowThreadProcessId(overlay)[1]
                child = win32api.OpenProcess(wc.SYNCHRONIZE, False, pid)
                try:
                    mark_and_select(overlay)
                    caption = localized_title("editor", "editor.title", language) + "   ["
                    editor = wait_for(lambda: next((h for h, t in windows(bench) if caption in t), None), 12)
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
                    # The CLI launcher has already exited. Its workflow worker
                    # owns --grab and can still hold the fixture EXE and DLL
                    # after publishing the PNG. Wait for that exact process.
                    selector = psutil.Process(win32process.GetWindowThreadProcessId(overlay)[1])
                    worker = selector.parent()
                    assert worker and Path(worker.exe()).resolve() == fixture.resolve()
                    mark_and_select(overlay)
                    worker.wait(12)
                    saved = destination / "Тест 320x200.png"
                    assert saved.is_file() and saved.stat().st_size
                    with Image.open(saved) as picture:
                        assert picture.size == (320, 200)
                        image = picture.convert("RGB")
                        assert image.getpixel((120, 60)) == (255, 83, 95)
                        assert image.getpixel((120, 100)) == (255, 255, 255)
                        assert image.getpixel((0, 0)) == (255, 255, 255)
                    print("Named workflow CLI and isolated saved capture passed")
                finally:
                    if gui.IsWindow(overlay):
                        gui.PostMessage(overlay, wc.WM_CLOSE, 0, 0)
            finally:
                win32api.CloseHandle(native.process)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--live", action="store_true", help="Build and test an inactive synthetic screen selector")
    parser.add_argument("--language", choices=["en", "ru"], default="en")
    parser.add_argument("--frames-only", action="store_true", help="Test only isolated frame workers and notifications")
    options = parser.parse_args()
    check_commands()
    main(options.exe.resolve(strict=True), options.output.resolve() if options.output else None, options.live, options.language, options.frames_only)
