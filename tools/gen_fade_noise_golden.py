#!/usr/bin/env python3
"""Generates tests/data/fade_noise_golden.tsv by RUNNING the machine code of `StartScreenFadeNoise` (0x432f20) and
`ApplyScreenFadeNoise` (0x432f40) (the game's other static effect, armed by the shoot log) of `Runtime.exe` in `x86emu.py`.

Around the code: the back surface is a fake DirectDraw object whose `Lock` (vtable +0x64) writes the descriptor
(`lpSurface` @ 0x00907ee4, `lPitch` @ 0x00907ed0) and returns 0, and whose `Unlock` (+0x80) does nothing;
`GetElapsedTime` (0x412100) returns the scenario time; `rand` (0x4bbbee) returns the MSVCRT LCG sequence (scenario seed)
and records its caller. Screen dimensions are the words `0x00907fbc` and `0x0090dfe6`. The surface starts with
pseudo-random pixels and is followed by a 64 KB margin (the original writes past its end when a band overflows).

Each scenario: a screen size, a seed, a start time, then calls (before `StartScreenFadeNoise`, after, through the 2 s,
beyond, then a second start). After each call: the two globals, the count and hash of `rand()` callers (in order) and
the surface hash. `tests/test_fade_noise.cpp` replays the scenarios.

Usage:
    python3 tools/gen_fade_noise_golden.py --game-dir <installation>
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
from gen_ui_text_golden import fnv1a  # noqa: E402

START, APPLY, GET_ELAPSED, RAND = 0x432F20, 0x432F40, 0x412100, 0x4BBBEE
G_SURFACE, DESC_PITCH, DESC_SURFACE = 0x52B940, 0x907ED0, 0x907EE4
ACTIVE, START_TIME = 0x52B930, 0x52B934
DIM_A, DIM_B = 0x907FBC, 0x90DFE6  # screen width and height (only their product matters)
FAKE_SURFACE, FAKE_VTABLE, LOCK, UNLOCK = 0x7E100000, 0x7E100100, 0x7E100200, 0x7E100300
BUFFER = 0x7E400000
SIZES = [(160, 120), (64, 48), (101, 37), (33, 90), (200, 20), (8, 8), (160, 120), (320, 40)]
# Call times (ms after start): the effect grows from 6 to 21 for `n`; 2000 is still inside the window, 2001 turns it off.
OFFSETS = [0, 7, 33, 100, 250, 640, 1000, 1337, 1700, 1999, 2000, 2001, 2500]


def sx(v):
    return Machine.sign(v, 32)


class Msvcrt:
    def __init__(self, seed):
        self.s = seed & 0xFFFFFFFF

    def next(self):
        self.s = (self.s * 214013 + 2531011) & 0xFFFFFFFF
        return (self.s >> 16) & 0x7FFF


def initial_surface(seed, count):
    """Initial pixels: the seed sequence as 16-bit values (same as in the test)."""
    s = seed & 0xFFFFFFFF
    out = []
    for _ in range(count):
        s = (s * 1664525 + 1013904223) & 0xFFFFFFFF
        out.append((s >> 16) & 0xFFFF)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "fade_noise_golden.tsv"))
    ap.add_argument("--cases", type=int, default=24)
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    m = Machine(pe)
    rng = [Msvcrt(1)]
    clock = [0]
    callers = []
    geometry = [0, 0]

    def ret(mc):
        mc.eip = mc.pop()

    def rand(mc):
        callers.append(mc.read(mc.reg["esp"], 4))
        ret(mc)
        mc.reg["eax"] = rng[0].next()

    def get_elapsed(mc):
        ret(mc)
        mc.reg["eax"] = clock[0] & 0xFFFFFFFF

    def lock(mc):
        ret(mc)
        mc.reg["esp"] += 20  # stdcall: five arguments
        mc.write(DESC_SURFACE, BUFFER, 4)
        mc.write(DESC_PITCH, geometry[0] * 2, 2)
        mc.reg["eax"] = 0

    def unlock(mc):
        ret(mc)
        mc.reg["esp"] += 8
        mc.reg["eax"] = 0

    m.hooks[RAND], m.hooks[GET_ELAPSED], m.hooks[LOCK], m.hooks[UNLOCK] = rand, get_elapsed, lock, unlock
    m.write(G_SURFACE, FAKE_SURFACE, 4)
    m.write(FAKE_SURFACE, FAKE_VTABLE, 4)
    m.write(FAKE_VTABLE + 0x64, LOCK, 4)
    m.write(FAKE_VTABLE + 0x80, UNLOCK, 4)

    rows = []

    def snapshot(label, w, h):
        data = bytes(m.rd8(BUFFER + i) for i in range(w * h * 2))
        tail = struct.pack("<%dI" % len(callers), *callers)
        rows.append("F\t%s\t%d,%d\t%d\t%016x\t%016x" % (label, m.read(ACTIVE, 4), sx(m.read(START_TIME, 4)), len(callers), fnv1a(tail), fnv1a(data)))

    for n in range(1, args.cases + 1):
        w, h = SIZES[(n - 1) % len(SIZES)]
        geometry[0], geometry[1] = w, h
        seed = 5000 + n * 37
        rng[0] = Msvcrt(seed)
        # Start times: mostly near zero; two scenarios near the 32-bit sign limit (the original compares signed).
        t0 = [1000, 123456, 0, 0x7FFFFC00, 0xFFFFF000, 777][(n - 1) % 6]
        surface = initial_surface(n, w * h)
        for i in range(0, w * h + 32768):
            m.write(BUFFER + 2 * i, surface[i] if i < w * h else 0xA5A5, 2)
        m.write(ACTIVE, 0, 4)
        m.write(START_TIME, 0, 4)
        m.write(DIM_A, w, 2)
        m.write(DIM_B, h, 2)
        rows.append("S\t%d\t%d\t%d\t%d\t%d" % (n, seed, w, h, t0))

        def call(label, t):
            clock[0] = t
            callers.clear()
            m.run(APPLY, [], max_steps=200_000_000)
            snapshot(label, w, h)

        call("avant\t%d" % t0, t0)  # not armed: nothing
        clock[0] = t0
        callers.clear()
        m.run(START, [], max_steps=1_000_000)
        snapshot("départ\t%d" % t0, w, h)
        for off in OFFSETS:
            call("appel\t%d" % ((t0 + off) & 0xFFFFFFFF), (t0 + off) & 0xFFFFFFFF)
        # A second start after turning off, and two frames in a row at the same time.
        t1 = (t0 + 5000) & 0xFFFFFFFF
        clock[0] = t1
        callers.clear()
        m.run(START, [], max_steps=1_000_000)
        snapshot("départ\t%d" % t1, w, h)
        call("appel\t%d" % t1, t1)
        call("appel\t%d" % t1, t1)
        print("scenario", n, file=sys.stderr)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as f:
        f.write(("# S: scenario, MSVCRT rand() seed, screen width, height, start time (initial pixels: seed n sequence); F: step, time, state (armed, start time),"
                 " rand() call count, fnv1a64(callers), fnv1a64(16-bit surface)\n").encode("utf-8"))
        f.write(("\n".join(rows) + "\n").encode("utf-8"))
    print(f"{len(rows)} lines written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
