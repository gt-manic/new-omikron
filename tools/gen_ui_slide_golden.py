#!/usr/bin/env python3
"""Generates tests/data/ui_slide_golden.tsv by running the machine code of the animated page slide of `Runtime.exe`.

Covers `StartDirectionalSlide` 0x478bc0 (with `StartObjectMoveTween` 0x478ae0, `GetRenderFlagBits` / `SetRenderFlagBits`) and
`RenderUiElementSubtree` 0x475a50 (page interpolation, with `__ftol`), on real UI classes (0x4dd438 and 0x4cf420) and a
synthetic instance. The draw functions called by `RenderUiElementSubtree` (`DrawUiNumber`, `SetUiViewport`,
`DrawUiChildElements`) are inert hooks: only the page position and flag words matter.

Each scenario: the initial page state (position, flags +0x48 / +0x4C, one or two pages), then operations
`S:direction:duration:flags` (a slide) and `R` (a drawn frame), and after each operation the state of both pages (+0x54 to
+0x64, +0x48, +0x4C). `tests/test_ui_objects.cpp` replays the scenarios on the engine.

Usage:
    python3 tools/gen_ui_slide_golden.py --game-dir <installation>
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
from gen_ui_text_golden import Lcg  # noqa: E402

SLIDE, SUBTREE, FTOL = 0x478BC0, 0x475A50, 0x4115A0
INERT = [0x476040, 0x476290, 0x476340]  # DrawUiNumber, SetUiViewport, DrawUiChildElements
INSTANCE = 0x7E100000
CLASSES = [0x4DD438, 0x4CF420]
DURATIONS = [0.0, 5.0, 15.0, 1.5, -1.0, 2.0, 30.0]
DIRECTIONS = [0, 1, 2, 3, 4, 3, 3, 0, 7, -2]
FLAGS = [0x40010000, 0x40010000, 0x40010000, 0x40020000, 0x40010000 | 0x00800000, 0x40010000 | 0x01000000]


def sx(v, bits=16):
    return Machine.sign(v, bits)


def f32(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def state(m, cls):
    return ",".join(str(v) for v in (
        sx(m.read(cls + 0x54, 2)), sx(m.read(cls + 0x56, 2)), sx(m.read(cls + 0x58, 2)), sx(m.read(cls + 0x5A, 2)), sx(m.read(cls + 0x5C, 2)), sx(m.read(cls + 0x5E, 2)),
        "%08x" % m.read(cls + 0x60, 4), "%08x" % m.read(cls + 0x64, 4), "%x" % m.read(cls + 0x48, 4), "%x" % m.read(cls + 0x4C, 4)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "ui_slide_golden.tsv"))
    ap.add_argument("--cases", type=int, default=400)
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    rng = Lcg(15102026)
    rows = []
    for n in range(1, args.cases + 1):
        m = Machine(pe)

        def ret(mc):
            mc.eip = mc.pop()

        for a in INERT:
            m.hooks[a] = ret

        def ftol(mc):
            import math
            v = mc.st.pop()
            mc.reg["eax"] = int(v) & 0xFFFFFFFF if not (math.isnan(v) or math.isinf(v)) else 0x80000000
            ret(mc)

        m.hooks[FTOL] = ftol
        both = rng.next() % 3 == 0
        first, second = CLASSES
        for cls in CLASSES:
            m.write(cls + 0x0C, 0, 4)  # no draw callback
            for k in range(10):
                m.write(cls + 0x20 + 4 * k, 0, 4)  # no element list
            m.write(cls + 0x54, (rng.next() % 700 - 100) & 0xFFFF, 2)
            m.write(cls + 0x56, (rng.next() % 700 - 100) & 0xFFFF, 2)
            m.write(cls + 0x48, [0, 0x20000100][rng.next() % 2], 4)
            m.write(cls + 0x4C, [0, 0x40002000, 0x800000, 0x1000000, 0x1800000][rng.next() % 5], 4)
            m.write(cls + 0x60, 0, 4)
            m.write(cls + 0x64, 0, 4)
        m.write(INSTANCE + 0x1C, first, 4)
        m.write(INSTANCE + 0x20, second if both else 0, 4)
        m.write(INSTANCE + 0x74, 0x08000000 if both else 0, 4)
        ops, states = [], []
        initial = ";".join(state(m, c) for c in CLASSES)
        for _ in range(rng.next() % 5 + 2):
            which = rng.next() % 4
            if which == 0:
                d, dur, fl = DIRECTIONS[rng.next() % len(DIRECTIONS)], DURATIONS[rng.next() % len(DURATIONS)], FLAGS[rng.next() % len(FLAGS)]
                target = CLASSES[rng.next() % 2] if both else first
                ops.append("S:%x:%d:%08x:%08x" % (target, d, f32(dur), fl))
                m.run(SLIDE, [INSTANCE, target, d & 0xFFFFFFFF, f32(dur), fl])
            else:
                for _ in range(rng.next() % 4 + 1):
                    ops.append("R")
                    m.run(SUBTREE, [INSTANCE])
                    states.append(";".join(state(m, c) for c in CLASSES))
                continue
            states.append(";".join(state(m, c) for c in CLASSES))
        rows.append("\t".join([str(n), "1" if both else "0", initial, "|".join(ops), "|".join(states)]))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# id\ttwo pages\tinitial state (x,y,start x,y,delta x,y,duration,progress,+48,+4C; two classes)\toperations\tstate after each operation\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
