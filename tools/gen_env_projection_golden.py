#!/usr/bin/env python3
"""Generates tests/data/env_projection_golden.tsv by running the `Runtime.exe` machine code of `ProjectLitVertexList`
(0x4947f0) and `ProjectScaledVertexList` (0x494e80) (lit objects), environment-map branch (`IsEnvironmentMapEnabled` true
and node flag 0x04000000), with and without animated colors (0x08000000). Nodes, matrices, normals (some longer than 1:
`asin` out of domain), colors, scrolling and projection planes are random (fixed LCG); `_CIasin` (0x4bbc2a) and `__ftol`
(0x4115a0) are hooked. No game data in the file.

Usage:
    python3 tools/gen_env_projection_golden.py --runtime <Runtime.exe>
"""

import argparse
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from gen_projection_golden import Lcg, f32, make_machine, wf, rf, ri  # noqa: E402

SCENE, NODE, OBJ, OUT = 0x7E200000, 0x7E100000, 0x7E101000, 0x7E120000
VERT_BASE = 0x7E110000
REMAP_LOW = 0x6A2BE0
ASIN = 0x4BBC2A
ENV_ENABLED = 0x464610


def run_case(pe, c):
    m = make_machine(pe)

    def asin(mc):
        v = mc.st[-1]
        mc.st[-1] = math.asin(v) if abs(v) <= 1 else math.nan
        mc.eip = mc.pop()

    def enabled(mc):
        mc.reg["eax"] = 1
        mc.eip = mc.pop()

    m.hooks[ASIN] = asin
    m.hooks[ENV_ENABLED] = enabled
    m.load(REMAP_LOW, bytes([0] * 256) + bytes(range(256)) + bytes([255] * 256))
    # the `g_acVertexColorWave` table is in the image (0x4DDBB0); engine globals:
    wf(m, 0x907310, c["angle"])
    m.write(0x907314, 0, 4)            # g_dwEngineVertexBufferCount
    m.write(0x907308, 1 << 20, 4)      # g_dwVertexPoolCapacity
    m.write(0x9070E0, OUT, 4)          # g_pVertexPoolBuffer
    wf(m, 0x907304, c["centerU"])
    wf(m, 0x907300, c["centerV"])
    wf(m, 0x6A2BBC, c["nearClip"])
    m.write(0x6A2BC4, c["nearClipZ"] & 0xFFFFFFFF, 4)
    wf(m, 0x6A2BD0, c["scaleX"])
    wf(m, 0x6A2BD4, c["scaleY"])
    wf(m, 0x6A2B90, c["halfW"])
    wf(m, 0x6A2B94, c["halfH"])
    m.write(SCENE + 0x1A0, c["colorMin"], 4)
    m.write(SCENE + 0x1A4, c["colorMax"], 4)
    vert = VERT_BASE + 16 * c["waveBase"]
    m.write(NODE + 0x00, OBJ, 4)
    m.write(NODE + 0x10, vert, 4)
    for k in range(3):
        wf(m, NODE + 0x2C + 4 * k, c["translation"][k])
        wf(m, NODE + 0x80 + 4 * k, c["scale"][k])
    for k in range(9):
        wf(m, NODE + 0x5C + 4 * k, c["matrix"][k])
    m.write(OBJ + 0x00, c["flags"], 4)
    m.write(OBJ + 0x40, len(c["vertices"]), 4)
    for i, (p, n, col) in enumerate(c["vertices"]):
        for k in range(3):
            wf(m, vert + 0x20 * i + 4 * k, p[k])
            wf(m, vert + 0x20 * i + 0x0C + 4 * k, n[k])
        m.write(vert + 0x20 * i + 0x1C, col, 4)
    m.run(0x494E80 if c["lit"] else 0x4947F0, [SCENE, NODE])
    out = []
    for i in range(len(c["vertices"])):
        a = OUT + 0x30 * i
        out.append([rf(m, a), rf(m, a + 4), rf(m, a + 8), rf(m, a + 0xC), ri(m, a + 0x10), rf(m, a + 0x14), rf(m, a + 0x18), rf(m, a + 0x24), rf(m, a + 0x28), m.read(a + 0x2C, 4)])
    return out


