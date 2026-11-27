#!/usr/bin/env python3
"""Generates tests/data/slider_follow_golden.tsv by RUNNING the machine code of `UpdateCameraFollow` (0x458600, manual
slider driving) under `x86emu.py`, with `ResolveCameraCollision` (0x458880, and `ComputeCameraObstacleDistance`),
`FindCameraSightBlocker` (0x458490) and `AdjustCameraFollowObstruction` (0x459970) run for real on synthetic traffic and
passers. `PickObjectInBox` (0x4433b0) returns scripted answers (hit or not, object name, distance) consumed in order; the
file records the points asked. `UpdateAutoCamera` (0x458c70) and `ComputeCameraObstruction` (0x459bd0) run too, with the
wall hooks of `gen_slider_steer_golden.py` (scripted segments, camera object matrix, stack not written); `strncmp` is
computed in Python. No game data in the output.

Usage:
    python3 tools/gen_slider_follow_golden.py --runtime <Runtime.exe>
"""

import argparse
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
from gen_slider_steer_golden import install_wall_hooks, rotation  # noqa: E402

FOLLOW = 0x00458600
PICK = 0x004433B0
STRNCMP = 0x004115B8

DT = 0x004C30D8
TRAFFIC_PTR = 0x008F5E3C
PASSERS_PTR = 0x008F5E94
TARGET = 0x008F5DA0
COLLISION_TARGET = 0x008F5DE4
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
    ("bob", 0x008F5E00, "f"),
    ("yawRate", 0x008F5E18, "f"),
    ("autoOffX", 0x008F5D80, "f"),
    ("autoOffZ", 0x008F5D84, "f"),
    ("laneNormalX", 0x008F5DE8, "f"),
    ("laneNormalZ", 0x008F5DEC, "f"),
]

TRAFFIC = 0x7E100000   # 40 entries of 0x18 bytes: +0 slot
SLOTS = 0x7E200000     # one slot every 0x100 bytes (40 traffic, then 200 passers)
MODELS = 0x7E400000    # *M = node
NODES = 0x7E500000     # one node every 0x100 bytes: +0x58 radius
PASSERS = 0x7E700000   # 200 entries of 0x48 bytes: +4 slot
PICKOBJ = 0x7E800000   # hit objects: *O = node, node + 0x10 = name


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


def write_slot(m, k, pos, direction, width, radius):
    S = SLOTS + 0x100 * k
    for c in range(3):
        wf(m, S + 0x18 + 4 * c, direction[c])
        wf(m, S + 0x24 + 4 * c, pos[c])
    wf(m, S + 0x34, width)
    if radius is None:
        m.write(S + 0x50 + 8, 0, 4)
    else:
        M, N = MODELS + 0x10 * k, NODES + 0x100 * k
        m.write(S + 0x50 + 8, M, 4)
        m.write(M, N, 4)
        wf(m, N + 0x58, radius)
    return S


