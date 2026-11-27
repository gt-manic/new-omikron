#!/usr/bin/env python3
"""Generates tests/data/screen_fade_golden.tsv by running the `Runtime.exe` machine code of the screen fades:
`StartScreenColorFadeOverlay` (0x451dc0), `SetScreenFadeMode` (0x41e1b0) (hence `BeginScreenFadeOutEffect` (0x451e10) and
`BeginScreenFadeInEffect` (0x451e30)), `ResetScreenFadeStates` (0x451da0) and `RenderScreenFadeOverlays` (0x451e60).

Hooks: `Queue2DQuadCommand` (0x4285e0) records the quad (12 words), mode and priority; `GetD3DSubtractiveBlendSupported`
(0x464750) returns the scenario's setting; `__ftol` truncates toward zero. The frame `dt` (`g_flFrameDeltaTime`,
0x4c30d8) and resolution (`g_dwScreenResolution`, 0x90e18c) are written before each frame.

Each scenario is a random sequence of operations: `C:type:color:duration:delay` (a fade or flash), `M:n` (bars: 1
close, 0 open), `Z` (reset), `R:dt` (one drawn frame). For each operation the file gives the result: 0 or 1 for `C`; for
`R` the globals after the frame (type, color, duration, elapsed, delay, bar state, bar elapsed and duration) and the
queued quads. `tests/test_screen_fade.cpp` replays the same sequences.

Usage:
    python3 tools/gen_screen_fade_golden.py --game-dir <install>
"""

import argparse
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
from gen_ui_text_golden import Lcg  # noqa: E402

START_FADE, SET_MODE, RESET, RENDER = 0x451DC0, 0x41E1B0, 0x451DA0, 0x451E60
QUEUE_QUAD, SUBTRACTIVE, FTOL = 0x4285E0, 0x464750, 0x4115A0
TYPE, COLOR, DURATION, ELAPSED, DELAY, MODE, MODE_ELAPSED, MODE_DURATION = 0x536C1C, 0x536BF0, 0x536BF4, 0x536BF8, 0x536BFC, 0x536C18, 0x536C10, 0x536C0C
DT, RESOLUTION = 0x4C30D8, 0x90E18C
RESOLUTIONS = [(640, 480), (1280, 720), (800, 600), (1920, 1080), (320, 200), (1024, 768)]
COLORS = [0, 0xFFFFFF, 0xFF0000, 0x123456, 0x000001, 0xFFFFFE, 0x00FF00, 0x808080]
DURATIONS = [0, 1, 2, 3, 7, 15, 30, 61]
DELAYS = [0, 0, 1, 5]
DTS = [1.0, 1.0, 1.0, 0.5, 1.3, 2.0, 0.0, 0.25, 3.7, 1.0 / 3.0]


