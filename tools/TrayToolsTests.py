"""Launch tray workers on an inactive desktop and cancel at the first prompt.

No tray registration, live screen pixels, clipboard access, file selection,
recording or changes to the user's windows. Only test-owned windows get WM_CLOSE.
"""
import argparse
import ctypes
import json
import os
import shutil
from contextlib import contextmanager
from pathlib import Path
from tempfile import TemporaryDirectory

import psutil
import win32api
import win32con as wc
import win32event
import win32gui as gui
import win32process

from PIL import Image

from Benchmark import Bench, CopyData, IPC_CLASS, wait_for
from NativeToolsTests import check_commands, localized_title, synthetic_frame, windows


@contextmanager
def prompt(bench, command, expected, target=0, exit_code=0):
    proc = bench.launch("--native-tool", "--task", command, str(target))
    worker = psutil.Process(proc.pid)

    def first_window():
        if win32event.WaitForSingleObject(proc.process, 0) == 0:
            raise AssertionError(f"{command} exited before showing a prompt")
        owned = {worker.pid, *(child.pid for child in worker.children(recursive=True))}
        return next(((h, title) for h, title in windows(bench)
                     if win32process.GetWindowThreadProcessId(h)[1] in owned
                     and (gui.GetClassName(h) == "#32770" or title.startswith("Picarina   "))), None)

    hwnd = None
    try:
        hwnd, title = wait_for(first_window, 12)
        if expected is None:
            assert gui.GetClassName(hwnd) == "#32770", (command, title)
        else:
            assert title.startswith(f"Picarina   ·   {expected}   ["), (command, title, expected)
        gui.SendMessageTimeout(hwnd, wc.WM_NULL, 0, 0, 2, 3000)
        yield hwnd
    finally:
        try:
            if hwnd and gui.IsWindow(hwnd):
                gui.PostMessage(hwnd, wc.WM_CLOSE, 0, 0)
                assert win32event.WaitForSingleObject(proc.process, 8000) == 0, command
                assert win32process.GetExitCodeProcess(proc.process) == exit_code, command
        finally:
            win32api.CloseHandle(proc.process)
    print(f"OK {command}", flush=True)


def missing_worker(bench, folder):
    # A successful CreateProcess is insufficient when the tool DLL is missing.
    messages = []

    def receive(hwnd, msg, wp, lp):
        if msg == wc.WM_COPYDATA:
            data = CopyData.from_address(lp)
            messages.append(ctypes.string_at(data.data, data.size))
            return 1
        return gui.DefWindowProc(hwnd, msg, wp, lp)

    wc_test = gui.WNDCLASS()
    wc_test.lpszClassName = IPC_CLASS
    wc_test.lpfnWndProc = receive
    wc_test.hInstance = win32api.GetModuleHandle(None)
    atom = gui.RegisterClass(wc_test)
    hwnd = gui.CreateWindow(atom, "", 0, 0, 0, 0, 0, 0, 0, wc_test.hInstance, None)
    exe = bench.exe
    try:
        bench.exe = folder / "missing-tools.exe"
        shutil.copy2(exe, bench.exe)
        proc = bench.launch("--native-tool", "--task", "editor", "0")
        try:
            def finished():
                gui.PumpWaitingMessages()
                return win32event.WaitForSingleObject(proc.process, 0) == 0
            wait_for(finished, 8)
            assert win32process.GetExitCodeProcess(proc.process) == 1
            assert messages == [b"tool-failed"], messages
        finally:
            win32api.CloseHandle(proc.process)
    finally:
        bench.exe = exe
        gui.DestroyWindow(hwnd)
        gui.UnregisterClass(atom, wc_test.hInstance)
    print("OK missing DLL reported to the tray", flush=True)


def check_prompts(exe, language):
    with TemporaryDirectory(prefix="picarina-menu-") as temp:
        root = Path(temp)
        os.environ.update(APPDATA=temp, LOCALAPPDATA=temp, PICARINA_UI_LANGUAGE=language)
        profile = root / "Picarina"
        profile.mkdir()
        # Workflows reach the file chooser without capturing or publishing anything.
        flows = [dict(Id=i, Source="Image file", Clipboard="None", Notify=False)
                 for i in (0, 1, 2, 3, 45)]
        (profile / "Capture.json").write_text(json.dumps(dict(Flows=flows, Folder=temp)), encoding="utf8")
        bench = Bench(exe, root, 0)

        def title(key):
            return localized_title(key.split(".")[0], key, language)

        # Give the window picker an actual target even on an empty desktop.
        with prompt(bench, "editor", title("editor.title")) as target:
            for command in ("windows", "inspect", "borderless"):
                with prompt(bench, command, title("tools.window"), target):
                    pass
        for command, key in {
            "monitors": "tools.monitor", "monitor-test": "tools.monitor",
            "custom": "tools.custom", "delay": "tools.delayed", "pin": "tools.pin_to_screen",
            "qr-make": "util.qr.create_title", "palette": "util.palette.title",
            "network": "util.network.title",
        }.items():
            with prompt(bench, command, title(key)):
                pass
        for command in (
            "project", "pin-file", "qr-file", "combine", "compare", "split", "contact-sheet",
            "batch", "thumbnails", "watermark", "batch-effects", "remove-meta", "icon", "analyze",
            "beautify", "effects", "remove-background", "metadata", "hash", "index", "watch",
            "trim", "gif-maker", "gif-trim", "play", "workflow-1", "workflow-2", "workflow-3",
            "workflow-45",
        ):
            with prompt(bench, command, None):
                pass
        for command in ("video", "video-thumbs"):
            if shutil.which("ffmpeg.exe") or exe.with_name("ffmpeg.exe").is_file():
                with prompt(bench, command, None):
                    pass
            else:
                with prompt(bench, command, "Picarina", exit_code=1):
                    pass
        # EnumWindows is scoped to the test desktop. Check that the worker
        # closes our actual pin, then reports the empty case on a second run.
        image = Image.new("RGB", (320, 180), (32, 64, 128))
        with synthetic_frame(bench, image, "capture-pin", language):
            pin = wait_for(lambda: next((h for h, _ in windows(bench)
                            if ctypes.windll.user32.GetPropW(ctypes.c_void_p(h), "Picarina.PinnedImage.v1")), None), 10)
            proc = bench.launch("--native-tool", "--task", "unpin", "0")
            try:
                assert win32event.WaitForSingleObject(proc.process, 8000) == 0
                assert win32process.GetExitCodeProcess(proc.process) == 0
                wait_for(lambda: not gui.IsWindow(pin))
            finally:
                win32api.CloseHandle(proc.process)
        print("OK closed synthetic pin", flush=True)
        # Empty desktop and missing last selection must give feedback.
        for command in ("unpin", "last"):
            with prompt(bench, command, "Picarina", exit_code=1):
                pass
        missing_worker(bench, root)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--language", choices=["en", "ru"], default="en")
    args = parser.parse_args()
    check_commands()
    check_prompts(args.exe.resolve(strict=True), args.language)
