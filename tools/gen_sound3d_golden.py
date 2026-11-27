#!/usr/bin/env python3
"""Generates tests/data/sound3d_golden.tsv by RUNNING `Update3DSoundVoices` (0x46d250) of `Runtime.exe` in `x86emu.py`
in SOFTWARE 3D mode (`g_bSound3DEnabled` = 0), where the game computes each 3D voice's frequency (Doppler from the distance
change between frames), pan and volume itself. DirectSound buffers and the listener are fake objects whose methods are hooks;
out-of-range settings are rejected as DirectSound does. Each case: started voices (`PlaySound3D` leaves them "to start"),
a first update, new positions (and a new listener), a second update. Cases are synthetic (fixed LCG).

Usage:
    python3 tools/gen_sound3d_golden.py --runtime <Runtime.exe>
"""

import argparse
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402

VOICES = 0x53B368
LISTENER_OBJ_PTR = 0x53B7A8
DSOUND = 0x6A50AC
MODE3D = 0x4CC85C
VOICE_VOLUME = 0x53B31C
LISTENER_POS = 0x53B7B0
LISTENER_FRONT = 0x53B7BC
FTOL = 0x4115A0

FAKE = 0x7E000000      # fake objects
VTBL = 0x7E100000      # fake method table
HOOKS = 0x7E200000     # hook addresses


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

    def below(self, n):
        return int(self.next() * n)


def s32(v):
    v &= 0xFFFFFFFF
    return v - (1 << 32) if v >> 31 else v


class Sim:
    """DirectSound state seen by the hooks: per buffer, playing, volume, pan, frequency (DirectSound rules)."""

    def __init__(self, pe, count, voice_volume):
        self.m = Machine(pe)
        self.state = [dict(playing=False, looping=False, volume=0, pan=0, freq=0) for _ in range(count)]
        m = self.m

        def method(off, nargs, fn):
            addr = HOOKS + off

            def hook(mc):
                ret = mc.pop()
                args = [mc.pop() for _ in range(nargs)]
                fn(args)
                mc.reg["eax"] = 0
                mc.eip = ret
            m.hooks[addr] = hook
            m.write(VTBL + off, addr, 4)

        def buf(a):
            return (a - FAKE) // 0x10

        def get_status(a):
            st = self.state[buf(a[0])]
            m.write(a[1], 1 if st["playing"] else 0, 4)

        def set_volume(a):
            v = s32(a[1])
            if -10000 <= v <= 0:
                self.state[buf(a[0])]["volume"] = v

        def set_pan(a):
            v = s32(a[1])
            if -10000 <= v <= 10000:
                self.state[buf(a[0])]["pan"] = v

        def set_freq(a):
            v = a[1]
            if v == 0 or 100 <= v <= 100000:
                self.state[buf(a[0])]["freq"] = v

        def play(a):
            st = self.state[buf(a[0])]
            st["playing"] = True
            st["looping"] = (a[3] & 1) != 0

        method(0x24, 2, get_status)
        method(0x3C, 2, set_volume)
        method(0x40, 2, set_pan)
        method(0x44, 2, set_freq)
        method(0x30, 4, play)
        method(0x48, 1, lambda a: None)
        method(0x08, 1, lambda a: None)

        def ftol(mc):
            v = mc.st.pop()
            mc.reg["eax"] = (int(v) & 0xFFFFFFFF) if not (math.isnan(v) or math.isinf(v) or abs(v) >= 2 ** 31) else 0x80000000
            mc.eip = mc.pop()
        m.hooks[FTOL] = ftol
        m.write(DSOUND, FAKE + 0xF00, 4)
        m.write(FAKE + 0xF00, VTBL, 4)
        # The listener has its own table; its method +0x44 is `CommitDeferredSettings`.
        m.write(LISTENER_OBJ_PTR, FAKE + 0xF10, 4)
        m.write(FAKE + 0xF10, VTBL + 0x100, 4)

        def commit(mc):
            ret = mc.pop()
            mc.pop()
            mc.reg["eax"] = 0
            mc.eip = ret
        m.hooks[HOOKS + 0x144] = commit
        m.write(VTBL + 0x144, HOOKS + 0x144, 4)
        m.write(MODE3D, 0, 4)
        m.write(VOICE_VOLUME, voice_volume & 0xFFFFFFFF, 4)
        for i in range(16):
            m.write(VOICES + 0x40 * i + 4, 0, 4)
        for i in range(count):
            m.write(FAKE + 0x10 * i, VTBL, 4)

    def start_voice(self, i, params, freq, loop):
        """What `PlaySound3D` stores in voice `i` (the duplicated buffer is fresh)."""
        m = self.m
        r = VOICES + 0x40 * i
        m.write(r + 4, FAKE + 0x10 * i, 4)
        for k in range(6):
            m.write(r + 8 + 4 * k, bits(params[k]), 4)
        m.write(r + 0x20, bits(params[7]), 4)  # +0x20: max distance
        m.write(r + 0x24, bits(params[6]), 4)  # +0x24: min distance
        m.write(r + 0x28, bits(-1.0), 4)
        m.write(r + 0x2C, bits(float(freq)), 4)
        m.write(r + 0x30, 3 if loop else 1, 4)
        m.write(r + 0x34, i, 4)

    def set_params(self, i, params):
        r = VOICES + 0x40 * i
        for k in range(6):
            self.m.write(r + 8 + 4 * k, bits(params[k]), 4)
        self.m.write(r + 0x20, bits(params[7]), 4)
        self.m.write(r + 0x24, bits(params[6]), 4)

    def listener(self, pos, front):
        # `Set3DListenerPosition` in 32-bit floats (as the engine): the norm, then the divisions.
        fx, fy, fz = (f32(v) for v in front)
        n = f32(math.sqrt(f32(f32(f32(fz * fz) + f32(fy * fy)) + f32(fx * fx))))
        if n <= 0.0001:
            nf = (0.0, 0.0, 0.0)
        else:
            nf = (f32(fx / n), f32(fy / n), f32(fz / n))
        for k in range(3):
            self.m.write(LISTENER_POS + 4 * k, bits(pos[k]), 4)
            self.m.write(LISTENER_FRONT + 4 * k, bits(nf[k]), 4)

    def update(self):
        self.m.run(0x46D250, [])

    def prev_distance(self, i):
        return struct.unpack("<f", self.m.read(VOICES + 0x40 * i + 0x28, 4).to_bytes(4, "little"))[0]