def f32(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "screen_fade_golden.tsv"))
    ap.add_argument("--cases", type=int, default=90)
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    m = Machine(pe)
    queued = []
    subtractive = [1]

    def ret(mc):
        mc.eip = mc.pop()

    def queue(mc):
        esp = mc.reg["esp"]
        quad, mode, prio = (mc.read(esp + 4 + 4 * i, 4) for i in range(3))
        words = [mc.read(quad + 4 * i, 4) for i in range(12)]
        ret(mc)
        queued.append((words, mode, prio))
        mc.reg["eax"] = 1

    def get_subtractive(mc):
        ret(mc)
        mc.reg["eax"] = subtractive[0]

    def ftol(mc):
        v = mc.st.pop()
        mc.reg["eax"] = int(v) & 0xFFFFFFFF if not (math.isnan(v) or math.isinf(v)) else 0x80000000
        ret(mc)

    m.hooks[QUEUE_QUAD], m.hooks[SUBTRACTIVE], m.hooks[FTOL] = queue, get_subtractive, ftol

    def state():
        return ",".join("%08x" % m.read(a, 4) for a in (TYPE, COLOR, DURATION, ELAPSED, DELAY, MODE, MODE_ELAPSED, MODE_DURATION))

    def quad_text(entry):
        words, mode, prio = entry
        signed = [Machine.sign(w, 32) for w in words]
        xs = ".".join(str(signed[3 * i + k]) for i in range(4) for k in (0, 1))
        # A flat-shaded quad (no flag 8) only uses the first vertex color.
        colors = ".".join("%08x" % words[3 * i + 2] for i in range(4 if mode & 8 else 1))
        return "%d:%d:%s:%s" % (prio, mode, xs, colors)

    rng = Lcg(15102026)
    rows = []
    for n in range(1, args.cases + 1):
        width, height = RESOLUTIONS[rng.next() % len(RESOLUTIONS)]
        subtractive[0] = 1 if rng.next() % 8 else 0
        for a in (TYPE, COLOR, DURATION, ELAPSED, DELAY, MODE, MODE_ELAPSED, MODE_DURATION):
            m.write(a, 0, 4)
        m.write(RESOLUTION, width | height << 16, 4)
        ops = []
        results = []
        count = 24 + rng.next() % 16
        # The first scenarios are systematic: each color in each type, then the bars alone.
        script = []
        if n <= len(COLORS) * 2:
            script.append(("C", 1 + (n - 1) // len(COLORS), COLORS[(n - 1) % len(COLORS)], DURATIONS[rng.next() % len(DURATIONS)], DELAYS[rng.next() % len(DELAYS)]))
            script += [("R", 1.0)] * 40
        elif n <= len(COLORS) * 2 + 4:
            script.append(("M", 1))
            script += [("R", [1.0, 0.5, 1.3, 2.5][n % 4])] * 70
            script.append(("M", 0))
            script += [("R", [1.0, 0.5, 1.3, 2.5][n % 4])] * 70
        else:
            for _ in range(count):
                roll = rng.next() % 12
                if roll < 3:
                    script.append(("C", 1 + rng.next() % 2, COLORS[rng.next() % len(COLORS)], DURATIONS[rng.next() % len(DURATIONS)], DELAYS[rng.next() % len(DELAYS)]))
                elif roll < 5:
                    script.append(("M", rng.next() % 2))
                elif roll == 5 and rng.next() % 3 == 0:
                    script.append(("Z",))
                else:
                    script += [("R", DTS[rng.next() % len(DTS)])] * (1 + rng.next() % 6)
        for op in script:
            queued.clear()
            if op[0] == "C":
                ops.append("C:%d:%x:%d:%d" % op[1:])
                results.append(str(m.run(START_FADE, [op[1], op[2], op[3], op[4]]) & 0xFF))
            elif op[0] == "M":
                ops.append("M:%d" % op[1])
                m.run(SET_MODE, [op[1]])
                results.append("")
            elif op[0] == "Z":
                ops.append("Z")
                m.run(RESET, [])
                results.append("")
            else:
                ops.append("R:%08x" % f32(op[1]))
                m.write(DT, f32(op[1]), 4)
                m.run(RENDER, [])
                results.append(state() + "|" + ";".join(quad_text(e) for e in queued))
        rows.append("%d\t%d\t%d\t%d\t%s" % (n, width, height, subtractive[0], "\t".join("%s=%s" % (o, r) for o, r in zip(ops, results))))
        print("scenario", n, file=sys.stderr)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as f:
        f.write(("# scenario, width, height, subtractive blend; then op=result: C:type:color:duration:delay (1 if armed), M:n, Z, R:dt (float bits) = state (type, color, duration, elapsed, delay, bars,"
                 " bars elapsed, bars duration, in hex) | priority:mode:x.y x4:vertex colors (only one when flat shaded)\n").encode("utf-8"))
        f.write(("\n".join(rows) + "\n").encode("utf-8"))
    print(f"{len(rows)} rows written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
