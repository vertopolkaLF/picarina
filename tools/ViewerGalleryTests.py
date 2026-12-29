"""Headless correctness, memory, and speed A/B comparison against 2255b7f for viewer_gallery.h."""
import ctypes
from io import BytesIO
import os
import subprocess
import tempfile
from pathlib import Path
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parent.parent
HARNESS = ROOT / "tools" / "ViewerGalleryTests.c"

FILE_ATTRIBUTE_HIDDEN = 0x2
FILE_ATTRIBUTE_SYSTEM = 0x4


def run_cmd(cmd, cwd=None):
    res = subprocess.run(cmd, cwd=cwd, creationflags=subprocess.CREATE_NO_WINDOW, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if res.returncode != 0:
        raise RuntimeError(f"Command failed ({res.returncode}): {cmd}\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}")
    return res.stdout.strip()


BASE = "2255b7fd57794269a67fbd2d5793cccef2495088"


def compile_variant(out_exe: Path, source: Path):
    cmd = [
        "gcc", "-O2", "-std=c23", "-D_WIN32_WINNT=0x0A00",
        "-DUNICODE", "-D_UNICODE",
        "-Wall", "-Wextra", "-municode", "-fwhole-program",
        f"-I{source}", f"-I{ROOT / 'native'}",
        str(HARNESS), "-o", str(out_exe),
        "-lole32", "-luuid", "-lwindowscodecs", "-lgdi32", "-luser32",
    ]
    run_cmd(cmd)


def run(exe, *args):
    return dict(token.split("=", 1) for token in run_cmd([exe, *args]).split()[1:])


def make_folder(base: Path, name: str, count: int, equal_ts: bool, non_images: int = 0):
    # Use a realistic deep directory path (~85 chars) to expose directory-prefix duplication.
    folder = base / "Users_Test_Profile" / "Pictures_Collection_2025" / name
    folder.mkdir(parents=True, exist_ok=True)
    exts = [".png", ".jpg", ".JPEG", ".webp", ".svg", ".gif", ".bmp"]
    target = None
    base_ts = 1700000000
    for i in range(count):
        ext = exts[i % len(exts)]
        if i % 7 == 0:
            fname = f"\u0424\u043e\u0442\u043e {count - i} ({i % 13}){ext}"
        elif i % 11 == 0:
            fname = f"IMG_{i:06d}_a-b{ext}"
        elif i % 13 == 0:
            fname = f"img_{i:06d}_ab{ext}"
        else:
            fname = f"Photo {count - i}{ext}"
        p = folder / fname
        p.write_bytes(b"")
        ts = base_ts if equal_ts else (base_ts + (i * 37) % (count // 3 + 1))
        os.utime(p, (ts, ts))
        if i == count // 2:
            target = p
    for i in range(non_images):
        p = folder / f"notes_{i:05d}.txt"
        p.write_bytes(b"")
        os.utime(p, (base_ts, base_ts))
    # Edge cases: hidden image (must be skipped), subdirectory (must be skipped),
    # file with no extension (skipped), uppercase ext, multi-dot filename.
    hidden = folder / "secret_hidden.png"
    hidden.write_bytes(b"")
    ctypes.windll.kernel32.SetFileAttributesW(str(hidden), FILE_ATTRIBUTE_HIDDEN)
    sysfile = folder / "system_file.jpg"
    sysfile.write_bytes(b"")
    ctypes.windll.kernel32.SetFileAttributesW(str(sysfile), FILE_ATTRIBUTE_SYSTEM)
    (folder / "subdir.png").mkdir()
    (folder / "noext").write_bytes(b"")
    (folder / "multi.dot.archive.png").write_bytes(b"")
    return folder, target


def make_edge_hidden_current(base: Path):
    folder = base / "edge_hidden_current"
    folder.mkdir(parents=True, exist_ok=True)
    cur = folder / "current_hidden.weirdext"
    cur.write_bytes(b"")
    ctypes.windll.kernel32.SetFileAttributesW(str(cur), FILE_ATTRIBUTE_HIDDEN)
    for nm in ["Photo 1.png", "Photo 2.png", "Photo 10.png", "Photo 09.png", "photo 9.png",
               "a-b.png", "ab.png", "a_b.png", "\u0401\u043b\u043a\u0430.png", "\u0415\u043b\u043a\u0430.png",
               "\u5c71\U0001f30b.png", "e\u0301.png", "\u00e9.png"]:
        p = folder / nm
        p.write_bytes(b"")
        os.utime(p, (1700000000, 1700000000))
    os.utime(cur, (1700000000, 1700000000))
    return folder, cur


def main():
    if not __debug__:
        raise RuntimeError("Run without -O to enable assertions")
    with tempfile.TemporaryDirectory(prefix="picarina-gallery-") as tmp_str:
        tmp = Path(tmp_str)
        # The host and its gallery share private state and timer handlers.
        # Build the reference with its own matching viewer and headers.
        archive = subprocess.check_output(["git", "archive", "--format=zip", BASE, "native"], cwd=ROOT)
        with ZipFile(BytesIO(archive)) as source:
            source.extractall(tmp)
        old, new = tmp / "base.exe", tmp / "new.exe"
        compile_variant(old, tmp / "native")
        compile_variant(new, ROOT / "native")
        a, b = tmp / "base.bin", tmp / "new.bin"

        def compare(target, count, ready=1, repeats="1"):
            x = run(old, "scan", target, repeats, a)
            y = run(new, "scan", target, repeats, b)
            assert a.read_bytes() == b.read_bytes()
            assert int(y["count"]) == count and int(y["ready"]) == ready, y
            assert all(x[k] == y[k] for k in ("count", "ready", "initial", "hash")), (x, y)
            if ready:
                assert b.read_text("utf-8").splitlines()[int(y["initial"])] == target.name
            print(f"{count} files, exact order, ready={ready}")
            if repeats != "1":
                for row in (x, y):
                    print(f"  avg {row['avg_ms']} ms, best {row['best_ms']} ms, "
                          f"live {row['live_bytes']} B, peak {row['peak_bytes']} B, allocs {row['allocs']}")

        folder, target = make_edge_hidden_current(tmp)
        compare(target, 14)
        compare(folder / "missing.png", 13, 0)
        run_cmd([new, "cancel", target])
        deep = Path("\\\\?\\" + str(tmp)) / ("d" * 200) / ("e" * 200) / ("f" * 90)
        deep.mkdir(parents=True)
        long_file = deep / ("z" * 245 + ".png")
        long_file.touch()
        compare(long_file, 1)
        long_file.unlink()
        for directory in (deep, deep.parent, deep.parent.parent):
            directory.rmdir()
        for label, count, equal, other in [("mixed", 12000, False, 4000), ("equal", 15000, True, 0)]:
            _, target = make_folder(tmp, label, count, equal, other)
            for exe in (old, new):
                run(exe, "scan", target, "1")
            compare(target, count + 1, repeats="5")
            partial = run(new, "partial", target, "1", b)
            assert partial["count"] == "128" and partial["ready"] == "0", partial
            assert set(b.read_text("utf-8").splitlines()) <= set(a.read_text("utf-8").splitlines())

        x, y = run(old, "tile", a), run(new, "tile", b)
        assert x["cur_hash"] == y["cur_hash"] and x["cur_wh"] == y["cur_wh"]
        assert a.stat().st_size == (152 * 116 * 2 + 271 * 87) * 4 and a.read_bytes() == b.read_bytes()
        print("Exact tiles", x, y)


if __name__ == "__main__":
    main()
