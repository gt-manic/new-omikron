#!/usr/bin/env python3
"""Generates tests/data/slider_steer_golden.tsv by EXECUTING `Runtime.exe` machine code (`x86emu.py` interpreter):
`UpdateAutoCamera` (0x458c70) (lane keeping, with `FindClearCameraPos` (0x459810)) and `ComputeCameraObstruction` (0x459bd0)
(walls) of manual slider driving. `PickObjectInBox` (0x4433b0) and `IntersectSegmentObjects` (0x444810) return scripted answers
consumed in order; the file records the requested points and segments. `GetObjectMatrix` (0x438450) returns a random matrix;
`TransformVectorByMatrix` (0x442d70) and `strncmp` are computed in Python.

When a single side of the rectangle is hit, the original reads a side index and a second point from the stack that were never
written (leftovers of earlier calls). A hook at 0x0045a042 writes there what the engine uses instead (index 0, second point =
first point + the hit side's vector) and the `stack` column marks these cases. No game data goes into the file.

Usage:
    python3 tools/gen_slider_steer_golden.py --runtime <Runtime.exe>
"""

import argparse
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402

AUTO = 0x00458C70
OBSTRUCTION = 0x00459BD0
PICK = 0x004433B0
SEGMENT = 0x00444810
STRNCMP = 0x004115B8
GET_MATRIX = 0x00438450
TRANSFORM = 0x00442D70
STACK_GAP = 0x0045A042   # `MOV ESI, [EBP-0x4c]`: the unwritten side index

CAMERA_OBJECT = 0x008F5E44
# (name, address, type)
FIELDS = [
    ("posX", 0x008F5DA4, "f"),
    ("followY", 0x008F5DA8, "f"),
    ("posZ", 0x008F5DAC, "f"),
    ("velX", 0x008F5DB0, "f"),
    ("velZ", 0x008F5DB8, "f"),
    ("speed", 0x008F5DBC, "f"),
    ("yaw", 0x008F5DD8, "f"),
    ("timer", 0x008F5DF0, "i"),
    ("countdown", 0x008F5E08, "i"),
    ("yawRate", 0x008F5E18, "f"),
    ("autoOffX", 0x008F5D80, "f"),
    ("autoOffZ", 0x008F5D84, "f"),
    ("laneNormalX", 0x008F5DE8, "f"),
    ("laneNormalZ", 0x008F5DEC, "f"),
]

MATRIX = 0x7EA00000
OBJECT = 0x7EA80000
PICKOBJ = 0x7E800000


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


def wf(m, addr, v):
    m.write(addr, bits(v), 4)


def rf(m, addr):
    return struct.unpack("<f", m.read(addr, 4).to_bytes(4, "little"))[0]


def cstr(m, addr, n):
    out = b""
    for i in range(n):
        c = m.read(addr + i, 1)
        out += bytes([c])
        if c == 0:
            break
    return out


def install_wall_hooks(m, matrix, segments, traced, gap):
    """Wall hooks (scripted `IntersectSegmentObjects`, `GetObjectMatrix`, `TransformVectorByMatrix`, the unwritten stack of `ComputeCameraObstruction`) and the camera object matrix."""

    def ret(mc):
        mc.eip = mc.pop()

    def arg(mc, i):
        return mc.read(mc.reg["esp"] + 4 + 4 * i, 4)

    def argf(mc, i):
        return struct.unpack("<f", arg(mc, i).to_bytes(4, "little"))[0]

    def segment(mc):
        a, b, out = arg(mc, 0), arg(mc, 1), arg(mc, 2)
        pa = tuple(rf(mc, a + 4 * k) for k in range(3))
        pb = tuple(rf(mc, b + 4 * k) for k in range(3))
        traced.append(pa + pb)
        hit, hx, hz = segments[len(traced) - 1] if len(traced) <= len(segments) else (0, 0.0, 0.0)
        if hit:
            wf(mc, out, hx)
            wf(mc, out + 4, pa[1])
            wf(mc, out + 8, hz)
        mc.reg["eax"] = 1 if hit else 0
        ret(mc)

    def get_matrix(mc):
        mc.reg["eax"] = MATRIX
        ret(mc)

    def transform(mc):
        x, y, z = argf(mc, 0), argf(mc, 1), argf(mc, 2)
        M = [rf(mc, arg(mc, 3) + 4 * k) for k in range(9)]
        for k in range(3):
            wf(mc, arg(mc, 4 + k), f32(M[k] * x + M[3 + k] * y + M[6 + k] * z))
        ret(mc)

    def stack_gap(mc):
        # The single hit side: B (ESI), C ([EBP-0x24]), D (EBX), A (EDI), in branch order.
        ebp = mc.reg["ebp"]
        if mc.reg["esi"]:
            k = 1
        elif mc.read(ebp - 0x24, 4):
            k = 2
        elif mc.reg["ebx"]:
            k = 3
        else:
            k = 0
        corners = [(ebp - 0x78, ebp - 0x70), (ebp - 0x84, ebp - 0x7C), (ebp - 0x90, ebp - 0x88), (ebp - 0x9C, ebp - 0x94)]
        a, b = corners[k], corners[(k + 1) % 4]
        e0x, e0z = rf(mc, ebp - 0x58), rf(mc, ebp - 0x54)
        wf(mc, ebp - 0x28, f32(e0x + f32(rf(mc, b[0]) - rf(mc, a[0]))))
        wf(mc, ebp - 0x24, f32(e0z + f32(rf(mc, b[1]) - rf(mc, a[1]))))
        mc.write(ebp - 0x4C, 0, 4)
        gap.append(k)
        mc.step()

    m.hooks[SEGMENT] = segment
    m.hooks[GET_MATRIX] = get_matrix
    m.hooks[TRANSFORM] = transform
    m.hooks[STACK_GAP] = stack_gap
    for k, v in enumerate(matrix):
        wf(m, MATRIX + 4 * k, v)
    m.write(CAMERA_OBJECT, OBJECT, 4)


