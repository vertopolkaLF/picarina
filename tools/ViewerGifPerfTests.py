"""Headless pixel-exactness, memory, and speed A/B test for native/viewer_gif.h."""
import argparse
import struct
import subprocess
import tempfile
from pathlib import Path
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
BASE = "f92c0e0827661f5287fcc398dd01e4ba703f8884"
HARNESS = ROOT / "tools" / "ViewerGifPerfTests.c"


def run_cmd(cmd, cwd=None):
    res = subprocess.run(cmd, cwd=cwd, creationflags=subprocess.CREATE_NO_WINDOW, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if res.returncode != 0:
        raise RuntimeError(f"Command failed ({res.returncode}): {cmd}\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}")
    return res.stdout.strip()


def extract_base(rel_path: str, dest: Path):
    res = subprocess.run(["git", "show", f"{BASE}:{rel_path}"], cwd=ROOT, creationflags=subprocess.CREATE_NO_WINDOW, capture_output=True)
    if res.returncode != 0:
        raise RuntimeError(f"git show {BASE}:{rel_path} failed: {res.stderr.decode('utf-8', 'replace')}")
    dest.write_bytes(res.stdout)


def compile_variant(out_exe: Path, gif_hdr: Path, extra_flags=()):
    cmd = [
        "gcc", "-O2", "-std=c23", "-D_WIN32_WINNT=0x0A00",
        "-Wall", "-Wextra", "-municode",
        f"-I{ROOT / 'native'}",
        f"-DTEST_GIF_HEADER=\"{gif_hdr.as_posix()}\"",
        *extra_flags,
        str(HARNESS), "-o", str(out_exe),
        "-lole32", "-luuid", "-lwindowscodecs", "-lgdi32", "-luser32",
    ]
    run_cmd(cmd, cwd=out_exe.parent)


def parse_kv(line: str):
    out = {}
    for token in line.split()[1:]:
        if "=" in token:
            k, v = token.split("=", 1)
            out[k] = v
    return out


def lzw_encode_gif(indices: bytes, min_code_size: int = 8) -> bytes:
    """Minimal valid GIF LZW encoder (uncompressed-style with periodic clear codes)."""
    clear = 1 << min_code_size
    eoi = clear + 1
    code_bits = min_code_size + 1
    out = bytearray()
    bit_buf = 0
    bit_cnt = 0

    def emit(code):
        nonlocal bit_buf, bit_cnt
        bit_buf |= (code << bit_cnt)
        bit_cnt += code_bits
        while bit_cnt >= 8:
            out.append(bit_buf & 0xFF)
            bit_buf >>= 8
            bit_cnt -= 8

    emit(clear)
    count = 0
    limit = (1 << code_bits) - eoi - 2
    for b in indices:
        emit(b)
        count += 1
        if count >= limit:
            emit(clear)
            count = 0
    emit(eoi)
    if bit_cnt:
        out.append(bit_buf & 0xFF)

    blocks = bytearray([min_code_size])
    for i in range(0, len(out), 255):
        chunk = out[i:i + 255]
        blocks.append(len(chunk))
        blocks.extend(chunk)
    blocks.append(0)
    return bytes(blocks)


def build_raw_gif(width: int, height: int, frames, loop=0) -> bytes:
    """Build deterministic GIF89a with exact sub-rect positions, disposal, delays, and transparency.
    frames: list of dict(left, top, w, h, disposal, delay_cs, trans_idx_or_None, pixels_bytes, palette_768)
    """
    buf = bytearray()
    buf.extend(b"GIF89a")
    # Global 256-color table (2^(7+1))
    buf.extend(struct.pack("<HHBBB", width, height, 0xF7, 0, 0))
    gpal = frames[0]["palette"]
    assert len(gpal) == 768
    buf.extend(gpal)
    if loop is not None:
        buf.extend(b"\x21\xFF\x0BNETSCAPE2.0\x03\x01")
        buf.extend(struct.pack("<H", loop))
        buf.append(0)
    for f in frames:
        flags = (f["disposal"] & 7) << 2
        tidx = 0
        if f["trans"] is not None:
            flags |= 1
            tidx = f["trans"]
        buf.extend(struct.pack("<BBBBHBB", 0x21, 0xF9, 4, flags, f["delay"], tidx, 0))
        local_pal = f.get("local_palette")
        iflags = 0x87 if local_pal else 0x00
        buf.extend(struct.pack("<BHHHHB", 0x2C, f["left"], f["top"], f["w"], f["h"], iflags))
        if local_pal:
            buf.extend(local_pal)
        buf.extend(lzw_encode_gif(f["pixels"], 8))
    buf.append(0x3B)
    return bytes(buf)


def make_palette(seed: int) -> bytes:
    pal = bytearray(768)
    for c in range(256):
        pal[3 * c + 0] = (c * 13 + seed * 7) % 256
        pal[3 * c + 1] = (c * 29 + seed * 11) % 256
        pal[3 * c + 2] = (c * 53 + seed * 17) % 256
    return bytes(pal)


def make_test_gifs(d: Path):
    pal0 = make_palette(1)
    pal_list = list(pal0)

    # 1. Full-frame 1920x1080 transparent, disposal=1 (20 frames)
    frames = []
    for i in range(20):
        im = Image.new("P", (1920, 1080))
        im.putpalette(pal_list)
        im.paste((i * 11 + 1) % 254 + 1, (0, 0, 1920, 1080))
        im.paste(0, (100 + i * 20, 100 + i * 10, 600 + i * 20, 500 + i * 10))
        im.paste((i * 19 + 5) % 254 + 1, (700, 200, 1500, 820))
        frames.append(im)
    for disposal in (1, 2, 3):
        frames[0].save(d / f"full_1080p_d{disposal}.gif", save_all=True, append_images=frames[1:],
                       duration=40, loop=0, disposal=disposal, transparency=0, optimize=False)

    # 4. Full-frame 1920x1080 opaque (no transparency, 20 frames)
    frames[0].save(d / "full_1080p_opaque.gif", save_all=True, append_images=frames[1:],
                   duration=40, loop=0, disposal=1, optimize=False)

    del frames

    # 5. Sparse transparent 1920x1080 (~90% transparent per frame, 20 frames)
    sframes = []
    bg = Image.new("P", (1920, 1080))
    bg.putpalette(pal_list)
    bg.paste(42, (0, 0, 1920, 1080))
    sframes.append(bg)
    for i in range(1, 20):
        im = Image.new("P", (1920, 1080), 0)
        im.putpalette(pal_list)
        x = (i * 73) % 1500
        y = (i * 41) % 800
        im.paste((i * 13) % 250 + 2, (x, y, x + 360, y + 240))
        sframes.append(im)
    sframes[0].save(d / "sparse_trans_1080p.gif", save_all=True, append_images=sframes[1:],
                    duration=40, loop=0, disposal=1, transparency=0, optimize=False)

    del sframes

    # 6. Delta-patch 1920x1080 (30 frames: full base + 200x120 local patches, mixed disposal)
    dframes = []
    base = Image.new("P", (1920, 1080))
    base.putpalette(pal_list)
    base.paste(10, (0, 0, 1920, 1080))
    for k in range(0, 1920, 64):
        base.paste((k // 64) % 200 + 20, (k, 0, k + 32, 1080))
    dframes.append(base)
    for i in range(1, 30):
        f = base.copy()
        x = (i * 53) % 1600
        y = (i * 31) % 900
        f.paste((i * 7) % 200 + 20, (x, y, x + 200, y + 120))
        dframes.append(f)
    dframes[0].save(d / "delta_1080p.gif", save_all=True, append_images=dframes[1:],
                    duration=40, loop=0, disposal=1, optimize=True)

    del dframes

    # 7. Raw synthetic mixed disposal (0, 1, 2, 3), sub-rects, partial frame 0, local palette,
    #    and delay=0/1 normalization!
    raw_frames = []
    # Frame 0: partial sub-rect with disposal=3 (must trigger frame-0 clear + transparent=true!)
    raw_frames.append({
        "left": 20, "top": 15, "w": 320, "h": 200, "disposal": 3, "delay": 0,
        "trans": 0, "palette": pal0,
        "pixels": bytes(((x + y) % 255) for y in range(200) for x in range(320)),
    })
    disps = [1, 3, 2, 0, 3, 3, 2, 1, 3, 1, 2]
    for idx, disp in enumerate(disps, 1):
        pw, ph = 90 + (idx % 3) * 20, 60 + (idx % 2) * 30
        lx = 640 - pw if idx == 5 else (idx * 47) % (640 - pw)
        ty = 480 - ph if idx == 5 else (idx * 37) % (480 - ph)
        tidx = None if idx % 4 == 0 else (255 if idx % 3 == 0 else 0)
        lpal = make_palette(idx + 5) if idx % 3 == 0 else None
        px = bytes((tidx if (tidx is not None and (x + y) % 5 == 0) else ((x * 3 + y * 5 + idx * 17) % 250 + 1))
                   for y in range(ph) for x in range(pw))
        raw_frames.append({
            "left": lx, "top": ty, "w": pw, "h": ph, "disposal": disp,
            "delay": 1 if idx == 1 else (idx + 2),
            "trans": tidx, "palette": pal0, "local_palette": lpal, "pixels": px,
        })
    (d / "delta_mixed.gif").write_bytes(build_raw_gif(640, 480, raw_frames, loop=0))

    # 8. Interlaced small-palette GIF (4 colors)
    i1 = Image.new("P", (120, 80))
    i1.putpalette([255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 0])
    i1.paste(1, (0, 0, 60, 80))
    i2 = Image.new("P", (120, 80))
    i2.putpalette([10, 20, 30, 200, 100, 50, 50, 200, 100, 100, 50, 200])
    i2.paste(2, (20, 10, 100, 70))
    i1.save(d / "interlaced_4c.gif", save_all=True, append_images=[i2], duration=50,
            loop=0, disposal=2, transparency=3, interlace=True, optimize=False)

    # 9. Still 1-frame GIF
    Image.new("RGB", (64, 64), "white").save(d / "still.gif")

    # 10. Finite loop=1 with disposal=3 on last frame (4 frames x 2 passes = 8 steps)
    ff = []
    for k in range(4):
        im = Image.new("P", (320, 240))
        im.putpalette(pal_list)
        im.paste((k + 1) * 30, (k * 40, k * 20, k * 40 + 160, k * 20 + 120))
        ff.append(im)
    ff[0].save(d / "finite_d3.gif", save_all=True, append_images=ff[1:], duration=40,
               loop=1, disposal=[1, 3, 2, 3], transparency=0, optimize=False)

    # 11. Play-once (no loop ext, 3 frames)
    ff[0].save(d / "once.gif", save_all=True, append_images=ff[1:3], duration=40,
               disposal=1, optimize=False)

    # 12. Corrupt tail GIF: take a 4-frame GIF and truncate the last frame's image data
    full_bytes = (d / "finite_d3.gif").read_bytes()
    # Keep ~85% so frames 0..2 decode cleanly and frame 3 fails
    (d / "corrupt_tail.gif").write_bytes(full_bytes[:int(len(full_bytes) * 0.85)])



def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="skip timing runs")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="picarina-gif-perf-") as tmp_str:
        tmp = Path(tmp_str)
        make_test_gifs(tmp)

        base_hdr = tmp / "base_viewer_gif.h"
        extract_base("native/viewer_gif.h", base_hdr)
        cur_hdr = ROOT / "native" / "viewer_gif.h"

        base_exe = tmp / "gif_base.exe"
        new_exe = tmp / "gif_new.exe"
        compile_variant(base_exe, base_hdr, ["-DBASE_MODE"])
        fallback = tmp / "gif_bgra.exe"
        compile_variant(fallback, cur_hdr, ["-DFORCE_BGRA"])
        compile_variant(new_exe, cur_hdr)
        print("Compiled f92c0e0, current and forced BGRA variants.")

        # 1. Bit-exact pixel verification across all scenarios & mid-flight rotations
        verify_cases = [
            ("full_1080p_d1.gif", 2, 0),
            ("full_1080p_d2.gif", 2, 0),
            ("full_1080p_d3.gif", 2, 0),
            ("full_1080p_opaque.gif", 2, 0),
            ("sparse_trans_1080p.gif", 2, 0),
            ("delta_1080p.gif", 2, 0),
            ("delta_mixed.gif", 3, 0),
            ("delta_mixed.gif", 3, 2),       # rotate + pause/resume every 2 frames (incl. on disposal=3!)
            ("full_1080p_d3.gif", 2, 3),     # rotate large disposal=3 mid-playback!
            ("interlaced_4c.gif", 3, 1),
        ]
        print("\n=== PIXEL & STATE EQUIVALENCE (BASE vs NEW) ===")
        for fname, loops, rot_every in verify_cases:
            t_base = tmp / f"trace_base_{fname}_{rot_every}.txt"
            t_new = tmp / f"trace_new_{fname}_{rot_every}.txt"
            out_h = run_cmd([str(base_exe), "verify", str(tmp / fname), str(loops), str(rot_every), str(t_base)])
            out_n = run_cmd([str(new_exe), "verify", str(tmp / fname), str(loops), str(rot_every), str(t_new)])
            if t_base.read_bytes() != t_new.read_bytes():
                raise AssertionError(f"PIXEL/STATE TRACE MISMATCH for {fname} rot={rot_every}!\nBASE: {out_h}\nNEW:  {out_n}")
            if fname == "delta_mixed.gif":
                run_cmd([str(fallback), "verify", str(tmp / fname), str(loops), str(rot_every), str(t_new)])
                if t_base.read_bytes() != t_new.read_bytes():
                    raise AssertionError("BGRA fallback mismatch")
            kh, kn = parse_kv(out_h), parse_kv(out_n)
            print(f"  OK {fname:22s} rot={rot_every}: hash={kn['hash']} "
                  f"allocs {kh['allocs']}->{kn['allocs']}  "
                  f"peak_extra {int(kh['peak_extra'])//1024}KB->{int(kn['peak_extra'])//1024}KB  "
                  f"paused_extra {int(kh['paused_extra'])//1024}KB->{int(kn['paused_extra'])//1024}KB")

        # 2. Edge cases (both BASE and NEW; recreate deleteme.gif between runs)
        print("\n=== EDGE CASES & GDI DIRTY-RECT EQUIVALENCE ===")
        del_backup = (tmp / "finite_d3.gif").read_bytes()
        (tmp / "deleteme.gif").write_bytes(del_backup)
        eh = run_cmd([str(base_exe), "edges", str(tmp)])
        (tmp / "deleteme.gif").write_bytes(del_backup)
        en = run_cmd([str(new_exe), "edges", str(tmp)])
        kh, kn = parse_kv(eh), parse_kv(en)
        assert kh["replay_h0"] == kn["replay_h0"], f"replay hash mismatch: {eh} vs {en}"
        assert kh["del_h"] == kn["del_h"], f"deleted-file hash mismatch: {eh} vs {en}"
        print(f"  BASE: {eh}")
        print(f"  NEW:  {en}")

        if args.check:
            return

        # 3. Performance & Memory Benchmark (alternating BASE/NEW for fair timing)
        bench_cases = [
            ("full_1080p_d1.gif", 4, 0, 0),
            ("full_1080p_d2.gif", 4, 0, 0),
            ("full_1080p_d3.gif", 4, 0, 0),
            ("full_1080p_opaque.gif", 4, 0, 0),
            ("sparse_trans_1080p.gif", 4, 0, 0),
            ("full_1080p_d1.gif", 4, 1, 0),     # rotated 90 deg
            ("delta_1080p.gif", 6, 0, 0),       # decode+compose only
            ("delta_1080p.gif", 6, 0, 1),       # decode+compose + scale_preview paint!
            ("delta_mixed.gif", 10, 0, 1),      # mixed disposal + paint!
        ]
        print("\n=== BENCHMARK (best of 3 alternating runs, BASE vs NEW) ===")
        for fname, loops, turns, paint in bench_cases:
            h_runs, n_runs = [], []
            for r in range(3):
                order = [(base_exe, h_runs), (new_exe, n_runs)]
                if r % 2:
                    order.reverse()
                for exe, bucket in order:
                    out = run_cmd([str(exe), "bench", str(tmp / fname), str(loops), str(turns), str(paint)])
                    bucket.append(parse_kv(out))
            bh = min(h_runs, key=lambda x: float(x["decode_ms"]) + float(x["paint_ms"]))
            bn = min(n_runs, key=lambda x: float(x["decode_ms"]) + float(x["paint_ms"]))
            assert bh["hash"] == bn["hash"], f"bench hash mismatch on {fname}!"
            hd, nd = float(bh["decode_ms"]), float(bn["decode_ms"])
            hp, np_ = float(bh["paint_ms"]), float(bn["paint_ms"])
            ht, nt = hd + hp, nd + np_
            tag = f"{fname} (t={turns},p={paint})"
            print(f"  {tag:36s}: decode {hd:6.1f}->{nd:6.1f}ms ({hd/nd:4.2f}x) | "
                  f"paint {hp:5.1f}->{np_:5.1f}ms | total {ht:6.1f}->{nt:6.1f}ms ({ht/nt:4.2f}x) | "
                  f"allocs {bh['play_allocs']}->{bn['play_allocs']} | "
                  f"peak {bh['peak_extra_kb']}->{bn['peak_extra_kb']}KB | "
                  f"paused {bh['paused_extra_kb']}->{bn['paused_extra_kb']}KB")


if __name__ == "__main__":
    main()
