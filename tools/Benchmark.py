"""Windows x64 release regression test. Requires pywin32, psutil and Pillow.

python tools/Benchmark.py path/to/picpaster.exe --cycles 3 --seconds 30
The desktop is never activated. Use a local build without a configured update feed.
"""
import argparse
import ctypes as c
import json
import os
import random
import subprocess
import tempfile
from pathlib import Path
from statistics import mean
from time import perf_counter as now, sleep

import psutil
import pywintypes
import win32api
import win32con as wc
import win32event
import win32gui as gui
import win32process
import win32service
from PIL import Image

MIB = 1024 ** 2
IPC_CLASS = "PicPasterIpcWindow"
SETTINGS = "PicPaster Settings"


class Startup(c.Structure):
    # STARTUPINFOW on x64. Remaining fields are zero.
    _fields_ = [("cb", c.c_ulong), ("reserved", c.c_void_p), ("desktop", c.c_wchar_p),
                ("rest", c.c_byte * 80)]


class ProcessInfo(c.Structure):
    _fields_ = [("process", c.c_void_p), ("thread", c.c_void_p),
                ("pid", c.c_ulong), ("tid", c.c_ulong)]


class CopyData(c.Structure):
    _fields_ = [("tag", c.c_size_t), ("size", c.c_uint), ("data", c.c_char_p)]


def emit(phase, **fields):
    print(json.dumps(dict(phase=phase, **fields)), flush=True)


def wait_for(check, timeout=15):
    end = now() + timeout
    while now() < end:
        result = check()
        if result:
            return result
        sleep(.005)
    raise TimeoutError(f"Timed out waiting for {check}")