def run_case(pe, case):
    m = Machine(pe)
    picks = case["picks"]
    segments = case["segments"]
    asked, traced = [], []
    gap = []

    def ret(mc):
        mc.eip = mc.pop()

    def arg(mc, i):
        return mc.read(mc.reg["esp"] + 4 + 4 * i, 4)

    def argf(mc, i):
        return struct.unpack("<f", arg(mc, i).to_bytes(4, "little"))[0]

    def pick(mc):
        x, y, z = argf(mc, 1), argf(mc, 2), argf(mc, 3)
        out_obj, out_dist = arg(mc, 4), arg(mc, 6)
        asked.append((x, y, z))
        hit, name, dist = picks[len(asked) - 1] if len(asked) <= len(picks) else (1, "Xfin", 0.0)
        if hit:
            O = PICKOBJ + 0x40 * len(asked)
            N = O + 0x10
            mc.write(O, N, 4)
            for i, c in enumerate(name.encode() + b"\0"):
                mc.write(N + 0x10 + i, c, 1)
            mc.write(out_obj, O, 4)
            wf(mc, out_dist, dist)
        mc.reg["eax"] = 1 if hit else 0
        ret(mc)

    def strncmp(mc):
        a, b, n = arg(mc, 0), arg(mc, 1), arg(mc, 2)
        sa, sb = cstr(mc, a, n), cstr(mc, b, n)
        r = 0
        for i in range(n):
            ca = sa[i] if i < len(sa) else 0
            cb = sb[i] if i < len(sb) else 0
            if ca != cb:
                r = -1 if ca < cb else 1
                break
            if ca == 0:
                break
        mc.reg["eax"] = r & 0xFFFFFFFF
        ret(mc)

    m.hooks[PICK] = pick
    m.hooks[STRNCMP] = strncmp
    install_wall_hooks(m, case["matrix"], segments, traced, gap)
    for name, addr, kind in FIELDS:
        v = case[name]
        m.write(addr, bits(v) if kind == "f" else (v & 0xFFFFFFFF), 4)
    m.run(AUTO if case["kind"] == "auto" else OBSTRUCTION, [])
    out = {}
    for name, addr, kind in FIELDS:
        raw = m.read(addr, 4)
        out[name] = struct.unpack("<f" if kind == "f" else "<i", raw.to_bytes(4, "little"))[0]
    out["asked"] = asked
    out["traced"] = traced
    out["gap"] = gap[0] if gap else -1
    return out


NAMES = ["X", "X12", "Xa", "OP", "OPx", "O", "Oroute", "M3", "sol", "P", ""]
LANES = ["X", "X12", "OP", "OPq"]
WALLS = ["O", "Oroute", "M3", "sol", "P", "Y", ""]


def rotation(yaw, tilt):
    # An arbitrary rotation matrix (heading then a slight roll), stored row by row.
    cy, sy = math.cos(yaw), math.sin(yaw)
    ct, st = math.cos(tilt), math.sin(tilt)
    ry = [[cy, 0, -sy], [0, 1, 0], [sy, 0, cy]]
    rz = [[ct, st, 0], [-st, ct, 0], [0, 0, 1]]
    m = [[sum(rz[i][k] * ry[k][j] for k in range(3)) for j in range(3)] for i in range(3)]
    return [f32(m[i][j]) for i in range(3) for j in range(3)]