def run_case(pe, case):
    m = Machine(pe)
    picks = list(case["picks"])
    asked = []
    traced, gap = [], []

    def ret(mc):
        mc.eip = mc.pop()

    def arg(mc, i):
        return mc.read(mc.reg["esp"] + 4 + 4 * i, 4)

    def pick(mc):
        x = struct.unpack("<f", arg(mc, 1).to_bytes(4, "little"))[0]
        y = struct.unpack("<f", arg(mc, 2).to_bytes(4, "little"))[0]
        z = struct.unpack("<f", arg(mc, 3).to_bytes(4, "little"))[0]
        out_obj, out_dist = arg(mc, 4), arg(mc, 6)
        asked.append((x, y, z))
        hit, name, dist = picks[len(asked) - 1] if len(asked) <= len(picks) else (0, "", 0.0)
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
    install_wall_hooks(m, case["matrix"], case["segments"], traced, gap)

    wf(m, DT, case["dt"])
    for name, addr, kind in FIELDS:
        v = case[name]
        m.write(addr, bits(v) if kind == "f" else (v & 0xFFFFFFFF), 4)
    m.write(TRAFFIC_PTR, TRAFFIC, 4)
    for i in range(40):
        t = case["traffic"][i]
        m.write(TRAFFIC + 0x18 * i, write_slot(m, i, *t) if t else 0, 4)
    m.write(TARGET, TRAFFIC + 0x18 * case["target"], 4)
    m.write(COLLISION_TARGET, 0, 4)
    m.write(PASSERS_PTR, PASSERS if case["passers"] is not None else 0, 4)
    for j, p in enumerate(case["passers"] or []):
        m.write(PASSERS + 0x48 * j + 4, write_slot(m, 40 + j, p[0], p[1], 0.0, None), 4)
    m.run(FOLLOW, [])
    out = {}
    for name, addr, kind in FIELDS:
        raw = m.read(addr, 4)
        out[name] = struct.unpack("<f" if kind == "f" else "<i", raw.to_bytes(4, "little"))[0]
    ct = m.read(COLLISION_TARGET, 4)
    out["collision"] = (ct - TRAFFIC) // 0x18 if ct else -1
    out["widths"] = [rf(m, SLOTS + 0x100 * i + 0x34) for i in range(40)]
    out["asked"] = asked
    out["traced"] = traced
    out["gap"] = gap
    return out


NAMES = ["O", "Oroute", "OP", "OPx", "X12", "Xa", "M3", "sol", "P"]


def unit(rng):
    a = rng.uniform(0, 2 * math.pi)
    return (f32(math.sin(a)), 0.0, f32(math.cos(a)))


def random_case(rng, k):
    posX, posZ, followY = f32(rng.uniform(-3000, 3000)), f32(rng.uniform(-3000, 3000)), f32(rng.uniform(-800, 0))
    yaw = f32(rng.uniform(0, 360))
    speed = f32(rng.pick([0.0, 0.0, rng.uniform(-20, 45), rng.uniform(5, 45)]))
    a = math.radians(yaw) + rng.pick([0.0, rng.uniform(-0.6, 0.6)])
    velX, velZ = f32(math.sin(a) * speed), f32(math.cos(a) * speed)
    traffic = [None] * 40
    target = int(rng.next() * 40)
    traffic[target] = ((f32(posX), f32(followY + 33.15), f32(posZ)), unit(rng), f32(rng.uniform(0, 3000)), f32(rng.uniform(30, 90)))
    for _ in range(int(rng.next() * 7)):
        i = int(rng.next() * 40)
        if i == target:
            continue
        r = f32(rng.uniform(25, 120))
        near = rng.next() < 0.7
        off = rng.uniform(0, r * (1.6 if near else 6))
        ang = rng.uniform(0, 2 * math.pi)
        pos = (f32(posX + off * math.sin(ang)), f32(followY + rng.uniform(-50, 50)), f32(posZ + off * math.cos(ang)))
        model = None if rng.next() < 0.12 else r
        traffic[i] = (pos, unit(rng), f32(rng.pick([0.0, rng.uniform(0, 12000)])), model)
    if rng.next() < 0.1:
        passers = None
    else:
        passers = []
        for _ in range(int(rng.next() * 8)):
            d = rng.uniform(0, 400)
            ang = rng.uniform(0, 2 * math.pi) if rng.next() < 0.5 else math.atan2(-velX, -velZ) + rng.uniform(-0.8, 0.8)
            passers.append(((f32(posX + d * math.sin(ang)), f32(followY + rng.uniform(-60, 60)), f32(posZ + d * math.cos(ang))), unit(rng)))
    picks = []
    for _ in range(40):
        hit = 1 if rng.next() < 0.85 else 0
        picks.append((hit, rng.pick(NAMES) if hit else "", f32(rng.pick([rng.uniform(0, 120), 30.75, 0.0])) if hit else 0.0))
    matrix = rotation(-math.radians(yaw), rng.pick([0.0, rng.uniform(-0.2, 0.2)]))
    density = rng.pick([0.0, 0.1, 0.3, 0.6])
    segments = [(1, f32(posX + rng.uniform(-70, 70)), f32(posZ + rng.uniform(-70, 70))) if rng.next() < density else (0, 0.0, 0.0) for _ in range(24)]
    return dict(dt=rng.pick([0.5, 0.5, 0.5, 0.25, 1.0]), posX=posX, followY=followY, posZ=posZ, velX=velX, velZ=velZ, speed=speed, yaw=yaw,
                timer=rng.pick([0, 0, 0, 0, 2]), countdown=rng.pick([0, 0, 0x28]), bob=f32(rng.pick([0.0, rng.uniform(0, 360), 359.9])),
                yawRate=f32(rng.pick([0.0, rng.uniform(-3, 3)])), autoOffX=f32(rng.pick([0.0, rng.uniform(-6, 6)])), autoOffZ=f32(rng.pick([0.0, rng.uniform(-6, 6)])),
                laneNormalX=f32(rng.uniform(-1, 1)), laneNormalZ=f32(rng.uniform(-1, 1)),
                traffic=traffic, target=target, passers=passers, picks=picks, matrix=matrix, segments=segments)