def rand_params(rng, around):
    mn = f32(rng.uniform(10, 120))
    mx = f32(mn + rng.uniform(50, 900))
    pos = [f32(around[k] + rng.uniform(-mx * 1.2, mx * 1.2)) for k in range(3)]
    if rng.below(6) == 0:
        pos = [f32(around[k] + rng.uniform(-mn * 0.5, mn * 0.5)) for k in range(3)]  # inside the min distance
    return pos + [0.0, 0.0, 0.0, mn, mx]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "sound3d_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(args.runtime)
    rng = Lcg(20261016)
    rows = []
    for case in range(120):
        count = 1 + rng.below(3)
        voice_volume = [0, -1500, -10000, -400][case % 4]
        sim = Sim(pe, count, voice_volume)
        lpos = [f32(rng.uniform(-5000, 5000)), f32(rng.uniform(-300, 300)), f32(rng.uniform(-5000, 5000))]
        front = [rng.uniform(-1, 1), rng.uniform(-0.3, 0.3), rng.uniform(-1, 1)] if case % 5 else [0.0, 0.0, 1.0]
        sim.listener(lpos, front)
        p0, p1, freqs, loops = [], [], [], []
        for i in range(count):
            p0.append(rand_params(rng, lpos))
            freqs.append([22050, 11025, 44100, 22080][rng.below(4)])
            loops.append(rng.below(2) == 1)
            sim.start_voice(i, p0[i], freqs[i], loops[i])
        sim.update()
        first = [dict(s) for s in sim.state]
        lpos2 = [f32(lpos[k] + rng.uniform(-30, 30)) for k in range(3)]
        front2 = front if case % 3 else [rng.uniform(-1, 1), 0.0, rng.uniform(-1, 1)]
        sim.listener(lpos2, front2)
        for i in range(count):
            q = list(p0[i])
            for k in range(3):
                q[k] = f32(q[k] + rng.uniform(-40, 40))
            p1.append(q)
            sim.set_params(i, q)
        sim.update()
        second = sim.state
        fmt = lambda v: repr(f32(v))  # noqa: E731
        voices = ";".join(
            ",".join([*(fmt(x) for x in p0[i]), *(fmt(x) for x in p1[i]), str(freqs[i]), str(int(loops[i])),
                      str(first[i]["volume"]), str(first[i]["pan"]), str(first[i]["freq"]), str(int(first[i]["playing"])),
                      str(second[i]["volume"]), str(second[i]["pan"]), str(second[i]["freq"]), repr(sim.prev_distance(i))])
            for i in range(count))
        rows.append("\t".join([str(case), str(voice_volume), ",".join(fmt(v) for v in lpos), ",".join(repr(float(v)) for v in front),
                               ",".join(fmt(v) for v in lpos2), ",".join(repr(float(v)) for v in front2), voices]))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# case\tvoice volume\tlistener 1 (position)\tfront 1\tlistener 2\tfront 2\tper voice: params 1 [8], params 2 [8], sound frequency, loop, "
                "after 1st update (volume, pan, frequency, playing), after 2nd (volume, pan, frequency), kept distance\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
