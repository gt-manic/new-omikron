#!/usr/bin/env python3
"""Generates tests/data/head_aim_golden.tsv by running `Runtime.exe` machine code (`x86emu.py`) for character head aim and the cutscene image.

- `aim`: `SetCharacterHeadAim` 0x468b50 on a fake `Perso` (angles `+0x1B0` / `+0x1B4` / `+0x1B8`, `g_flFrameDeltaTime` 0x4c30d8);
  `BuildRotationMatrix` 0x441eb0 is a hook that records its three angles; `SetObjectWorldMatrix` 0x437140 runs (the head node
  must receive the `Perso+0x144` pointer).
- `look`: step 8 of `UpdateAllCharacters` 0x4681c0, from 0x4687c8 (after `ApplyToObjectChildren`) to 0x4688dc (hooked
  `SetCharacterHeadAim`, records its two angles): head node world matrix (`+0x5C`) and position (`+0x2C`), target head node
  position; `TransformVectorByMatrix` 0x442d70 runs.
- `rect` / `end`: the whole `UpdateCutsceneSequence` 0x466e70; hooks: `FindPoolSlotById` (screen 0x1F present or not),
  `GetSurfaceDesc` (image size), `QueueSurfaceBlitCommand` (the twelve record words, image, flag, priority), `__ftol` (64-bit
  FISTP, low word), and the end-of-sequence calls (recorded in order with their arguments).

`tests/test_head_aim.cpp` replays each line on the engine (`setCharacterHeadAim`, `headAimToward`, `cutsceneRect`,
`GameSession::updateCutscene` for the end).

Usage:
    python3 tools/gen_head_aim_golden.py --game-dir <installation>
"""

import argparse
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine, STACK_TOP  # noqa: E402
from gen_ui_text_golden import Lcg  # noqa: E402

SET_HEAD_AIM, BUILD_ROTATION = 0x468B50, 0x441EB0
LOOK_START, LOOK_END = 0x4687C8, 0x4688DC
CUTSCENE = 0x466E70
FIND_SLOT, SURFACE_DESC, QUEUE_BLIT, FTOL, SCAN_ZONES, FREE_IMAGE = 0x4293D0, 0x4289D0, 0x4287A0, 0x4115A0, 0x467770, 0x428A90
RESET_REPEAT, FLUSH_INPUT, CONTROL_HIDDEN, CONTROL_INPUT, CONTROL_RESET = 0x43E4E0, 0x43E4F0, 0x45A870, 0x45A8D0, 0x45A9A0
DT, KEYS, IMAGE, RESOLUTION, GAME_ACTIVE, MASK = 0x4C30D8, 0x4E971C, 0x93072C, 0x90E18C, 0x90E155, 0x4E9720
PERSO, NODE, TARGET, TARGET_NODE = 0x10000000, 0x10001000, 0x10002000, 0x10003000


