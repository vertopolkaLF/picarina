"""Build the real panel on a 120 DPI offscreen surface and check glyph spacing."""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
WIDTH, HEIGHT = 448, 60  # 358 x 48 points at 125%, rounded to physical pixels


def measure(path):
    data = path.read_bytes()
    if len(data) != WIDTH * HEIGHT * 4:
        raise ValueError("Expected a 448x60 BGRA surface")
    # Sample the digit columns only, excluding the status dot and controls.
    # Compare neutral ink against the gradient in that same scanline.
    contrast = {}
    for y in range(5, HEIGHT - 5):
        start = y * WIDTH * 4
        values = [min(data[i:i+3]) for i in range(start + 44*4, start + 126*4, 4)]
        contrast[y] = max(values) - min(values)
    # Half-contrast edge per line, since the subtitle uses dimmer ink.
    def ink(rows):
        peak = max(contrast[y] for y in rows)
        if peak < 100:
            raise ValueError(f"Missing text in {path.name}")
        return [y for y in rows if 2 * contrast[y] >= peak]

    timer = ink(range(5, HEIGHT // 2))
    size = ink(range(HEIGHT // 2, HEIGHT - 5))
    gap = size[0] - timer[-1] - 1
    print(f"{path.stem}: timer {timer[0]}..{timer[-1]}, size {size[0]}..{size[-1]}, gap {gap}px")
    if gap != 7:
        raise ValueError(f"Expected 7px, got {gap}px")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--renderer", choices=("D3D11", "D3D12"), default="D3D11")
    args = parser.parse_args()
    dist = ROOT / "dist"
    dist.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dist, prefix="gap-") as folder:
        exe = Path(folder) / "gaplab.exe"
        subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass",
                        "-File", "tools/Build.ps1", "-Renderer", args.renderer,
                        "-RecordGapTest", "-Output", str(exe)],
                       cwd=ROOT, check=True, creationflags=subprocess.CREATE_NO_WINDOW)
        subprocess.run([str(exe)], cwd=folder, check=True, timeout=30,
                       creationflags=subprocess.CREATE_NO_WINDOW)
        for lang in ("en", "ru"):
            measure(Path(folder) / f"{lang}.raw")


if __name__ == "__main__":
    main()
