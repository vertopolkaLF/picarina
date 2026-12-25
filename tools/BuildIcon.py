"""Run with Python, Pillow, resvg-py and MinGW windres to refresh Picarina artwork."""

from io import BytesIO
from pathlib import Path
import subprocess
import xml.etree.ElementTree as ET

from PIL import Image
from resvg_py import svg_to_bytes


ROOT = Path(__file__).resolve().parents[1]
ASSETS = ROOT / "assets"
SIZES = (16, 20, 24, 32, 40, 48, 64, 96, 128, 256)


def render(size):
    svg = ET.parse(ASSETS / "app.svg")
    for group in svg.findall(".//*[@id]"):
        if group.get("id") in (("mosaic", "fragments") if size <= 24 else ("compact",)):
            group.set("display", "none")
        elif group.get("id") == "compact":
            group.attrib.pop("display")
    data = svg_to_bytes(svg_string=ET.tostring(svg.getroot(), encoding="unicode"),
                        width=size * 4, height=size * 4)
    return Image.open(BytesIO(data)).convert("RGBA").resize((size, size), Image.Resampling.LANCZOS)


def write_header(images):
    lines = ["#ifndef PP_ICON_DATA_H", "#define PP_ICON_DATA_H", "", "#include <stdint.h>"]
    for size, order in [(32, "BGRA"), (64, "BGRA"), (64, "RGBA")]:
        # Windows color bitmaps use premultiplied alpha. UI textures use straight RGBA.
        image = images[size]
        if order == "BGRA":
            image = image.convert("RGBa")
        data = image.tobytes("raw", "BGRa" if order == "BGRA" else order)
        lines.append(f"static const uint8_t PP_ICON_{size}_{order}[{len(data)}] = {{")
        for i in range(0, len(data), 16):
            lines.append("    " + ", ".join(f"0x{b:02X}u" for b in data[i:i+16]) + ",")
        lines.extend(["};", ""])
    lines.append("#endif // PP_ICON_DATA_H")
    (ROOT / "native/pp_icon_data.h").write_text("\n".join(lines) + "\n", encoding="ascii", newline="\n")


if __name__ == "__main__":
    # Downsample once with antialiasing, avoiding Windows scaling at common DPI settings.
    tray = Image.open(BytesIO(svg_to_bytes(svg_path=str(ASSETS / "tray.svg"), zoom=4)))
    for size in (16, 20, 24, 28, 32, 40, 48, 64, 80):
        name = "tray.png" if size == 80 else f"tray-{size}.png"
        tray.resize((size, size), Image.Resampling.BICUBIC).save(ASSETS / name)
    images = {size: render(size) for size in SIZES}
    for size in (32, 64, 128):
        images[size].save(ASSETS / f"app-{size}.png")
    images[256].save(ASSETS / "app.ico", sizes=[im.size for im in images.values()],
                     append_images=list(images.values()))
    write_header(images)
    subprocess.run(["windres", "-O", "res", "native/app.rc", "native/app.res"], cwd=ROOT, check=True)
