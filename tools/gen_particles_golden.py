#!/usr/bin/env python3
"""Generates tests/data/particles_golden.tsv by EXECUTING the machine code of `UpdateParticleElement` (0x479920) (hence
`InitializeParticleSystem` (0x478fe0), `UpdateParticlePositions` (0x479220), `UpdateParticleSizes` (0x479340), `DrawParticles`
(0x4795f0)) on the global emitter `DAT_006a4d20` (zeroed memory at start, as in the game), over frame sequences: a target that
stays then changes (re-initialization), sizes of different aspect ratios (flags 0x3D8400 / 0x398400), the timer 3 alpha, the
display mode and the alpha blending capability.

Around the code (`x86emu.py`): `rand()` is the MSVCRT LCG (seed given per case), `GetParticleSpriteFrameData` returns a real
element (color, flags), `GetTimerSlot`, `__ftol`, `GetDisplayMode`, `GetD3DAlphaBlendSupported` and `Queue2DQuadCommand` (which
records the quad) are hooks. The output keeps only the parameters and 64-bit FNV-1a fingerprints of each frame's quads and of the
sixteen particles' state. `tests/test_ui_particles.cpp` replays the same sequences.

Usage:
    python3 tools/gen_particles_golden.py --game-dir <installation>
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
from gen_ui_text_golden import fnv1a, Lcg  # noqa: E402

UPDATE = 0x479920
EMITTER = 0x6A4D20
FRAME_DATA, TIMER, RAND, DISPLAY_MODE, ALPHA, QUAD, FTOL = 0x4294C0, 0x42B5E0, 0x4BBBEE, 0x45EF50, 0x464740, 0x4285E0, 0x4115A0
TIMER_BASE = 0x7E200000
INSTANCE = 0x7E300000
ELEMENTS = [0x4DE920, 0x4DE440, 0x4CEB70, 0x4E3420]  # real elements: different colors


def sx(v):
    return Machine.sign(v, 32)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "particles_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    rows = []
    sizes = [(120, 40), (128, 96), (370, 20), (60, 60), (300, 300), (10, 5), (5, 40), (1, 1), (640, 480), (200, 90)]
    for case in range(48):
        rng = Lcg(case * 4093 + 11)
        m = Machine(pe)
        seed = rng.next() * 7 + 1
        state = [seed]
        events = []
        element = ELEMENTS[case % len(ELEMENTS)]
        red = case % 3 == 0
        display_mode = 2 if case % 11 == 5 else case % 2
        alpha_supported = case % 9 != 4
        timer3 = [0, 40, 230, 255][case % 4]

        def ret(mc):
            mc.eip = mc.pop()

        def rand(mc):
            ret(mc)
            state[0] = (state[0] * 214013 + 2531011) & 0xFFFFFFFF
            mc.reg["eax"] = (state[0] >> 16) & 0x7FFF

        def frame_data(mc):
            ret(mc)
            mc.reg["eax"] = element

        def timer(mc):
            ret(mc)
            mc.reg["eax"] = TIMER_BASE + sx(mc.read(mc.reg["esp"], 4)) * 0x28

        def ftol(mc):
            import math
            v = mc.st.pop()
            mc.reg["eax"] = int(v) & 0xFFFFFFFF if not (math.isnan(v) or math.isinf(v)) else 0x80000000
            ret(mc)

        def quad(mc):
            ret(mc)
            base = mc.reg["esp"]
            ptr, flags, prio = mc.read(base, 4), mc.read(base + 4, 4), sx(mc.read(base + 8, 4))
            rec = [sx(mc.read(ptr + 4 * i, 4)) for i in range(12)]
            events.append(struct.pack("<c8iIIi", b"Q", rec[0], rec[1], rec[3], rec[4], rec[6], rec[7], rec[9], rec[10], mc.read(ptr + 8, 4), flags, prio))
            mc.reg["eax"] = 1

        def const(value):
            def hook(mc):
                ret(mc)
                mc.reg["eax"] = value
            return hook

        m.hooks.update({RAND: rand, FRAME_DATA: frame_data, TIMER: timer, FTOL: ftol, QUAD: quad, DISPLAY_MODE: const(display_mode), ALPHA: const(int(alpha_supported))})
        m.write(TIMER_BASE + 3 * 0x28 + 0x18, timer3, 4)
        f34 = m.read(element + 0x34, 4)
        f34 = (f34 | 0x02000000) if red else (f34 & ~0x02000000)
        m.write(element + 0x34, f34, 4)
        stream = bytearray()
        frames = 40
        target = None
        for frame in range(frames):
            if target is None or rng.next() % 9 == 0:
                w, h = sizes[rng.next() % len(sizes)]
                target = (rng.next() % 600 + 10, rng.next() % 440 + 10, w, h)
            events.clear()
            m.run(UPDATE, [EMITTER, INSTANCE] + list(target), max_steps=5_000_000)
            stream += b"".join(events)
            stream += b"".join(m.read(EMITTER + off, 4).to_bytes(4, "little") for off in range(0, 0x370, 4))
        rows.append("\t".join(map(str, [case, "%x" % element, int(red), display_mode, int(alpha_supported), timer3, seed, "%016x" % fnv1a(bytes(stream)), len(stream)])))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# case\telements\tred\tdisplay mode\talpha blending\ttimer 3\trand seed\tfnv1a64(quads and emitter state of each frame)\tbytes\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
