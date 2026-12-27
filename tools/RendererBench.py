"""Run two Build.ps1 -RendererBench binaries. Requires psutil on Windows.

python tools/RendererBench.py dist/settings_d3d12.exe dist/settings_d3d11.exe --runs 2
"""
import argparse
import ctypes
import hashlib
import json
import math
import shutil
import statistics
import subprocess
import tempfile
import time
from pathlib import Path

import psutil

ROOT = Path(__file__).resolve().parents[1]
DIST = ROOT / "dist"
MODES = {"1": ("wave", 75), "2": ("redraw", 600)}
PIXELS = 1125 * 800


def cpu_sample(proc, child):
    # Windows' time accounting has coarse granularity on light animation.
    # Also collect actual process cycles over the same interval.
    cycles = ctypes.c_uint64()
    if not ctypes.windll.kernel32.QueryProcessCycleTime(ctypes.c_void_p(int(child._handle)), ctypes.byref(cycles)):
        raise ctypes.WinError()
    times = proc.cpu_times()
    return (times.user + times.system) * 1000, cycles.value


def memory(proc):
    info = proc.memory_full_info()
    return {key + "_mib": round(getattr(info, key) / 2**20, 2) for key in ("private", "uss")}


def measure(exe, directory):
    samples = {key: [] for key in MODES}
    result = {}
    start = time.perf_counter()
    with subprocess.Popen([exe], cwd=directory, creationflags=subprocess.CREATE_NO_WINDOW,
                          stderr=subprocess.PIPE, text=True, encoding="utf-8", errors="replace") as child:
        proc = psutil.Process(child.pid)
        for line in child.stderr:
            match line.split():
                case ["first", us]:
                    result["first"] = {"launch_ms": round((time.perf_counter() - start) * 1000, 3),
                                       "render_us": int(us), **memory(proc)}
                case ["start", mode] if mode in MODES:
                    before_ms, before_cycles = cpu_sample(proc, child)
                case ["done", mode, elapsed] if mode in MODES:
                    end_ms, end_cycles = cpu_sample(proc, child)
                    name, count = MODES[mode]
                    result[name] = {"frames": count, "elapsed_ms": int(elapsed),
                                    "cpu_ms": round(end_ms - before_ms, 2),
                                    "cpu_mcycles": round((end_cycles - before_cycles) / 1e6, 2),
                                    **memory(proc)}
                case ["lat", mode, *values]:
                    samples[mode].extend(map(int, values))
                case ["start" | "done", "0", *_]:
                    pass  # Warmup.
                case _:
                    print(line.rstrip())
    if child.returncode or "first" not in result:
        raise RuntimeError(f"{exe.name} failed (exit {child.returncode})")
    for mode, (name, count) in MODES.items():
        timings = sorted(samples[mode])
        if len(timings) != count:
            raise RuntimeError(f"{name}: expected {count} frames, got {len(timings)}")
        result[name]["median_us"] = statistics.median(timings)
        result[name]["mean_us"] = round(statistics.mean(timings), 2)
        result[name]["over_10ms"] = sum(us > 10_000 for us in timings)
        for p in (95, 99):
            result[name][f"p{p}_us"] = timings[math.ceil(count * p / 100) - 1]
    frame = (directory / "frame.raw").read_bytes()
    if len(frame) != PIXELS * 4 or len(set(frame[:32768])) <= 4:
        raise RuntimeError("Missing or invalid BGRA frame")
    result["frame_sha256"] = hashlib.sha256(frame).hexdigest()
    return result, frame


def compare(a, b):
    changed = alpha = worst = 0
    for i in range(0, len(a), 4):
        if a[i:i+4] == b[i:i+4]:
            continue
        changed += 1
        alpha += a[i+3] != b[i+3]
        worst = max(worst, *(abs(a[j] - b[j]) for j in range(i, i+3)))
    return {"changed_pixels": changed, "alpha_mismatches": alpha, "max_rgb_delta": worst,
            "passed": alpha == 0 and worst <= 1}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("d3d12", type=Path)
    parser.add_argument("d3d11", type=Path)
    parser.add_argument("--runs", type=int, default=2, help="number of pairs (alternating AB/BA)")
    parser.add_argument("--output", type=Path, default=DIST / "renderer-bench.json")
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")
    binaries = {"D3D12": args.d3d12, "D3D11": args.d3d11}
    hashes = {}
    for name, path in binaries.items():
        binary = path.read_bytes()
        # Catch accidentally passing the normal application or reversing the pair.
        if b"Settings Bench" not in binary or b"frame.raw" not in binary or (name.lower() + ".dll").encode() not in binary:
            parser.error(f"{path} is not a {name} -RendererBench build")
        hashes[name] = hashlib.sha256(binary).hexdigest()
    DIST.mkdir(exist_ok=True)
    pairs = []
    for run in range(args.runs):
        results, frames = {}, {}
        order = reversed(binaries) if run % 2 else binaries
        for name in order:
            with tempfile.TemporaryDirectory(dir=DIST) as tmp:
                directory = Path(tmp)
                shutil.copytree(ROOT / "assets/fonts", directory / "fonts")
                exe = directory / "settings.exe"
                shutil.copyfile(binaries[name], exe)
                result, frames[name] = measure(exe, directory)
            results[name] = result
            print(f"Pair {run+1} {name} first {result['first']['launch_ms']} ms")
            for key in ("wave", "redraw"):
                m = result[key]
                print(f"  {key} median/p95/p99 {m['median_us']}/{m['p95_us']}/{m['p99_us']} us, "
                      f"CPU {m['cpu_mcycles']} Mcycles, private/USS {m['private_mib']}/{m['uss_mib']} MiB")
        diff = compare(frames["D3D12"], frames["D3D11"])
        print(f"  {diff['changed_pixels']}/{PIXELS} pixels changed, max RGB delta "
              f"{diff['max_rgb_delta']}, alpha mismatches {diff['alpha_mismatches']}")
        pairs.append({"order": list(results), "results": results, "comparison": diff})
    report = {"size": [1125, 800], "scale": 1.25, "exe_sha256": hashes, "pairs": pairs}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(args.output)
    if not all(pair["comparison"]["passed"] for pair in pairs):
        raise SystemExit("Frame mismatch exceeds RGB tolerance or changes alpha")


if __name__ == "__main__":
    main()