def random_case(rng, kind):
    posX, posZ, followY = f32(rng.uniform(-3000, 3000)), f32(rng.uniform(-3000, 3000)), f32(rng.uniform(-800, 0))
    yaw = f32(rng.pick([rng.uniform(0, 360), rng.uniform(0, 360), 0.0, 90.0, 180.0, 270.0, 359.5, 0.5]))
    speed = f32(rng.pick([0.0, rng.uniform(-30, 45), rng.uniform(5, 45), 17.5, 18.5, 31.0, 33.0, -20.0]))
    a = math.radians(yaw) + rng.pick([0.0, rng.uniform(-0.6, 0.6), math.pi])
    velX, velZ = f32(-math.sin(a) * speed), f32(-math.cos(a) * speed)
    matrix = rotation(-math.radians(yaw) + rng.pick([0.0, rng.uniform(-0.2, 0.2)]), rng.pick([0.0, rng.uniform(-0.2, 0.2)]))
    picks = []
    lane_bias = rng.pick([0.95, 0.8, 0.5, 0.2, 0.05])
    miss = rng.pick([0.0, 0.0, 0.02, 0.1, 0.4])
    for _ in range(40):
        if rng.next() < miss:
            picks.append((0, "", 0.0))
        else:
            name = rng.pick(LANES) if rng.next() < lane_bias else rng.pick(WALLS)
            picks.append((1, name, f32(rng.uniform(0, 80))))
    # Hit points fall near the segment (along it, plus a lateral offset).
    segments = []
    density = rng.pick([0.0, 0.1, 0.25, 0.5, 0.8])
    for _ in range(16):
        if rng.next() < density:
            segments.append((1, f32(posX + rng.uniform(-70, 70)), f32(posZ + rng.uniform(-70, 70))))
        else:
            segments.append((0, 0.0, 0.0))
    return dict(kind=kind, posX=posX, followY=followY, posZ=posZ, velX=velX, velZ=velZ, speed=speed, yaw=yaw,
                timer=rng.pick([0, 0, 3]), countdown=rng.pick([0, 0x28]), yawRate=f32(rng.pick([0.0, rng.uniform(-3, 3), 2.5, -2.5])),
                autoOffX=f32(rng.pick([0.0, rng.uniform(-6, 6)])), autoOffZ=f32(rng.pick([0.0, rng.uniform(-6, 6)])),
                laneNormalX=f32(rng.uniform(-1, 1)), laneNormalZ=f32(rng.uniform(-1, 1)), matrix=matrix, picks=picks, segments=segments)


def enc_state(d):
    return ",".join(repr(d[n]) if isinstance(d[n], float) else str(d[n]) for n, _, _ in FIELDS)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "slider_steer_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(args.runtime)
    rng = Lcg(20261108)
    rows = []
    stats = {}
    for k in range(1600):
        kind = "auto" if k < 1000 else "obst"
        case = random_case(rng, kind)
        out = run_case(pe, case)
        key = (kind, len(out["asked"]), len(out["traced"]) > 0, out["gap"] >= 0)
        stats[key] = stats.get(key, 0) + 1
        picks = ";".join(f"{h}:{n}:{d!r}" for h, n, d in case["picks"])
        segs = ";".join(f"{h}:{x!r}:{z!r}" for h, x, z in case["segments"])
        asked = ";".join(",".join(repr(c) for c in a) for a in out["asked"])
        traced = ";".join(",".join(repr(c) for c in t) for t in out["traced"])
        rows.append("\t".join([kind, str(k), enc_state(case), ",".join(repr(v) for v in case["matrix"]), picks, segs, enc_state(out), asked or "-", traced or "-", str(out["gap"])]))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# function\tcase\tinput (" + ",".join(n for n, _, _ in FIELDS) + ")\tcamera object matrix\tground answers (hit:name:distance)\tsegment answers (hit:x:z)\t"
                "output\tpoints asked of the ground\ttraced segments (from x,y,z, to x,y,z)\tstack (single hit side, -1: none)\n")
        f.write("\n".join(rows) + "\n")
    summary = {}
    for (kind, n, seg, gap), c in stats.items():
        s = summary.setdefault(kind, {"cases": 0, "walls": 0, "stack": 0, "probes": {}})
        s["cases"] += c
        s["walls"] += c if seg else 0
        s["stack"] += c if gap else 0
        s["probes"][n] = s["probes"].get(n, 0) + c
    print(f"{len(rows)} cases written to {args.out}; {summary}", file=sys.stderr)


if __name__ == "__main__":
    main()
