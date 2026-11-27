#!/usr/bin/env python3
"""Generates tests/data/screen_noise_golden.tsv by RUNNING the machine code of `RenderScreenNoiseOverlay` (0x432940)
(the UI screen static effect) of `Runtime.exe` in `x86emu.py`.

Around the code: the back surface is a fake DirectDraw object whose `Lock` (vtable +0x64) writes the descriptor
(`lpSurface` @ 0x00907ee4, `lPitch` @ 0x00907ed0) and returns 0, and whose `Unlock` (+0x80) does nothing; the three
`ConvertRgbToSurfaceColor` (0x440af0) tables are those of 5-6-5; `rand` (0x4bbbee) returns the MSVCRT LCG sequence
(scenario seed) and records its caller; `memmove` (0x4115f0) is real (overlapping ranges included). The surface is
160 x 120 16-bit pixels (pitch = width x 2) filled with pseudo-random pixels, so line shifts show.

Each scenario: a rectangle {x, y, width, height} and a seed, then successive calls (globals 0x0052b94c / 0x0052b950 /
0x0052b954 advance between calls). After each call: the three globals, the count and hash of `rand()` callers (in
order) and the surface hash. `tests/test_screen_noise.cpp` replays the scenarios.

Usage:
    python3 tools/gen_screen_noise_golden.py --game-dir <installation>
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
from gen_ui_text_golden import fnv1a  # noqa: E402

NOISE, RAND, MEMMOVE = 0x432940, 0x4BBBEE, 0x4115F0
G_SURFACE, DESC_PITCH, DESC_SURFACE = 0x52B940, 0x907ED0, 0x907EE4
STATE = (0x52B94C, 0x52B950, 0x52B954)
R_TABLE, G_TABLE, B_TABLE = 0x907540, 0x907340, 0x907740
FAKE_SURFACE, FAKE_VTABLE, LOCK, UNLOCK, RECT = 0x7E100000, 0x7E100100, 0x7E100200, 0x7E100300, 0x7E100400
BUFFER = 0x7E400000
WIDTH, HEIGHT = 160, 120


def sx(v):
    return Machine.sign(v, 32)


class Msvcrt:
    def __init__(self, seed):
        self.s = seed & 0xFFFFFFFF

    def next(self):
        self.s = (self.s * 214013 + 2531011) & 0xFFFFFFFF
        return (self.s >> 16) & 0x7FFF


def initial_surface(seed):
    """Initial pixels: the seed sequence as 16-bit values (same as in the test)."""
    s = seed & 0xFFFFFFFF
    out = []
    for _ in range(WIDTH * HEIGHT):
        s = (s * 1664525 + 1013904223) & 0xFFFFFFFF
        out.append((s >> 16) & 0xFFFF)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "screen_noise_golden.tsv"))
    ap.add_argument("--cases", type=int, default=24)
    ap.add_argument("--calls", type=int, default=250)
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    m = Machine(pe)
    rng = [Msvcrt(1)]
    callers = []

    def ret(mc):
        mc.eip = mc.pop()

    def rand(mc):
        callers.append(mc.read(mc.reg["esp"], 4))
        ret(mc)
        mc.reg["eax"] = rng[0].next()

    def memmove(mc):
        esp = mc.reg["esp"]
        dst, src, n = (mc.read(esp + 4 + 4 * i, 4) for i in range(3))
        data = bytes(mc.rd8(src + i) for i in range(n))
        mc.load(dst, data)
        ret(mc)
        mc.reg["eax"] = dst

    def lock(mc):
        ret(mc)
        mc.reg["esp"] += 20  # stdcall: five arguments
        mc.write(DESC_SURFACE, BUFFER, 4)
        mc.write(DESC_PITCH, WIDTH * 2, 2)
        mc.reg["eax"] = 0

    def unlock(mc):
        ret(mc)
        mc.reg["esp"] += 8
        mc.reg["eax"] = 0

    m.hooks[RAND], m.hooks[MEMMOVE], m.hooks[LOCK], m.hooks[UNLOCK] = rand, memmove, lock, unlock
    m.write(G_SURFACE, FAKE_SURFACE, 4)
    m.write(FAKE_SURFACE, FAKE_VTABLE, 4)
    m.write(FAKE_VTABLE + 0x64, LOCK, 4)
    m.write(FAKE_VTABLE + 0x80, UNLOCK, 4)
    for i in range(256):  # `ConvertRgbToSurfaceColor`: the three 5-6-5 tables
        m.write(R_TABLE + 2 * i, (i >> 3) << 11, 2)
        m.write(G_TABLE + 2 * i, (i >> 2) << 5, 2)
        m.write(B_TABLE + 2 * i, i >> 3, 2)

    rects = [(0, 0, WIDTH, HEIGHT), (10, 20, 100, 60), (0, 0, 50, 8), (30, 5, 120, 100), (1, 1, 2, 3), (0, 30, 160, 40), (5, 0, 90, 17), (20, 40, 60, 16), (60, 60, 100, 60), (0, 100, 160, 20)]
    rows = []
    for n in range(1, args.cases + 1):
        rect = rects[(n - 1) % len(rects)] if n <= len(rects) else (None,)
        if rect[0] is None:
            r = Msvcrt(n * 7919)
            x, y = r.next() % WIDTH, r.next() % HEIGHT
            w, h = 1 + r.next() % (WIDTH - x), 1 + r.next() % (HEIGHT - y)
            rect = (x, y, w, h)
        seed = 1000 + n * 31
        rng[0] = Msvcrt(seed)
        surface = initial_surface(n)
        for i, v in enumerate(surface):
            m.write(BUFFER + 2 * i, v, 2)
        for a in STATE:
            m.write(a, 0, 4)
        for i, v in enumerate(rect):
            m.write(RECT + 4 * i, v, 4)
        rows.append("S\t%d\t%d\t%d\t%d\t%d\t%d" % (n, seed, *rect))
        for call in range(args.calls):
            callers.clear()
            m.run(NOISE, [RECT], max_steps=50_000_000)
            data = bytes(m.rd8(BUFFER + i) for i in range(WIDTH * HEIGHT * 2))
            tail = struct.pack("<%dI" % len(callers), *callers)
            rows.append("F\t%d\t%d,%d,%d\t%d\t%016x\t%016x" % (call, *(sx(m.read(a, 4)) for a in STATE), len(callers), fnv1a(tail), fnv1a(data)))
        print("scenario", n, file=sys.stderr)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as f:
        f.write(("# S: scenario, MSVCRT rand() seed, rectangle x y width height (160 x 120 surface, initial pixels: seed n sequence); F: call, state (row, bands, rarity),"
                 " rand() call count, fnv1a64(callers), fnv1a64(16-bit surface)\n").encode("utf-8"))
        f.write(("\n".join(rows) + "\n").encode("utf-8"))
    print(f"{len(rows)} lines written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
