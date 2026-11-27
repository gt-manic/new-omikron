#!/usr/bin/env python3
"""Builds the new-omikron icon for each system (resources/icon/): PNG (Linux, 16 to 1024), .ico (Windows), .icns (macOS, via iconutil).

Source: resources/icon/source.png, an original 1024x1024 drawing with nothing from the game or Quantic Dream (the Omikron logo
cannot be shipped). The source fills the whole square (opaque to the edges): it is shrunk into a rounded square with a
transparent margin, as macOS expects (it does not mask icons itself). The source alpha (noise 245-255) is forced to 255, or the
desktop would show through.
Usage: tools/gen_icon.py (the .icns is only produced on macOS).
"""
import pathlib
import shutil
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw

OUT = pathlib.Path(__file__).resolve().parent.parent / "resources" / "icon"
SOURCE = OUT / "source.png"
SIZE = 1024
MARGIN = 0.06  # transparent margin on each side
RADIUS = 0.2  # corner radius, as a fraction of the size
SS = 4  # mask supersampling (corner antialiasing)


def master():
    src = Image.open(SOURCE).convert("RGBA")
    if src.size != (SIZE, SIZE):
        sys.exit(f"{SOURCE}: {src.size[0]}x{src.size[1]}, expected {SIZE}x{SIZE}")
    src.putalpha(255)

    margin = round(SIZE * MARGIN)
    inner = SIZE - 2 * margin
    img = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    img.paste(src.resize((inner, inner), Image.LANCZOS), (margin, margin))

    s = SIZE * SS
    mask = Image.new("L", (s, s), 0)
    m = margin * SS
    ImageDraw.Draw(mask).rounded_rectangle([m, m, s - m - 1, s - m - 1], radius=round(s * RADIUS), fill=255)
    img.putalpha(mask.resize((SIZE, SIZE), Image.LANCZOS))
    return img


def main():
    img = master()
    img.save(OUT / "new-omikron-1024.png")
    for n in (16, 32, 48, 64, 128, 256, 512):
        img.resize((n, n), Image.LANCZOS).save(OUT / f"new-omikron-{n}.png")
    img.save(OUT / "new-omikron.ico", sizes=[(n, n) for n in (16, 24, 32, 48, 64, 128, 256)])
    if sys.platform == "darwin" and shutil.which("iconutil"):
        with tempfile.TemporaryDirectory() as tmp:
            iconset = pathlib.Path(tmp) / "new-omikron.iconset"
            iconset.mkdir()
            for n in (16, 32, 128, 256, 512):
                img.resize((n, n), Image.LANCZOS).save(iconset / f"icon_{n}x{n}.png")
                img.resize((n * 2, n * 2), Image.LANCZOS).save(iconset / f"icon_{n}x{n}@2x.png")
            subprocess.run(["iconutil", "-c", "icns", str(iconset), "-o", str(OUT / "new-omikron.icns")], check=True)
    print("icons written to", OUT)


if __name__ == "__main__":
    main()