def enc_vec(v):
    return ",".join(repr(c) for c in v)


def encode(case):
    head = ",".join(repr(case[n]) if isinstance(case[n], float) else str(case[n]) for n, _, _ in FIELDS)
    traffic = ";".join(f"{i}:{enc_vec(t[0])}:{enc_vec(t[1])}:{t[2]!r}:{'-' if t[3] is None else repr(t[3])}" for i, t in enumerate(case["traffic"]) if t)
    passers = "none" if case["passers"] is None else ";".join(f"{enc_vec(p[0])}:{enc_vec(p[1])}" for p in case["passers"])
    picks = ";".join(f"{h}:{n}:{d!r}" for h, n, d in case["picks"])
    matrix = ",".join(repr(v) for v in case["matrix"])
    segments = ";".join(f"{h}:{x!r}:{z!r}" for h, x, z in case["segments"])
    return "\t".join([repr(case["dt"]), head, str(case["target"]), traffic or "-", passers or "-", picks, matrix, segments])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "slider_follow_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(args.runtime)
    rng = Lcg(20261107)
    rows = []
    stats = {"collision": 0, "pushed": 0, "blocker": 0}
    for k in range(600):
        case = random_case(rng, k)
        out = run_case(pe, case)
        stats["collision"] += out["collision"] >= 0
        stats["pushed"] += out["countdown"] == 0x28 and case["countdown"] != 0x28
        stats["blocker"] += out["speed"] != case["speed"]
        expected = ",".join(repr(out[n]) if isinstance(out[n], float) else str(out[n]) for n, _, _ in FIELDS)
        widths = ",".join(repr(w) for w in out["widths"])
        asked = ";".join(enc_vec(a) for a in out["asked"])
        traced = ";".join(",".join(repr(c) for c in t) for t in out["traced"])
        stats["walls"] = stats.get("walls", 0) + (1 if out["traced"] else 0)
        stats["gaps"] = stats.get("gaps", 0) + (1 if out["gap"] else 0)
        rows.append("\t".join([str(k), encode(case), expected, str(out["collision"]), widths, asked or "-", traced or "-"]))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# case\tdt\tinput (" + ",".join(n for n, _, _ in FIELDS) + ")\ttarget\ttraffic (i:pos:dir:+0x34:radius or -)\tpassers (pos:dir; none: no table)\t"
                "ground answers (hit:name:distance)\tcamera object matrix\tsegment answers (hit:x:z)\toutput\tcollision target\t+0x34 of the 40 objects\tground points asked\t"
                "traced segments\n")
        f.write("\n".join(rows) + "\n")
    print(f"Wrote {len(rows)} cases to {args.out}; {stats}", file=sys.stderr)


if __name__ == "__main__":
    main()
