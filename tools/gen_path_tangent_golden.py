#!/usr/bin/env python3
"""Generates tests/data/path_tangent_golden.tsv by RUNNING the machine code of `Runtime.exe` in `x86emu.py`:
`GetPathTangent` (0x450940) (including the smoothed tangent, flag 0x40), `ComputeInterpolatedPathAngle` (0x450830) (hence
`CalculatePathAngle` (0x450630), flag 0x100) and `ComputePathNodeOrientationMatrix(1, path)` (0x450280) (angle with flag
0x80, `BuildDirectionMatrix`), on synthetic paths; the original `GetPathPosition`, `GetPathDistance` and `GetPathPoint`
run too (nodes in world space, or in another path's frame). No game data in the file.

Usage:
    python3 tools/gen_path_tangent_golden.py --runtime <Runtime.exe>
"""

import argparse
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402

FTOL = 0x4115A0
ACOS = 0x4BBC1E
ASIN = 0x4BBC2A
PATHS = 0x7E100000   # one path every 0x100 bytes
GROUPS = 0x7E200000  # one group every 0x400 bytes (0x10 header then 0x24-byte nodes)
OUT = 0x7E300000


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

    def pick(self, seq):
        return seq[min(len(seq) - 1, int(self.next() * len(seq)))]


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

    def asin(mc):
        v = mc.st[-1]
        mc.st[-1] = math.asin(v) if abs(v) <= 1 else math.nan
        ret(mc)

    m.hooks[FTOL] = ftol
    m.hooks[ACOS] = acos
    m.hooks[ASIN] = asin
    return m


def wf(m, addr, v):
    m.write(addr, bits(v), 4)


def rf(m, addr):
    return struct.unpack("<f", m.read(addr, 4).to_bytes(4, "little"))[0]


def install(m, paths):
    """`paths`: list of dict(id, flags, node, pos, ptype, pid, nodes=[(index, x, y, z, ptype, pid)])."""
    by_id = {p["id"]: k for k, p in enumerate(paths)}
    for k, p in enumerate(paths):
        P, G = PATHS + 0x100 * k, GROUPS + 0x400 * k
        m.write(P + 0x00, p["id"], 4)
        m.write(P + 0x14, G, 4)
        m.write(P + 0x18, G + 0x10 + 0x24 * p["node"], 4)
        for c in range(3):
            wf(m, P + 0x1C + 4 * c, p["pos"][c])
        m.write(P + 0x28, p["ptype"], 4)
        m.write(P + 0x2C, p["pid"] & 0xFFFFFFFF, 4)
        m.write(P + 0x30, PATHS + 0x100 * by_id[p["pid"]] if p["ptype"] == 1 else 0, 4)
        m.write(P + 0x48, p["flags"], 4)
        m.write(G + 0x08, len(p["nodes"]), 4)
        for n, (index, x, y, z, ptype, pid) in enumerate(p["nodes"]):
            N = G + 0x10 + 0x24 * n
            m.write(N + 0x00, index, 4)
            wf(m, N + 0x08, x)
            wf(m, N + 0x0C, y)
            wf(m, N + 0x10, z)
            m.write(N + 0x18, ptype, 4)
            m.write(N + 0x1C, pid & 0xFFFFFFFF, 4)
            m.write(N + 0x20, PATHS + 0x100 * by_id[pid] if ptype == 1 else 0, 4)


def evaluate(pe, paths, index):
    P = PATHS + 0x100 * index
    m = make_machine(pe)
    install(m, paths)
    m.run(0x450940, [P, OUT])
    tangent = [rf(m, OUT + 4 * c) for c in range(3)]
    m = make_machine(pe)
    install(m, paths)
    m.st = []
    m.run(0x450830, [P])
    angle = f32(m.st[-1]) if m.st else math.nan
    m = make_machine(pe)
    install(m, paths)
    m.run(0x450280, [1, P, OUT])
    matrix = [rf(m, OUT + 4 * c) for c in range(9)]
    return tangent, angle, matrix


def random_nodes(rng, count, closed, ptype=0, pid=-1):
    nodes = []
    for i in range(count):
        x, y, z = f32(rng.uniform(-500, 500)), f32(rng.uniform(-100, 100)), f32(rng.uniform(-500, 500))
        if i > 0 and rng.next() < 0.08:  # a repeated node (zero-length segment)
            x, y, z = nodes[-1][1], nodes[-1][2], nodes[-1][3]
        nodes.append([i, x, y, z, ptype, pid])
    if closed and count >= 2:  # last node almost on the first: the path is closed
        nodes[-1][1:4] = [f32(nodes[0][1] + rng.uniform(-1.2, 1.2)), f32(nodes[0][2] + rng.uniform(-0.8, 0.8)), f32(nodes[0][3] + rng.uniform(-1.2, 1.2))]
    if ptype == 1:
        for n in nodes:
            if rng.next() < 0.25:
                n[4], n[5] = 0, -1  # a few nodes stay in world space
    return [tuple(n) for n in nodes]


def random_path(rng, pid, nodes, flags):
    count = len(nodes)
    reverse = (flags & 8) != 0
    node = int(rng.uniform(1, count)) if reverse else int(rng.uniform(0, count - 1))
    node = max(1 if reverse else 0, min(node, count - 1 if reverse else count - 2))
    a, b = (nodes[node - 1], nodes[node]) if reverse else (nodes[node], nodes[node + 1])
    t = rng.pick([0.0, 0.25, 0.49, 0.5, 0.51, 0.75, 1.0, rng.next(), rng.next()])
    pos = [f32(a[1 + c] + (b[1 + c] - a[1 + c]) * t + rng.uniform(-3, 3) * (rng.next() < 0.3)) for c in range(3)]
    return dict(id=pid, flags=flags, node=node, pos=pos, ptype=0, pid=-1, nodes=nodes)


FLAGS = [0x40, 0x40, 0x80, 0x180, 0xC0, 0x1C0, 0x100, 0]


def encode(p):
    head = ",".join([str(p["id"]), str(p["flags"]), str(p["node"]), *[repr(v) for v in p["pos"]], str(p["ptype"]), str(p["pid"])])
    return "|".join([head] + [",".join([str(n[0]), repr(n[1]), repr(n[2]), repr(n[3]), str(n[4]), str(n[5])]) for n in p["nodes"]])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "path_tangent_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(args.runtime)
    rng = Lcg(20261021)
    rows = []
    for case in range(400):
        count = 2 + int(rng.next() * 6)
        closed = rng.next() < 0.35
        flags = rng.pick(FLAGS) | (8 if rng.next() < 0.3 else 0)
        if case % 4 == 3:  # a path whose nodes are in another path's frame
            pflags = rng.pick(FLAGS)
            parent = random_path(rng, 7, random_nodes(rng, 2 + int(rng.next() * 5), rng.next() < 0.35), pflags)
            child = random_path(rng, 9, random_nodes(rng, count, closed, 1, 7), flags)
            paths, index = [parent, child], 1
        else:
            paths, index = [random_path(rng, 3, random_nodes(rng, count, closed), flags)], 0
        tangent, angle, matrix = evaluate(pe, paths, index)
        rows.append("\t".join(["path", str(case), str(index), ";".join(encode(p) for p in paths), ",".join(repr(v) for v in tangent), repr(angle), ",".join(repr(v) for v in matrix)]))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# path\tcase\tevaluated path\tpaths (id,flags,node,x,y,z,parent type,parent|index,x,y,z,type,parent|... ; separated by ;)\ttangent x,y,z\tangle\tmatrix [9]\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
