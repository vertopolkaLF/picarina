"""Measure offscreen capture setup and image jobs without touching the clipboard.

Build with tools/Build.ps1 -PerfBench -Output dist/PerfBench.exe.
Requires 64-bit Windows, psutil and Pillow. A normal Picarina can stay running.
"""
import argparse
import hashlib
import json
import os
import random
import subprocess
import tempfile
from pathlib import Path
from statistics import median

import psutil
from PIL import Image

MARKER = "Picarina.PerfBench"
MODES = ("capture", "paste", "file", "convert")


def fixture(folder, width, height):
    size = width // 12, height // 12
    rgb = random.Random(24).randbytes(size[0] * size[1] * 3)
    image = Image.frombytes("RGB", size, rgb)
    image.resize((width, height), Image.Resampling.BICUBIC).save(folder / "input.png")


def measure(exe, mode, folder):
    output, preview = folder / "result.bin", folder / "preview.rgba"
    for path in (output, preview):
        path.unlink(missing_ok=True)
    sample = None
    env = dict(os.environ, APPDATA=str(folder), LOCALAPPDATA=str(folder))
    with subprocess.Popen([exe, mode], cwd=folder, env=env, creationflags=subprocess.CREATE_NO_WINDOW,
                          stderr=subprocess.PIPE, text=True, encoding="utf-8", errors="replace") as child:
        proc = psutil.Process(child.pid)
        for line in child.stderr:
            if not line.startswith(MARKER + " "):
                print(line.rstrip(), flush=True)
                continue
            _, elapsed, queued = line.split()
            mem = proc.memory_info()
            sample = dict(elapsed_ms=int(elapsed) / 1000, rss_mib=mem.rss / 2**20,
                          private_mib=mem.private / 2**20, peak_rss_mib=mem.peak_wset / 2**20)
            if mode != "capture":
                sample["queue_ms"] = int(queued) / 1000
    if child.returncode or sample is None:
        raise RuntimeError(f"{exe.name} {mode} failed ({child.returncode})")
    if mode == "capture":
        return sample, None
    with Image.open(output) as result, Image.open(folder / "input.png") as source:
        result.load()
        if result.size != source.size or result.format != ("PNG" if mode == "file" else "JPEG"):
            raise RuntimeError("Wrong conversion result")
    if mode == "file" and output.read_bytes() != (folder / "input.png").read_bytes():
        raise RuntimeError("Paste as file changed the source bytes")
    if preview.stat().st_size != 128 * 72 * 4:
        raise RuntimeError("Wrong preview dimensions")
    return sample, tuple(hashlib.sha256(p.read_bytes()).hexdigest() for p in (output, preview))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--runs", type=int, default=5)
    parser.add_argument("--modes", nargs="+", choices=MODES, default=MODES)
    parser.add_argument("--output", type=Path, help="save all samples as JSON")
    args = parser.parse_args()
    if args.runs <= 0:
        parser.error("Choose at least one run")
    paths = {"current": args.exe.resolve(strict=True)}
    if args.baseline:
        paths["baseline"] = args.baseline.resolve(strict=True)
    for exe in paths.values():
        if MARKER.encode() not in exe.read_bytes():
            parser.error(f"{exe} is not a -PerfBench executable")
    records = {}
    with tempfile.TemporaryDirectory(prefix="picarina-perf-") as directory:
        folder = Path(directory)
        for width, height in ((1920, 1080), (3840, 2160)):
            if any(m != "capture" for m in args.modes):
                fixture(folder, width, height)
            for mode in args.modes:
                if mode == "capture" and width != 1920:
                    continue
                key = mode if mode == "capture" else f"{mode}-{width}x{height}"
                rows = {name: [] for name in paths}
                expected = None
                for i in range(args.runs):
                    for name in reversed(paths) if i % 2 else paths:
                        sample, hashes = measure(paths[name], mode, folder)
                        if expected is not None and expected != hashes:
                            raise RuntimeError(f"{key} output or preview changed in {name} run {i+1}")
                        expected = hashes
                        rows[name].append(sample)
                summary = {name: {k: round(median(r[k] for r in samples), 3) for k in samples[0]}
                           for name, samples in rows.items()}
                records[key] = dict(medians=summary, samples=rows, sha256=expected)
                print(key, json.dumps(summary), flush=True)
    if args.output:
        args.output.write_text(json.dumps(records, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
