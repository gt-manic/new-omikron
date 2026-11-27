#!/usr/bin/env python3
"""Generates tests/data/cloud_golden.tsv by running the machine code of `LoadCloudBitmap` 0x4b2220 and `RenderCloudOverlay` 0x4b1b00 on `IMAGES\\CLOUD.BMP` over several frames.

`LoadCloudBitmap` builds the cloud palette and flips the bitmap; `RenderCloudOverlay` runs `UpdateCloudWaveOffsets` 0x4b1f40,
both passes and `QueueCloudOverlayCommand` 0x428780.

Hooks: the C library file functions (`OpenGameFile`, `fseek`, `ftell`, `fread`, `calloc`, `fclose`) read the game file; the
three `ConvertRgbToSurfaceColor` 0x440af0 tables are set for 5-6-5; the cloud surface is a fake DirectDraw object whose `Lock`
(vtable +0x64) returns a 640 x 480 16-bit buffer with a wider pitch and whose `Unlock` (+0x80) does nothing. The output keeps
FNV-1a 64 hashes of the flipped bitmap, palette, offset tables, texture and surface per frame, plus the light center.
`tests/test_cloud_overlay.cpp` replays the same frames on the engine.

Usage:
    python3 tools/gen_cloud_golden.py --game-dir <installation>
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
from gen_ui_text_golden import fnv1a  # noqa: E402

LOAD_CLOUD, RENDER_CLOUD = 0x4B2220, 0x4B1B00
OPEN_GAME_FILE, FSEEK, FTELL, FREAD, CALLOC, FCLOSE, QUEUE_CLOUD = 0x4128F0, 0x411614, 0x4BBBB8, 0x41161A, 0x4BBBCA, 0x41162C, 0x428780
PALETTE, G_BITMAP, G_BUFFER, G_SURFACE, G_DEST, G_STRIDE, G_LIGHT_X, G_LIGHT_Y = 0x692740, 0x69A744, 0x69A740, 0x68A734, 0x68A674, 0x68A660, 0x68A738, 0x68A73C
COLUMNS, ROWS = 0x6A0640, 0x6A1040
STATE = [0x4E5B80, 0x4E5B88, 0x69A750, 0x4E5B90, 0x4E5B98, 0x4E5BA0]
R_TABLE, G_TABLE, B_TABLE = 0x907540, 0x907340, 0x907740
FAKE_SURFACE, FAKE_VTABLE, LOCK, UNLOCK = 0x7E100000, 0x7E100100, 0x7E100200, 0x7E100300
DEST, BUFFER, HEAP = 0x7E400000, 0x7E800000, 0x7EA00000


def sx(v):
    return Machine.sign(v, 32)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "cloud_golden.tsv"))
    ap.add_argument("--frames", type=int, default=4)
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    images = os.path.join(args.game_dir, "IMAGES")
    names = {n.lower(): n for n in os.listdir(images)}
    data = open(os.path.join(images, names["cloud.bmp"]), "rb").read()

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    m = Machine(pe)
    pos = [0]
    heap = [HEAP]

    def args_of(mc, n):
        return [mc.read(mc.reg["esp"] + 4 * i, 4) for i in range(n)]

    def ret(mc):
        mc.eip = mc.pop()

    def open_file(mc):
        ret(mc)
        mc.reg["eax"] = 1
        pos[0] = 0

    def fseek(mc):
        ret(mc)
        _, off, whence = args_of(mc, 3)
        pos[0] = (len(data) + sx(off)) if whence == 2 else (pos[0] + sx(off)) if whence == 1 else sx(off)
        mc.reg["eax"] = 0

    def ftell(mc):
        ret(mc)
        mc.reg["eax"] = len(data)

    def fread(mc):
        ret(mc)
        buf, size, count, _ = args_of(mc, 4)
        n = min(size * count, len(data) - pos[0])
        mc.load(buf, data[pos[0]:pos[0] + n])
        pos[0] += n
        mc.reg["eax"] = n // size if size else 0

    def calloc(mc):
        ret(mc)
        count, size = args_of(mc, 2)
        mc.reg["eax"] = heap[0]
        heap[0] += (count * size + 15) & ~15

    def fclose(mc):
        ret(mc)
        mc.reg["eax"] = 0

    m.hooks[OPEN_GAME_FILE], m.hooks[FSEEK], m.hooks[FTELL], m.hooks[FREAD], m.hooks[CALLOC], m.hooks[FCLOSE] = open_file, fseek, ftell, fread, calloc, fclose
    for i in range(256):  # `ConvertRgbToSurfaceColor`: the three 5-6-5 tables
        m.write(R_TABLE + 2 * i, (i >> 3) << 11, 2)
        m.write(G_TABLE + 2 * i, (i >> 2) << 5, 2)
        m.write(B_TABLE + 2 * i, i >> 3, 2)
    bitmap = m.run(LOAD_CLOUD, [0x4E5C38, PALETTE], max_steps=200_000_000)
    pixels = bytes(m.rd8(bitmap + i) for i in range(256 * 256))
    palette = bytes(m.rd8(PALETTE + i) for i in range(128))
    rows = [struct.pack("<2s", b"L ") + b"%016x\t%016x" % (fnv1a(pixels), fnv1a(palette))]

    stride = 1280 + 64  # surface pitch wider than the row
    m.write(G_BITMAP, bitmap, 4)
    m.write(G_BUFFER, BUFFER, 4)
    m.write(G_SURFACE, FAKE_SURFACE, 4)
    m.write(FAKE_SURFACE, FAKE_VTABLE, 4)
    m.write(FAKE_VTABLE + 0x64, LOCK, 4)
    m.write(FAKE_VTABLE + 0x80, UNLOCK, 4)
    queued = []

    def lock(mc):
        ret(mc)
        mc.reg["esp"] += 20  # stdcall: five arguments
        mc.write(G_DEST, DEST, 4)
        mc.write(G_STRIDE, stride, 4)
        mc.reg["eax"] = 0

    def unlock(mc):
        ret(mc)
        mc.reg["esp"] += 8
        mc.reg["eax"] = 0

    def queue(mc):
        ret(mc)
        queued.append(sx(mc.read(mc.reg["esp"], 4)))
        mc.reg["eax"] = 1

    def ftol(mc):
        import math
        v = mc.st.pop()
        mc.reg["eax"] = int(v) & 0xFFFFFFFF if not (math.isnan(v) or math.isinf(v)) else 0x80000000
        ret(mc)

    m.hooks[0x4115A0] = ftol  # `__ftol`: truncation toward zero
    m.hooks[LOCK], m.hooks[UNLOCK], m.hooks[QUEUE_CLOUD] = lock, unlock, queue
    for frame in range(args.frames):
        m.run(RENDER_CLOUD, [], max_steps=200_000_000)
        surface = bytearray()
        for y in range(480):
            surface += bytes(m.rd8(DEST + y * stride + i) for i in range(1280))
        texture = bytes(m.rd8(BUFFER + i) for i in range(0x20000))
        tables = bytes(m.rd8(COLUMNS + i * 4) for i in range(640)) + bytes(m.rd8(ROWS + i * 4) for i in range(480))
        state = b"".join(struct.pack("<d", struct.unpack("<d", bytes(m.rd8(a + i) for i in range(8)))[0]) for a in STATE for i in [0])
        rows.append(("F%d" % frame).encode() + b"\t%016x\t%016x\t%016x\t%d\t%d\t%d" % (fnv1a(bytes(surface)), fnv1a(texture), fnv1a(tables), sx(m.read(G_LIGHT_X, 4)), sx(m.read(G_LIGHT_Y, 4)), len(queued)))
        print("frame", frame, file=sys.stderr)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as f:
        f.write("# L: fnv1a64(flipped bitmap) fnv1a64(64-color palette); Fn: frame n: fnv1a64(640 x 480 x 16-bit surface) fnv1a64(256 x 256 x 16-bit texture) fnv1a64(column+row tables) center x y; queued commands\n".encode("utf-8"))
        f.write(b"\n".join(rows) + b"\n")
    print(f"{len(rows)} lines written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