def unit(rng, scale=1.0):
    v = [rng.uniform(-1, 1) for _ in range(3)]
    n = math.sqrt(sum(x * x for x in v)) or 1.0
    return [f32(x / n * scale) for x in v]


def rotation(rng):
    ax, ay, az = (rng.uniform(-3.1, 3.1) for _ in range(3))
    sx, cx, sy, cy, sz, cz = math.sin(ax), math.cos(ax), math.sin(ay), math.cos(ay), math.sin(az), math.cos(az)
    return [f32(v) for v in (cy * cz + sy * sx * sz, -cy * sz + sy * sx * cz, sy * cx, cx * sz, cx * cz, -sx, -sy * cz + cy * sx * sz, sy * sz + cy * sx * cz, cy * cx)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "env_projection_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(args.runtime)
    rng = Lcg(14102027)
    rows = []
    for i in range(160):
        nv = 1 + int(rng.next() * 10)
        near = 2.0 if i % 4 else f32(rng.uniform(1, 20))
        c = dict(
            lit=i % 3 == 0, flags=0x04000000 | (0x08000000 if i % 2 else 0) | (0x80000 if i % 7 == 0 else 0),
            angle=f32(rng.uniform(0, 256)), centerU=f32(rng.uniform(0, 1)), centerV=f32(rng.uniform(0, 1)),
            nearClip=near, nearClipZ=int(near * 16384), scaleX=f32(rng.uniform(300, 1400)), scaleY=f32(rng.uniform(300, 1400)), halfW=f32([640, 512, 400, 160][i % 4]), halfH=f32([360, 384, 300, 120][i % 4]),
            colorMin=int(rng.next() * 0x404040), colorMax=0x808080 + int(rng.next() * 0x7F7F7F), waveBase=int(rng.next() * 256),
            translation=[f32(rng.uniform(-800, 800)), f32(rng.uniform(-500, 500)), f32(rng.uniform(-100, 3000))],
            scale=[f32(rng.uniform(0.5, 2.0)) if i % 5 == 0 else 1.0 for _ in range(3)], matrix=rotation(rng),
            vertices=[([f32(rng.uniform(-300, 300)) for _ in range(3)], unit(rng, 1.0 if (i + j) % 11 else 1.04), int(rng.next() * 0xFFFFFF) | (int(rng.next() * 255) << 24)) for j in range(nv)])
        out = run_case(pe, c)
        rows.append("\t".join([str(i), "1" if c["lit"] else "0", str(c["flags"]), repr(c["angle"]), repr(c["centerU"]), repr(c["centerV"]), repr(c["nearClip"]), repr(c["scaleX"]), repr(c["scaleY"]), repr(c["halfW"]), repr(c["halfH"]),
                               str(c["colorMin"]), str(c["colorMax"]), str(c["waveBase"]), ",".join(repr(v) for v in c["translation"]), ",".join(repr(v) for v in c["scale"]), ",".join(repr(v) for v in c["matrix"]),
                               ";".join(",".join(repr(v) for v in p) + ":" + ",".join(repr(v) for v in n) + ":" + str(col) for p, n, col in c["vertices"]),
                               ";".join(",".join(repr(v) if isinstance(v, float) else str(v) for v in o) for o in out)]))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as fh:
        fh.write("# id\tlit\tflags\tangle\tcenterU\tcenterV\tnear\tscaleX\tscaleY\thalf width\thalf height\tminimum\tmaximum\twave phase (address >> 4)\tposition\tscale\tmatrix[9]\tvertices: position:normal:color;\toutput: view x,y,z, rhw, z x 16384, screen x, y, u2, v2, color;\n")
        fh.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
