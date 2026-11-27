#!/usr/bin/env python3
"""Generates tests/data/lighting_golden.tsv by RUNNING the machine code of `ComputeVertexLighting` (0x493e40) (lighting
of a mesh by one source, view space) in `x86emu.py`: nodes, normals, lights and base colors drawn at random (fixed LCG),
color tables of `InitializeColorTables` (0x494240) rebuilt. No game data in the file.

Usage:
    python3 tools/gen_lighting_golden.py --runtime <Runtime.exe>
"""

import argparse
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
from gen_projection_golden import Lcg, f32, make_machine, wf, rf  # noqa: E402

NODE, OBJ, VERT, OUT, LIGHT = 0x7E100000, 0x7E101000, 0x7E110000, 0x7E120000, 0x7E200000
LIGHT_TABLE, REMAP_LOW = 0x660BA8, 0x6A2BE0


def prepare(pe):
    m = make_machine(pe)
    # `InitializeColorTables`: three 256-byte blocks (0, identity, 0xFF) and the 8-bit multiplication table.
    m.load(REMAP_LOW, bytes([0] * 256) + bytes(range(256)) + bytes([255] * 256))
    m.load(LIGHT_TABLE, bytes(((r * c) >> 8) & 0xFF for r in range(256) for c in range(256)))
    return m


def run_case(pe, c):
    m = prepare(pe)
    m.write(NODE + 0x00, OBJ, 4)
    m.write(NODE + 0x10, VERT, 4)
    m.write(NODE + 0x1C, OUT, 4)
    for k in range(3):
        wf(m, NODE + 0x2C + 4 * k, c["node"][k])
    for k in range(9):
        wf(m, NODE + 0x5C + 4 * k, c["matrix"][k])
    m.write(OBJ + 0x00, c["objflags"], 4)
    m.write(OBJ + 0x40, len(c["vertices"]), 4)
    for i, (n, base) in enumerate(zip(c["vertices"], c["base"])):
        for k in range(3):
            wf(m, VERT + 0x20 * i + 0x0C + 4 * k, n[k])
        m.write(OUT + 0x30 * i + 0x2C, base[2] | (base[1] << 8) | (base[0] << 16), 4)  # B, G, R at bytes +0x2C, +0x2D, +0x2E: dword 0x00RRGGBB
    wf(m, LIGHT + 0x18, c["outer"])
    wf(m, LIGHT + 0x1C, c["inner"])
    wf(m, LIGHT + 0x20, c["intensity"])
    m.write(LIGHT + 0x2C, c["color"][0], 1)  # blue
    m.write(LIGHT + 0x2D, c["color"][1], 1)  # green
    m.write(LIGHT + 0x2E, c["color"][2], 1)  # red
    for k in range(3):
        wf(m, LIGHT + 0x3C + 4 * k, c["lpos"][k])
        wf(m, LIGHT + 0x7C + 4 * k, c["ldir"][k])
    wf(m, LIGHT + 0xF0, f32(c["outer"] ** 2))
    wf(m, LIGHT + 0xF4, f32(c["inner"] ** 2))
    m.run(0x493E40, [0, NODE, LIGHT])
    return [m.read(OUT + 0x30 * i + 0x2C, 4) & 0xFFFFFF for i in range(len(c["vertices"]))]


def unit(rng):
    v = [rng.uniform(-1, 1) for _ in range(3)]
    n = math.sqrt(sum(x * x for x in v)) or 1.0
    return [f32(x / n) for x in v]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "lighting_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(args.runtime)
    rng = Lcg(14102026)
    rows = []
    for i in range(120):
        nv = 1 + int(rng.next() * 12)
        # rotation matrix of an arbitrary orientation (orthonormal columns), from three Euler angles
        ax, ay, az = (rng.uniform(-3.1, 3.1) for _ in range(3))
        sx, cx, sy, cy, sz, cz = math.sin(ax), math.cos(ax), math.sin(ay), math.cos(ay), math.sin(az), math.cos(az)
        matrix = [f32(v) for v in (cy * cz + sy * sx * sz, -cy * sz + sy * sx * cz, sy * cx, cx * sz, cx * cz, -sx, -sy * cz + cy * sx * sz, sy * sz + cy * sx * cz, cy * cx)]
        outer = f32(rng.uniform(300, 4000))
        c = dict(
            node=[f32(rng.uniform(-500, 500)) for _ in range(3)], matrix=matrix, objflags=0x3000000 if i % 17 == 0 else 0,
            vertices=[unit(rng) for _ in range(nv)], base=[[int(rng.next() * 256) for _ in range(3)] for _ in range(nv)],
            outer=outer, inner=f32(outer * rng.uniform(0.1, 0.9)), intensity=f32(rng.uniform(0.2, 3.0)) if i % 5 else f32(rng.uniform(0.05, 0.99)),
            color=[int(rng.next() * 256) for _ in range(3)], lpos=[f32(rng.uniform(-300, 300)) for _ in range(3)], ldir=unit(rng))
        out = run_case(pe, c)
        rows.append("\t".join([str(i), str(c["objflags"]), ",".join(repr(v) for v in c["node"]), ",".join(repr(v) for v in c["matrix"]),
                               ";".join(",".join(repr(v) for v in n) + ":" + ",".join(str(b) for b in base) for n, base in zip(c["vertices"], c["base"])),
                               repr(c["outer"]), repr(c["inner"]), repr(c["intensity"]), ",".join(str(v) for v in c["color"]),
                               ",".join(repr(v) for v in c["lpos"]), ",".join(repr(v) for v in c["ldir"]), ",".join(str(v) for v in out)]))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as fh:
        fh.write("# id\tflags\tnode position (view)\tnode matrix (view)[9]\tvertices: normal:base R,G,B ;\touter\tinner\tintensity\tcolor B,G,R\tlight position (view)\tdirection (view)\tcolors 0x00RRGGBB\n")
        fh.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
