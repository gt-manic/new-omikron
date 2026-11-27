#!/usr/bin/env python3
"""Generates tests/data/projection_golden.tsv by RUNNING the machine code of `Runtime.exe` under `x86emu.py` (x87 subset):
`SetupCameraProjection` (0x4943d0, with `BuildDirectionMatrix` (0x442400) and `BuildEulerMatrixXYZ` (0x441ff0)) and
`CalculateBillboardQuad` (0x48d0d0: frustum planes, `ComputePlaneFromPoints` (0x442fb0), `RotateVectorByMatrix` (0x442df0)).
No game data in the output: cases are synthetic (cameras, viewports and distances from a fixed LCG), outputs are the original's.

Usage:
    python3 tools/gen_projection_golden.py --runtime <Runtime.exe>
"""

import argparse
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402

CAMERA_PTR = 0x90730C      # g_pActiveCameraView
CAM = 0x7E100000
SCENE = 0x7E200000
FTOL = 0x4115A0
ACOS = 0x4BBC1E


def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def bits(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


class Lcg:
    def __init__(self, seed):
        self.s = seed & 0xFFFFFFFF

    def next(self):
        self.s = (self.s * 1103515245 + 12345) & 0xFFFFFFFF
        return (self.s >> 8) / float(1 << 24)

    def uniform(self, a, b):
        return a + (b - a) * self.next()


def make_machine(pe):
    m = Machine(pe)

    def ret(mc):
        mc.eip = mc.pop()

    def ftol(mc):
        v = mc.st.pop()
        mc.reg["eax"] = int(v) & 0xFFFFFFFF if not (math.isnan(v) or math.isinf(v)) else 0x80000000
        ret(mc)

    def acos(mc):
        v = mc.st[-1]
        mc.st[-1] = math.acos(v) if abs(v) <= 1 else math.nan
        ret(mc)

    m.hooks[FTOL] = ftol
    m.hooks[ACOS] = acos
    return m


def wf(m, addr, v):
    m.write(addr, bits(v), 4)


def rf(m, addr):
    return struct.unpack("<f", m.read(addr, 4).to_bytes(4, "little"))[0]


def ri(m, addr):
    v = m.read(addr, 4)
    return v - (1 << 32) if v >> 31 else v


def setup_case(pe, c):
    m = make_machine(pe)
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
    m.run(0x4943D0, [SCENE])
    return m


def view_case(pe, c):
    m = setup_case(pe, c)
    out = [rf(m, SCENE + 0xE4), rf(m, SCENE + 0xE8)]
    out += [rf(m, SCENE + 0x11C + 4 * k) for k in range(9)]
    out += [rf(m, SCENE + 0xEC), rf(m, SCENE + 0xF0), rf(m, SCENE + 0xF4)]
    ints = [ri(m, a) for a in (0x6A2BC4, 0x6A2BB4, 0x6A2BC0, 0x6A2B98)]
    floats = [rf(m, a) for a in (0x6A2B90, 0x6A2B94, 0x6A2BC8, 0x6A2BCC, 0x6A2BB8)]
    return out, ints, floats, m


PLANES = [(0x660B0C, 0x660AFC, 0x660AE8, 0x660AD8), (0x660B14, 0x660B00, 0x660AF0, 0x660AE4), (0x660B04, 0x660AF4, 0x660AE0, 0x660AD4), (0x660B18, 0x660B08, 0x660AF8, 0x660AEC)]


def plane_case(pe, c):
    """Frustum planes of a scene: `CalculateBillboardQuad(scene)` after `SetupCameraProjection`."""
    m = setup_case(pe, c)
    wf(m, 0x6A2B9C, c["far"])  # g_flProjectionScale, already set by SetupCameraProjection
    m.run(0x48D0D0, [SCENE])
    return [[rf(m, a) for a in p] for p in PLANES]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "projection_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(args.runtime)
    rng = Lcg(20261014)
    rows = []
    for i in range(160):
        pos = [f32(rng.uniform(-9000, 9000)), f32(rng.uniform(-1500, 500)), f32(rng.uniform(-9000, 9000))]
        # target: a point 100..3000 units away in any direction (sometimes near vertical or axis-aligned: degenerate cases)
        mode = i % 8
        d = [rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-1, 1)]
        if mode == 1:
            d = [0.0, d[1], 0.0]
        if mode == 2:
            d = [d[0], d[1] * 1e-3, 0.0]
        if mode == 3:
            d = [0.0, d[1] * 1e-3, d[2]]
        n = math.sqrt(sum(x * x for x in d)) or 1.0
        dist = rng.uniform(100, 3000)
        target = [f32(pos[k] + d[k] / n * dist) for k in range(3)]
        c = dict(pos=pos, target=target, roll=f32(rng.uniform(-30, 30)) if i % 3 else 0.0, fov=f32(rng.uniform(20, 120)) if i % 5 else 80.0,
                 w=[1280, 640, 400, 1024, 320][i % 5], h=[720, 480, 300, 768, 240][i % 5], near=2.0 if i % 4 else f32(rng.uniform(1, 20)), far=f32(rng.uniform(500, 12000)))
        out, ints, floats, _ = view_case(pe, c)
        planes = plane_case(pe, c)
        rows.append("\t".join(["view", str(i), repr(c["fov"]), *[repr(v) for v in c["pos"]], *[repr(v) for v in c["target"]], repr(c["roll"]), str(c["w"]), str(c["h"]), repr(c["near"]), repr(c["far"]),
                               ",".join(repr(v) for v in out), ",".join(str(v) for v in ints), ",".join(repr(v) for v in floats), ",".join(repr(v) for p in planes for v in p)]))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# view\tid\tfov\tpos x,y,z\ttarget x,y,z\troll\twidth\theight\tnear\tfar\tscaleX,scaleY,view[9],translation[3]\tintegers (near/4, 0.95 far, far, near)x16384\tfloats (half width, half height, near/scaleX, near/scaleY, 1/near)\tfrustum planes [4][4] (a,b,c,d)\n")
        f.write("\n".join(rows) + "\n")
    print(f"Wrote {len(rows)} cases to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
