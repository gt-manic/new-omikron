#!/usr/bin/env python3
"""Generates tests/data/animated_color_golden.tsv by running `Runtime.exe` machine code (`x86emu.py`) on synthetic vertices.

Runs `InitializeColorTables` 0x494240 (saturation table), `SetupCameraProjection` 0x4943d0 (the 64 bytes
0x6A2BA0..0x6A2BDF that red reaches below the table), then `ApplyAnimatedVertexColor` 0x494180 (animated colors of a lit node
with flag 0x08000000). No game data goes into the file.

Usage:
    python3 tools/gen_animated_color_golden.py --runtime <Runtime.exe>
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from gen_projection_golden import CAM, CAMERA_PTR, SCENE, Lcg, f32, make_machine, wf  # noqa: E402

OBJECT = 0x7E400000  # node object: flags at +0, vertex count at +0x40
NODE = 0x7E410000    # node: [0] object, [4] source vertices, [7] projected vertices
DEST = 0x7E500000    # projected vertices, 0x30 bytes each
ANGLE = 0x907310     # wave angle (`SetEnvironmentMapAngle`)


def run_case(pe, c):
    m = make_machine(pe)
    m.run(0x494240, [])  # InitializeColorTables
    m.write(CAMERA_PTR, CAM, 4)
    for k in range(3):
        wf(m, CAM + 0x14 + 4 * k, c["pos"][k])
        wf(m, CAM + 0x20 + 4 * k, c["target"][k])
    wf(m, CAM + 0x2C, c["roll"])
    wf(m, CAM + 0x30, c["fov"])
    m.write(SCENE + 0x19C, c["w"], 2)
    m.write(SCENE + 0x19E, c["h"], 2)
    wf(m, SCENE + 0x144, c["near"])
    wf(m, SCENE + 0x148, c["far"] * 0.25)
    wf(m, SCENE + 0x14C, c["far"] * 0.95)
    wf(m, SCENE + 0x154, c["far"])
    m.run(0x4943D0, [SCENE])  # SetupCameraProjection
    n = len(c["colors"])
    m.write(OBJECT, 0x08000000 | c["extraFlags"], 4)
    m.write(OBJECT + 0x40, n, 4)
    m.write(NODE, OBJECT, 4)
    m.write(NODE + 0x10, c["source"], 4)
    m.write(NODE + 0x1C, DEST, 4)
    for k, color in enumerate(c["colors"]):
        m.write(c["source"] + 0x20 * k + 0x1C, color, 4)
        m.write(DEST + 0x30 * k + 0x2C, c["lit"][k], 4)
    wf(m, ANGLE, c["angle"])
    m.run(0x494180, [0, NODE])
    return [m.read(DEST + 0x30 * k + 0x2C, 4) for k in range(n)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "animated_color_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(args.runtime)
    rng = Lcg(20261022)
    rows = []
    for i in range(120):
        pos = [f32(rng.uniform(-9000, 9000)), f32(rng.uniform(-1500, 500)), f32(rng.uniform(-9000, 9000))]
        target = [f32(pos[0] + rng.uniform(-800, 800)), f32(pos[1] + rng.uniform(-300, 300)), f32(pos[2] + rng.uniform(-800, 800))]
        n = 1 + int(rng.next() * 40)
        colors, lit = [], []
        for _ in range(n):
            low = rng.next() < 0.4  # low reds: below the table when the wave is very negative
            r = int(rng.uniform(0, 70)) if low else int(rng.uniform(0, 256))
            colors.append((int(rng.uniform(0, 256)) << 24) | (r << 16) | (int(rng.uniform(0, 256)) << 8) | int(rng.uniform(0, 256)))
            lit.append(int(rng.uniform(0, 2 ** 32)) & 0xFFFFFFFF)
        c = dict(pos=pos, target=target, roll=f32(rng.uniform(-30, 30)) if i % 3 else 0.0, fov=f32(rng.uniform(20, 120)) if i % 5 else 80.0,
                 w=[1280, 640, 400, 1024, 320][i % 5], h=[720, 480, 300, 768, 240][i % 5], near=2.0 if i % 4 else f32(rng.uniform(1, 20)), far=f32(rng.uniform(500, 12000)),
                 source=0x7E600000 + 0x10 * int(rng.uniform(0, 4096)), angle=f32(rng.uniform(0, 256)) if i % 7 else f32(int(rng.uniform(0, 128)) * 2.0),
                 colors=colors, lit=lit, extraFlags=0x10 if i % 9 == 0 else 0)
        out = run_case(pe, c)
        rows.append("\t".join(["color", str(i), repr(c["fov"]), ",".join(repr(v) for v in c["pos"]), ",".join(repr(v) for v in c["target"]), repr(c["roll"]), str(c["w"]), str(c["h"]),
                               repr(c["near"]), repr(c["far"]), str((c["source"] >> 4) & 0xFF), repr(c["angle"]), ",".join(f"{v:08x}" for v in colors), ",".join(f"{v:08x}" for v in lit),
                               ",".join(f"{v:08x}" for v in out)]))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# color\tcase\tfov\tpos\ttarget\troll\twidth\theight\tnear\tfar\tphase ((vertex address >> 4) & 0xFF)\tangle\tsource colors\tlit colors (before)\tcolors (after)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