class Bench:
    def __init__(self, exe, folder, limit):
        self.limit = limit
        self.exe = exe
        self.folder = folder
        self.desktop_name = f"PicPasterBench-{os.getpid()}"
        self.desktop = win32service.CreateDesktop(self.desktop_name, 0, 0x1FF, None)
        self.desktop.SetThreadDesktop()
        self.ipc = None

    def launch(self, *args):
        si = Startup(c.sizeof(Startup), None, self.desktop_name)
        pi = ProcessInfo()
        cmd = c.create_unicode_buffer(subprocess.list2cmdline([str(self.exe), *args]))
        if not c.windll.kernel32.CreateProcessW(str(self.exe), cmd, None, None, False,
                                               subprocess.CREATE_NO_WINDOW, None,
                                               str(self.exe.parent), c.byref(si), c.byref(pi)):
            raise c.WinError()
        win32api.CloseHandle(pi.thread)
        return pi

    def window(self, title):
        try:
            for handle in self.desktop.EnumDesktopWindows():
                if not title:
                    if (gui.GetClassName(handle) == IPC_CLASS and
                            win32process.GetWindowThreadProcessId(handle)[1] == self.root.pid):
                        return handle
                elif gui.GetWindowText(handle).startswith(title):
                    return handle
        except pywintypes.error as exc:
            # EnumDesktopWindows also returns FALSE on an empty desktop.
            if exc.winerror not in (0, 1400):
                raise
        return None

    def send(self, command):
        data = CopyData(0x5050434D, len(command), command)
        gui.SendMessageTimeout(self.ipc, wc.WM_COPYDATA, 0, c.addressof(data), 2, 3000)

    def sample(self, history=None):
        # Sum the working sets, including shared pages once per process.
        procs = [self.root] + self.root.children(recursive=True)
        rss = private = cpu = count = 0
        for proc in procs:
            try:
                memory = proc.memory_info()
                times = proc.cpu_times()
            except psutil.NoSuchProcess:
                if proc == self.root:
                    raise
                continue
            rss += memory.rss
            private += memory.private
            cpu += times.user + times.system
            if history is not None:
                history[proc.pid] = times.user + times.system
            count += 1
        return count, rss / MIB, private / MIB, cpu

    def rest(self):
        wait_for(lambda: not self.root.children())
        if not self.root.is_running() or self.window(SETTINGS) or self.window("PicPaster Card "):
            raise RuntimeError("Did not return to the tray")

    def measure(self, name, seconds, idle=True, scroll=None):
        if idle:
            self.rest()
        start = now()
        rows = [self.sample()]
        while now() - start < seconds:
            if scroll:
                # Deliver only to this test window on the inactive desktop.
                delta = 120 if (len(rows) // 5) % 2 else -120
                gui.PostMessage(scroll, wc.WM_MOUSEWHEEL, win32api.MAKELONG(0, delta & 65535),
                                win32api.MAKELONG(*gui.ClientToScreen(scroll, (525, 405))))
            sleep(.1)
            rows.append(self.sample())
        elapsed = now() - start
        count, rss, private, cpu = zip(*rows)
        if len(set(count)) != 1:
            raise RuntimeError(f"Process count changed during {name}")
        emit(name, seconds=round(elapsed, 2), processes=count[0],
             rss_mib=round(mean(rss), 3), max_rss_mib=round(max(rss), 3),
             private_mib=round(mean(private), 3), handles=self.root.num_handles(),
             cpu_pct=round((cpu[-1]-cpu[0]) * 100 / elapsed / os.cpu_count(), 4))
        if idle and (count[0] != 1 or max(rss) > self.limit):
            raise RuntimeError(f"Idle budget exceeded in {name}")

    def settings(self, seconds):
        start = now()
        self.send(b"open-settings")
        h = wait_for(lambda: self.window(SETTINGS))
        wait_for(lambda: gui.IsWindowVisible(h))
        gui.SendMessageTimeout(h, wc.WM_NULL, 0, 0, 2, 3000)
        emit("settings_ready", ms=round((now() - start) * 1000, 1))
        sleep(2)
        self.measure("settings", seconds, idle=False)
        gui.PostMessage(h, wc.WM_MOUSEMOVE, 0, win32api.MAKELONG(525, 405))
        self.measure("scroll", min(seconds, 12), idle=False, scroll=h)
        sleep(.75)
        self.measure("after_scroll", min(seconds, 3), idle=False)
        gui.PostMessage(h, wc.WM_CLOSE, 0, 0)
        self.measure("after_settings", 1)

    def menu(self):
        gui.PostMessage(self.ipc, wc.WM_APP + 1, 0, wc.WM_RBUTTONUP)
        owner = wait_for(lambda: self.window("PicPaster Menu"))
        sleep(.25)
        if gui.IsWindow(owner):
            gui.PostMessage(owner, wc.WM_CANCELMODE, 0, 0)
        self.measure("after_menu", 1)

    def conversion(self, source):
        out = source.with_suffix(".jpg")
        history = {}
        initial_cpu = self.sample(history)[3]
        start = now()
        client = self.launch("--convert-file", "jpg", str(source))
        ready = shown = None
        peak = visible_peak = 0
        visible = []
        try:
            while now() - start < 25:
                elapsed = now() - start
                if ready is None and out.exists() and out.stat().st_size >= 2:
                    with out.open("rb") as f:
                        f.seek(-2, os.SEEK_END)
                        if f.read() == b"\xff\xd9":
                            ready = elapsed
                count, rss, _, _ = self.sample(history)
                peak = max(peak, rss)
                h = self.window("PicPaster Card ")
                if h and gui.IsWindowVisible(h):
                    cloak = c.c_uint()
                    hr = c.windll.dwmapi.DwmGetWindowAttribute(c.c_void_p(int(h)), 14,
                                                               c.byref(cloak), 4)
                    if hr == 0 and not (cloak.value & 1):  # DWM_CLOAKED_APP
                        shown = shown or elapsed
                        visible.append(rss)
                        visible_peak = max(visible_peak, rss)
                if ready and shown and not h and count == 1:
                    break
                sleep(.005)
            else:
                raise TimeoutError(f"No complete file, popup and return to tray for {source}")
            if win32event.WaitForSingleObject(client.process, 3000) or win32process.GetExitCodeProcess(client.process):
                raise RuntimeError("Conversion client failed")
        finally:
            win32api.CloseHandle(client.process)
        with Image.open(out) as result, Image.open(source) as original:
            result.load()
            if result.size != original.size or result.format != "JPEG":
                raise RuntimeError("Unexpected conversion output")
        out.unlink()
        emit(source.stem, file_ms=round(ready*1000, 1), popup_ms=round(shown*1000, 1),
             returned_ms=round(elapsed*1000, 1), sampled_peak_mib=round(peak, 2),
             app_cpu_pct=round((sum(history.values())-initial_cpu)*100/elapsed/os.cpu_count(), 3),
             popup_mean_mib=round(mean(visible), 2), popup_peak_mib=round(visible_peak, 2))
        self.measure("after_conversion", 1)

    def run(self, seconds, cycles):
        inputs = []
        rng = random.Random(24)
        for width, height in [(1920, 1080), (3840, 2160)]:
            path = self.folder / f"{width}x{height}.png"
            size = (width//12, height//12)
            img = Image.frombytes("RGB", size, rng.randbytes(size[0]*size[1]*3))
            img.resize((width, height), Image.Resampling.BICUBIC).save(path)
            inputs.append(path)
        start = now()
        pi = self.launch("--background")
        try:
            self.root = psutil.Process(pi.pid)
            self.ipc = wait_for(lambda: self.window(None))
            gui.SendMessageTimeout(self.ipc, wc.WM_NULL, 0, 0, 2, 3000)
            emit("ipc_ready", ms=round((now()-start)*1000, 1))
            sleep(1)
            self.measure("background", seconds)
            for _ in range(cycles):
                self.menu()
                self.settings(seconds)
                for path in inputs:
                    self.conversion(path)
            self.measure("final", seconds)
        finally:
            try:
                if self.ipc and gui.IsWindow(self.ipc):
                    self.send(b"quit")
            finally:
                if win32event.WaitForSingleObject(pi.process, 5000):
                    win32api.TerminateProcess(pi.process, 1)
                code = win32process.GetExitCodeProcess(pi.process)
                win32api.CloseHandle(pi.process)
        if code:
            raise RuntimeError(f"Unexpected exit code {code}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--seconds", type=float, default=10)
    parser.add_argument("--cycles", type=int, default=1)
    parser.add_argument("--limit", type=float, default=20)
    args = parser.parse_args()
    if args.seconds <= 0 or args.cycles < 1 or c.sizeof(c.c_void_p) != 8:
        parser.error("Use x64 Python, positive seconds and at least one cycle")
    if any((p.info["name"] or "").lower() == "picpaster.exe" for p in psutil.process_iter(["name"])):
        parser.error("PicPaster is already running")
    with tempfile.TemporaryDirectory(prefix="picpaster-bench-") as directory:
        folder = Path(directory)
        os.environ.update(APPDATA=directory, TMP=directory, TEMP=directory)
        profile = folder / "PicPaster"
        profile.mkdir()
        (profile / "config.json").write_text(json.dumps(dict(
            schema_version=1, auto_update=False, launch_with_windows=True, card_duration_secs=4,
            ui_scale_milli=1200, hotkeys=[dict(id=1, mods=3, vk=86, mouse_mask=0,
                                               modifiers_only=False, action="SelectFormatAndPaste")]
        )), encoding="utf-8")
        Bench(args.exe.resolve(strict=True), folder, args.limit).run(args.seconds, args.cycles)