def f32(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def from32(bits):
    return struct.unpack("<f", struct.pack("<I", bits & 0xFFFFFFFF))[0]


def rnd(rng, lo, hi):
    return lo + (hi - lo) * (rng.next() / 32767.0)


def euler_matrix(ax, ay, az):
    """Arbitrary rotation matrix (rows, floats), used as input only."""
    cx, sx, cy, sy, cz, sz = math.cos(ax), math.sin(ax), math.cos(ay), math.sin(ay), math.cos(az), math.sin(az)
    m = [cy * cz, cy * sz, -sy, sx * sy * cz - cx * sz, sx * sy * sz + cx * cz, sx * cy, cx * sy * cz + sx * sz, cx * sy * sz - sx * cz, cx * cy]
    return [from32(f32(v)) for v in m]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "head_aim_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    m = Machine(Pe(os.path.join(args.game_dir, "Runtime.exe")))
    seen = []

    def ret(mc):
        mc.eip = mc.pop()

    def arg(mc, k):
        return mc.read(mc.reg["esp"] + 4 + 4 * k, 4)

    def build_rotation(mc):
        seen.append(("rot", arg(mc, 0), arg(mc, 1), arg(mc, 2), arg(mc, 3)))
        ret(mc)

    def head_aim_hook(mc):
        seen.append(("aim", arg(mc, 0), arg(mc, 1), arg(mc, 2)))
        ret(mc)

    def ftol(mc):
        v = mc.st.pop()
        if math.isnan(v) or math.isinf(v) or not -2.0 ** 63 <= v < 2.0 ** 63:
            r = 0
        else:
            r = math.trunc(v) & 0xFFFFFFFF
        mc.reg["eax"] = r
        mc.reg["edx"] = 0
        ret(mc)

    slot_present = [0]
    surface = [0, 0]

    def find_slot(mc):
        seen.append(("FindPoolSlotById", arg(mc, 0)))
        ret(mc)
        mc.reg["eax"] = slot_present[0]

    def surface_desc(mc):
        out = arg(mc, 0)
        mc.write(out, surface[0], 4)
        mc.write(out + 4, surface[1], 4)
        ret(mc)

    def queue_blit(mc):
        rec = arg(mc, 0)
        seen.append(("blit", [mc.read(rec + 4 * k, 4) for k in range(12)], arg(mc, 1), arg(mc, 2), arg(mc, 3)))
        ret(mc)
        mc.reg["eax"] = 1

    def named(name, count):
        def hook(mc):
            seen.append((name,) + tuple(arg(mc, k) for k in range(count)))
            ret(mc)
        return hook

    m.hooks[BUILD_ROTATION] = build_rotation
    m.hooks[FTOL] = ftol
    m.hooks[FIND_SLOT] = find_slot
    m.hooks[SURFACE_DESC] = surface_desc
    m.hooks[QUEUE_BLIT] = queue_blit
    for addr, name, count in ((SCAN_ZONES, "ScanScenarioZones", 1), (FREE_IMAGE, "FreeLoadedImage", 1), (RESET_REPEAT, "ResetInputRepeat", 0), (FLUSH_INPUT, "FlushInputBuffers", 0),
                              (CONTROL_HIDDEN, "SetPersoControlHidden", 2), (CONTROL_INPUT, "SetPersoControlInputEnabled", 2), (CONTROL_RESET, "ResetPersoControlSlot", 1)):
        m.hooks[addr] = named(name, count)

    rng = Lcg(18102026)
    rows = []

    # --- SetCharacterHeadAim -----------------------------------------------------------------------------------------------------------------------------------
    special = [0.0, 1.0, -1.0, 39.9, 40.0, 40.5, -40.0, -45.0, 69.0, 70.0, 75.0, -70.0, -80.0, 179.9, 180.0, 181.0, 200.0, 290.0, 320.0, 359.5, 360.0, 400.0, -200.0, 5.0e-8, 12.345678]
    dts = [1.0, 1.0, 1.0, 0.5, 2.0, 0.0, 3.7, 1.0 / 3.0, 8.0, 16.0]
    cases = []
    for a in special[::3]:
        for b in special[1::4]:
            cases.append((a, b, 0.0, special[(len(cases) * 7) % len(special)], special[(len(cases) * 11) % len(special)], dts[len(cases) % len(dts)]))
    for _ in range(400):
        pick = lambda: special[rng.next() % len(special)] if rng.next() % 3 == 0 else rnd(rng, -400.0, 400.0)
        cases.append((pick(), pick(), rnd(rng, 0.0, 360.0) if rng.next() % 4 == 0 else 0.0, pick(), pick(), dts[rng.next() % len(dts)]))
    for a, b, z, x, y, dt in cases:
        m.mem.clear()
        m.write(PERSO + 0x1B0, f32(a), 4)
        m.write(PERSO + 0x1B4, f32(b), 4)
        m.write(PERSO + 0x1B8, f32(z), 4)
        m.write(PERSO + 0x10, NODE, 4)
        m.write(DT, f32(dt), 4)
        seen.clear()
        m.run(SET_HEAD_AIM, [PERSO, f32(x), f32(y)])
        rot = [s for s in seen if s[0] == "rot"]
        assert len(rot) == 1 and rot[0][4] == PERSO + 0x144, rot
        assert m.read(NODE + 0x9C, 4) == PERSO + 0x144
        rows.append("aim\t" + "\t".join("%08x" % v for v in (f32(a), f32(b), f32(z), f32(x), f32(y), f32(dt), m.read(PERSO + 0x1B0, 4), m.read(PERSO + 0x1B4, 4), rot[0][1], rot[0][2], rot[0][3])))

    # --- Step 8: angles toward the target ------------------------------------------------------------------------------------------------------------------------
    looks = [  # a recorded in-game case (rounded), then arbitrary and degenerate cases
        ([0.9759, -0.1636, -0.1374, 0.2132, 0.8214, 0.5282, 0.0263, -0.5450, 0.8365], (7951.3174, 1016.3488, -867.9240), (7957.8452, 1021.0636, -1075.3685)),
        ([-0.8405, -0.0964, 0.5332, -0.3076, 0.8951, -0.3229, -0.4461, -0.4354, -0.7819], (7957.8057, 1022.0389, -1075.2776), (7951.3174, 1016.3488, -867.9240)),
        ([1, 0, 0, 0, 1, 0, 0, 0, 1], (0.0, 0.0, 0.0), (0.0, 0.0, 0.0)),
        ([1, 0, 0, 0, 1, 0, 0, 0, 1], (10.0, 5.0, 3.0), (10.0, -20.0, 3.0)),
        ([0, 0, 1, 0, 1, 0, -1, 0, 0], (-5.0, 0.0, 2.0), (100.0, 0.0, 2.0)),
    ]
    for _ in range(400):
        mat = euler_matrix(rnd(rng, -math.pi, math.pi), rnd(rng, -math.pi, math.pi), rnd(rng, -math.pi, math.pi))
        head = (rnd(rng, -12000.0, 12000.0), rnd(rng, -2000.0, 2000.0), rnd(rng, -12000.0, 12000.0))
        spread = [0.5, 30.0, 300.0, 3000.0][rng.next() % 4]
        target = (head[0] + rnd(rng, -spread, spread), head[1] + rnd(rng, -spread, spread) / 4, head[2] + rnd(rng, -spread, spread))
        looks.append((mat, head, target))
    for mat, head, target in looks:
        m.mem.clear()
        m.write(PERSO + 0x10, NODE, 4)
        m.write(TARGET + 0x10, TARGET_NODE, 4)
        for k in range(9):
            m.write(NODE + 0x5C + 4 * k, f32(mat[k]), 4)
        for k in range(3):
            m.write(NODE + 0x2C + 4 * k, f32(head[k]), 4)
            m.write(TARGET_NODE + 0x2C + 4 * k, f32(target[k]), 4)
        m.reg.update({"esi": PERSO, "edi": TARGET, "ebx": 0, "esp": STACK_TOP - 0x200, "ebp": 0})
        m.st.clear()
        seen.clear()
        m.hooks[SET_HEAD_AIM] = head_aim_hook
        m.eip = LOOK_START
        for _ in range(10000):
            if m.eip == LOOK_END:
                break
            if m.eip in m.hooks:
                m.hooks[m.eip](m)
                continue
            m.step()
        else:
            raise RuntimeError("head aim: step 8 does not finish")
        del m.hooks[SET_HEAD_AIM]
        aim = [s for s in seen if s[0] == "aim"]
        assert len(aim) == 1 and aim[0][1] == PERSO, aim
        rows.append("look\t" + "\t".join("%08x" % f32(v) for v in list(mat) + list(head) + list(target)) + "\t%08x\t%08x" % (aim[0][2], aim[0][3]))

    # --- UpdateCutsceneSequence ----------------------------------------------------------------------------------------------------------------------------------
    screens = [(640, 480), (800, 600), (1280, 720), (320, 240), (1024, 768), (1920, 1080), (321, 199)]
    images = [(386, 290), (640, 480), (641, 480), (640, 481), (1000, 300), (300, 1000), (2000, 1500), (1, 1), (4096, 3), (777, 777)]
    for sw, sh in screens:
        for w, h in images:
            for present in (0, 1):
                m.mem.clear()
                m.write(RESOLUTION, sw | sh << 16, 4)
                m.write(IMAGE, 0x20000000, 4)
                m.write(KEYS, 0, 4)
                slot_present[0] = present
                surface[:] = [w, h]
                seen.clear()
                m.run(CUTSCENE, [PERSO])
                blit = [s for s in seen if s[0] == "blit"]
                assert len(blit) == 1 and blit[0][2] == 0x20000000, seen
                rows.append("rect\t%d\t%d\t%d\t%d\t%s\t%d\t%d" % (w, h, sw, sh, ",".join("%d" % Machine.sign(v, 32) for v in blit[0][1]), blit[0][3], blit[0][4]))
    for prev in (1, 0, 2, 9, 10, 16):
        for keys in (0, 1, 0x40):
            for present in (0, 1):
                m.mem.clear()
                m.write(RESOLUTION, 640 | 480 << 16, 4)
                m.write(IMAGE, 0x20000000, 4)
                m.write(KEYS, keys, 4)
                m.write(MASK, 0x203F, 4)
                m.write(GAME_ACTIVE, 0, 1)
                m.write(PERSO + 0x18C, 2, 4)
                m.write(PERSO + 0x194, 10, 4)
                m.write(PERSO + 0x198, prev, 4)
                slot_present[0] = present
                surface[:] = [386, 290]
                seen.clear()
                m.run(CUTSCENE, [PERSO])
                calls = ";".join(s[0] + ("(" + ",".join("%x" % v for v in s[1:]) + ")" if s[0] not in ("blit",) else "") for s in seen if s[0] != "FindPoolSlotById")
                rows.append("end\t%d\t%x\t%d\t%d\t%d\t%x\t%d\t%s" % (prev, keys, present, m.read(PERSO + 0x194, 4), m.read(GAME_ACTIVE, 1), m.read(MASK, 4), m.read(PERSO + 0x198, 4), calls))

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# aim: X Y Z input X input Y dt -> X Y, BuildRotationMatrix angles (bits) | look: matrix (9), head (3), target (3) -> angles | rect: w h W H -> record, flag, priority"
                " | end: previous state, keys, screen 0x1F -> state, g_bGameActive, mask, +0x198, calls\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} lines written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
