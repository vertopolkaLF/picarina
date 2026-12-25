"""Measure launch through first completed image paint on an inactive desktop."""
import argparse
import ctypes
from pathlib import Path
from statistics import median
from tempfile import TemporaryDirectory
from time import perf_counter, sleep

import win32api
import win32con
import win32event
import win32gui
import win32process
from PIL import Image

from Benchmark import Bench

get_prop = ctypes.windll.user32.GetPropW
get_prop.argtypes = [ctypes.c_void_p, ctypes.c_wchar_p]
get_prop.restype = ctypes.c_void_p


def open_once(bench, file, explicit, check=None):
    args = ["--view", str(file)] if explicit else [str(file)]
    start = perf_counter()
    process = bench.launch(*args)
    window = None
    try:
        while perf_counter() - start < 10:
            if not window:
                handle = win32gui.FindWindow("PicarinaViewer", None)
                if handle and win32process.GetWindowThreadProcessId(handle)[1] == process.pid:
                    window = handle
            if window and win32gui.IsWindowVisible(window) and get_prop(window, "Picarina.FirstPaint"):
                elapsed = (perf_counter() - start) * 1000
                assert win32gui.GetWindowText(window) == file.name
                if check:
                    check(window)
                return elapsed
            if win32event.WaitForSingleObject(process.process, 0) == 0:
                raise RuntimeError(f"Viewer exited before displaying {file}")
            sleep(.001)
        raise TimeoutError(f"No image paint for {file}")
    finally:
        if window and win32gui.IsWindow(window):
            win32gui.PostMessage(window, win32con.WM_KEYDOWN, win32con.VK_ESCAPE, 0)
        try:
            if win32event.WaitForSingleObject(process.process, 5000):
                raise RuntimeError("Viewer did not close on Esc")
            if win32process.GetExitCodeProcess(process.process):
                raise RuntimeError("Viewer failed")
        finally:
            win32api.CloseHandle(process.process)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--cycles", type=int, default=5)
    args = parser.parse_args()
    if args.cycles < 1:
        parser.error("Choose at least one cycle")
    with TemporaryDirectory(prefix="picarina-view-") as tmp:
        folder = Path(tmp)
        bench = Bench(args.exe.resolve(strict=True), folder, 0)
        for width, height in [(800, 600), (1920, 1080), (3840, 2160)]:
            image = Image.effect_noise((width, height), 50).convert("RGB")
            for ext in ("jpg", "png"):
                file = folder / f"Фото {width}x{height}.{ext}"
                image.save(file, quality=88, compress_level=1)
                times = [open_once(bench, file, i % 2) for i in range(args.cycles)]
                print(f"{width}x{height} {ext}  median {median(times):.1f} ms"
                      f"  range {min(times):.1f}..{max(times):.1f} ms", flush=True)
