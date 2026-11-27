#!/usr/bin/env python3
"""Generates tests/data/slider_motion_golden.tsv by RUNNING the machine code of `UpdateCameraMotion` (0x4573e0) under
`x86emu.py`: manual slider driving (thrust, roll, heading, drift, drag, position). `AttachCameraToPlayer` (0x4570f0,
getting off) is hooked to record the call; the two trailing `PickObjectInBox` (0x4433b0) calls (tilt, never read back)
return 0; `_CIasin` (0x4bbc2a) is computed in Python. Chained frame runs (each frame's output state feeds the next) with
random inputs, plus isolated edge states (speeds 0, ±10, ±16, heading outside [0, 360), countdown 0x4F / 0x50, timer).
No game data in the output.

Usage:
    python3 tools/gen_slider_motion_golden.py --runtime <Runtime.exe>
"""

import argparse
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402

MOTION = 0x004573E0
ATTACH = 0x004570F0
PICK = 0x004433B0
ASIN = 0x004BBC2A

DT = 0x004C30D8
# (name, address, type), in file column order.
FIELDS = [
    ("input", 0x008F5DE0, "u"),
    ("countdown", 0x008F5E08, "i"),
    ("timer", 0x008F5DF0, "i"),
    ("latch", 0x00539978, "i"),
    ("speed", 0x008F5DBC, "f"),
    ("velX", 0x008F5DB0, "f"),
    ("velZ", 0x008F5DB8, "f"),
    ("accel", 0x008F5DCC, "f"),
    ("drift", 0x008F5DD0, "f"),
    ("yaw", 0x008F5DD8, "f"),
    ("roll", 0x008F5DDC, "f"),
    ("cruise", 0x0053997C, "f"),
    ("posX", 0x008F5DA4, "f"),
    ("posZ", 0x008F5DAC, "f"),
    ("followY", 0x008F5DA8, "f"),
]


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


def make_machine(pe, log):
    m = Machine(pe)

    def ret(mc):
        mc.eip = mc.pop()

    def attach(mc):
        log.append("attach")
        ret(mc)

    def pick(mc):
        mc.reg["eax"] = 0
        ret(mc)

    def asin(mc):
        v = mc.st[-1]
        mc.st[-1] = math.asin(v) if abs(v) <= 1 else math.nan
        ret(mc)

    m.hooks[ATTACH] = attach
    m.hooks[PICK] = pick
    m.hooks[ASIN] = asin
    return m


def put(m, state, dt):
    m.write(DT, bits(dt), 4)
    for name, addr, kind in FIELDS:
        v = state[name]
        m.write(addr, bits(v) if kind == "f" else (v & 0xFFFFFFFF), 4)


def get(m):
    out = {}
    for name, addr, kind in FIELDS:
        raw = m.read(addr, 4)
        if kind == "f":
            out[name] = struct.unpack("<f", raw.to_bytes(4, "little"))[0]
        elif kind == "i":
            out[name] = struct.unpack("<i", raw.to_bytes(4, "little"))[0]
        else:
            out[name] = raw
    return out


def step(pe, state, dt):
    log = []
    m = make_machine(pe, log)
    put(m, state, dt)
    m.run(MOTION, [])
    out = get(m)
    out["attached"] = 1 if log else 0
    return out


def encode(state, keys):
    return ",".join(repr(state[k]) if isinstance(state[k], float) else str(state[k]) for k in keys)


INPUTS = [0, 0, 4, 4, 4, 8, 8, 1, 2, 5, 6, 9, 10, 3, 7, 0xC, 0x20, 0x24, 0x21, 0x13]


def random_state(rng):
    speed = f32(rng.pick([0.0, 0.0, 9.99, -9.99, 10.0, 16.0, -16.0, 16.01, rng.uniform(-40, 60), rng.uniform(-40, 60), rng.uniform(-5, 5)]))
    yaw = f32(rng.pick([rng.uniform(0, 360), rng.uniform(0, 360), rng.uniform(-400, 400), 359.99, 0.0, 360.0, -360.0]))
    heading = math.radians(yaw) + rng.pick([0.0, 0.0, rng.uniform(-0.5, 0.5), rng.uniform(-math.pi, math.pi)])
    norm = abs(speed) * rng.pick([1.0, 1.0, rng.uniform(0.5, 1.5)])
    sgn = 1.0 if speed >= 0 else -1.0
    vx, vz = f32(math.sin(heading) * norm * sgn), f32(math.cos(heading) * norm * sgn)
    if rng.next() < 0.08:
        vz = 0.0
    return dict(
        input=rng.pick(INPUTS),
        countdown=rng.pick([0, 0, 0, 0x28, 0x4F, 0x50, 0x60]),
        timer=rng.pick([0, 0, 0, 0, 5]),
        latch=rng.pick([0, 0, 1, -1]),
        speed=speed, velX=vx, velZ=vz,
        accel=f32(rng.pick([0.0, 1.845, -3.69, rng.uniform(-4, 4)])),
        drift=f32(rng.uniform(-2, 2)),
        yaw=yaw,
        roll=f32(rng.pick([0.0, 0.0, 5.0, 11.0, 349.0, 355.0, 180.0, rng.uniform(0, 360)])),
        cruise=f32(rng.pick([speed, rng.uniform(-40, 60)])),
        posX=f32(rng.uniform(-20000, 20000)), posZ=f32(rng.uniform(-20000, 20000)), followY=f32(rng.uniform(-2000, 500)),
    )


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "slider_motion_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(args.runtime)
    rng = Lcg(20261106)
    keys_in = [k for k, _, _ in FIELDS]
    keys_out = keys_in + ["attached"]
    rows = []
    # Isolated states.
    for case in range(300):
        dt = rng.pick([0.5, 0.5, 0.5, 1.0, 0.25])
        state = random_state(rng)
        out = step(pe, state, dt)
        rows.append("\t".join(["step", str(case), repr(dt), encode(state, keys_in), encode(out, keys_out)]))
    # Chained runs: one key held for a few frames, then another.
    for chain in range(40):
        state = dict(input=0, countdown=0, timer=0, latch=0, speed=0.0, velX=0.0, velZ=0.0, accel=0.0, drift=0.0, yaw=f32(rng.uniform(0, 360)), roll=0.0, cruise=0.0,
                     posX=f32(rng.uniform(-5000, 5000)), posZ=f32(rng.uniform(-5000, 5000)), followY=f32(rng.uniform(-500, 0)))
        held, left = 0, 0
        for frame in range(60):
            if left == 0:
                held, left = rng.pick([4, 4, 4, 5, 6, 8, 9, 10, 0, 0, 1, 2, 0x20, 4 | 0x20]), 1 + int(rng.next() * 20)
            left -= 1
            state["input"] = held
            out = step(pe, state, 0.5)
            rows.append("\t".join(["chain", f"{chain}.{frame}", repr(0.5), encode(state, keys_in), encode(out, keys_out)]))
            if out["attached"]:
                break
            state = {k: out[k] for k in keys_in}
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# kind\tcase\tdt\tinput (" + ",".join(keys_in) + ")\toutput (" + ",".join(keys_out) + ")\n")
        f.write("\n".join(rows) + "\n")
    print(f"Wrote {len(rows)} cases to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
