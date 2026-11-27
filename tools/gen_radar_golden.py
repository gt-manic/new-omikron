#!/usr/bin/env python3
"""Generates tests/data/radar_golden.tsv by EXECUTING the machine code of `Runtime.exe`'s shoot-screen radar: `RenderRadarMap`
(0x42f000) (with `ComposeEulerMatrix`, `TransformLocalPoint`, `ComputeObjectScreenPos`, `ClipAndQueue2DLine`,
`QueueClippedColorQuad` and `_ftol`, executed too) on the REAL `RADAR\\*.WRE` maps of the installation (whole, or a sample of
their segments), with a synthetic player, scene projection, clip rectangle, scale, distance, characters and "has fired" marks.

Hooks: `GetPersoByIndex` (0x41c330), `GetPersoSceneState` (0x41bdd0), `GetPersoPosition` (0x41c270) (the synthetic array),
`Queue2DLineCommand` (0x428430) and `Queue2DQuadCommand` (0x4285e0) (record the command). The file keeps only the inputs and
64-bit FNV-1a fingerprints of the commands and marks. `tests/test_radar.cpp` replays the cases with the port.

Usage:
    python3 tools/gen_radar_golden.py --game-dir <installation>
"""

import argparse
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
from gen_ui_text_golden import fnv1a, Lcg  # noqa: E402

RENDER = 0x42F000
PERSO_BY_INDEX, SCENE_STATE, PERSO_POSITION = 0x41C330, 0x41BDD0, 0x41C270
QUEUE_LINE, QUEUE_QUAD, FTOL = 0x428430, 0x4285E0, 0x4115A0
G_ENABLED, G_FILE, G_SCALE, G_DISTANCE = 0x4EB8C8, 0x4EB8C4, 0x90E0B4, 0x4C4134
G_CLIP_LEFT, G_CLIP_TOP, G_CLIP_RIGHT, G_CLIP_BOTTOM = 0x90E0C4, 0x90E0BC, 0x90E0C0, 0x90E0B8
G_PLAYER, G_SCENE, MARKS = 0x930724, 0x93076C, 0x4EB678
FILE, PERSOS, SCENE = 0x7E000000, 0x7E100000, 0x7E200000
# The maps `LoadRadarMap` loads (no entry names the others) and their scale.
MAPS = [("SOUKT.WRE", 472.44095), ("smarket1.wre", 492.12598), ("SOUKDOCK.WRE", 492.12598), ("HAMES.WRE", 452.75592), ("Archiv03.wre", 440.9449),
        ("Archiv05.wre", 440.9449), ("TETRADOU.WRE", 492.12598), ("TETRA2.WRE", 492.12598), ("TETRA3.WRE", 492.12598)]
SCREENS = [(640, 480), (800, 600), (1024, 768), (1280, 720), (1344, 1008), (320, 240)]


def sx(v):
    return Machine.sign(v, 32)


def f32(v):
    return struct.unpack("<f", struct.pack("<f", v))[0]


def f32_bits(v):
    return struct.unpack("<I", struct.pack("<f", v))[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "radar_golden.tsv"))
    ap.add_argument("--cases", type=int, default=240)
    ap.add_argument("--dump", type=int, default=-1, help="print the commands of this case")
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    files = {}
    for name, _ in MAPS:
        with open(os.path.join(args.game_dir, "RADAR", name), "rb") as f:
            files[name] = f.read()

    rng = Lcg(20102026)

    def rf(lo, hi):
        return f32(lo + (hi - lo) * (rng.next() % 32768) / 32767.0)

    rows = []
    for n in range(args.cases):
        map_index = rng.next() % len(MAPS)
        name, scale = MAPS[map_index]
        data = files[name]
        vcount, scount = struct.unpack_from("<II", data, 0)
        verts = [struct.unpack_from("<3f", data, 8 + 12 * i) for i in range(vcount)]
        segs = [struct.unpack_from("<2H", data, 8 + 12 * vcount + 4 * i) for i in range(scount)]
        full = n < len(MAPS) and n % 3 == 0  # a few whole maps, the rest samples of 40 segments
        # Player near a map vertex (the .WRE stores -Y: the player height is the opposite), any heading.
        anchor = verts[rng.next() % vcount]
        if full:
            chosen = list(range(scount))
        else:  # the 30 segments nearest the player and 10 random ones
            near = sorted(range(scount), key=lambda i: (verts[segs[i][0]][0] - anchor[0]) ** 2 + (verts[segs[i][0]][2] - anchor[2]) ** 2)
            chosen = near[:30] + [rng.next() % scount for _ in range(10)]
        sub_segs = [segs[i] for i in chosen]
        blob = struct.pack("<II", vcount, len(sub_segs)) + b"".join(struct.pack("<3f", *v) for v in verts) + b"".join(struct.pack("<2H", *s) for s in sub_segs)
        player = (f32(anchor[0] + rf(-600, 600)), f32(-anchor[1] + rf(-200, 200)), f32(anchor[2] + rf(-600, 600)))
        yaw = rf(-720, 720)
        w, h = SCREENS[rng.next() % len(SCREENS)]
        kind = rng.next() % 3
        element = [(0x1C8, 8, 0xAE, 0x83), (0x1C2, 8, 0xB4, 0xB4), (rng.next() % 600, rng.next() % 440, rng.next() % 300, rng.next() % 300)][kind]
        cl = element[0] * w // 640
        ct = element[1] * h // 480
        cr = element[2] * w // 640 + cl
        cb = element[3] * h // 480 + ct
        distance = [f32(275.59055), f32(354.33072), f32(236.22047), rf(0, 800)][rng.next() % 4]
        scale_value = f32(scale) if rng.next() % 4 else rf(100, 900)
        fov = rf(30, 110)
        scale_x = f32((w / 2) / math.tan(math.radians(fov) / 2))
        scale_y = f32((h / 2 * 4 / 3) / math.tan(math.radians(fov) / 2))
        persos = []
        for i in range(100):
            r = rng.next() % 10
            state_byte = [2, 2, 2, 1, 0][rng.next() % 5] if r < 6 else 0
            st = [0, 3, 3, 1, 2, 4][rng.next() % 6]
            pos = (f32(player[0] + rf(-1500, 1500)), f32(player[1] + rf(-500, 500)), f32(player[2] + rf(-1500, 1500)))
            persos.append((state_byte, st, pos))
        player_slot = rng.next() % 100
        marks = [1 if rng.next() % 5 == 0 else 0 for _ in range(100)]
        enabled = 0 if rng.next() % 25 == 0 else 1

        m = Machine(pe)
        events = []

        def ret(mc):
            mc.eip = mc.pop()

        def perso_by_index(mc):
            ret(mc)
            mc.reg["eax"] = PERSOS + sx(mc.read(mc.reg["esp"], 4)) * 0x520

        def scene_state(mc):
            ret(mc)
            mc.reg["eax"] = persos[sx(mc.read(mc.reg["esp"], 4))][0]

        def perso_position(mc):
            ret(mc)
            i, out = sx(mc.read(mc.reg["esp"], 4)), mc.read(mc.reg["esp"] + 4, 4)
            for k in range(3):
                mc.write(out + 4 * k, f32_bits(persos[i][2][k]), 4)
            mc.write(out + 12, 0, 4)

        def line(mc):
            ret(mc)
            base = mc.reg["esp"]
            ptr, flags, prio = mc.read(base, 4), mc.read(base + 4, 4), sx(mc.read(base + 8, 4))
            rec = [mc.read(ptr + 4 * i, 4) for i in range(6)]
            events.append(struct.pack("<c2iI2iIIi", b"L", sx(rec[0]), sx(rec[1]), rec[2], sx(rec[3]), sx(rec[4]), rec[5], flags, prio))
            mc.reg["eax"] = 1

        def quad(mc):
            ret(mc)
            base = mc.reg["esp"]
            ptr, flags, prio = mc.read(base, 4), mc.read(base + 4, 4), sx(mc.read(base + 8, 4))
            rec = [mc.read(ptr + 4 * i, 4) for i in range(12)]
            events.append(struct.pack("<c8iIIi", b"Q", sx(rec[0]), sx(rec[1]), sx(rec[3]), sx(rec[4]), sx(rec[6]), sx(rec[7]), sx(rec[9]), sx(rec[10]), rec[2], flags, prio))
            mc.reg["eax"] = 1

        def ftol(mc):  # MSVCRT `_ftol` (thunk 0x4115a0 jumps into the DLL): truncating 64-bit `FISTP`, low word in EAX
            v = mc.st.pop()
            mc.reg["eax"] = (int(v) & 0xFFFFFFFF) if math.isfinite(v) and abs(v) < 2.0 ** 63 else 0
            ret(mc)

        m.hooks[FTOL] = ftol
        m.hooks[PERSO_BY_INDEX], m.hooks[SCENE_STATE], m.hooks[PERSO_POSITION] = perso_by_index, scene_state, perso_position
        m.hooks[QUEUE_LINE], m.hooks[QUEUE_QUAD] = line, quad

        m.load(FILE, blob)
        m.write(G_ENABLED, enabled, 4)
        m.write(G_FILE, FILE, 4)
        m.write(G_SCALE, f32_bits(scale_value), 4)
        m.write(G_DISTANCE, f32_bits(distance), 4)
        m.write(G_CLIP_LEFT, cl & 0xFFFFFFFF, 4)
        m.write(G_CLIP_TOP, ct & 0xFFFFFFFF, 4)
        m.write(G_CLIP_RIGHT, cr & 0xFFFFFFFF, 4)
        m.write(G_CLIP_BOTTOM, cb & 0xFFFFFFFF, 4)
        player_ptr = PERSOS + player_slot * 0x520
        m.write(G_PLAYER, player_ptr, 4)
        for k in range(3):
            m.write(player_ptr + 0xF4 + 4 * k, f32_bits(player[k]), 4)
        m.write(player_ptr + 0x1A4, f32_bits(yaw), 4)
        for i, (_, st, _) in enumerate(persos):
            if i != player_slot:
                m.write(PERSOS + i * 0x520 + 0x194, st, 4)
        m.write(G_SCENE, SCENE, 4)
        m.write(SCENE + 0xE4, f32_bits(scale_x), 4)
        m.write(SCENE + 0xE8, f32_bits(scale_y), 4)
        m.write(SCENE + 0x19C, w, 2)
        m.write(SCENE + 0x19E, h, 2)
        for i in range(100):
            m.write(MARKS + 4 * i, marks[i], 4)
        m.run(RENDER, [], max_steps=50_000_000)
        out_marks = struct.pack("<100I", *[m.read(MARKS + 4 * i, 4) for i in range(100)])
        if n == args.dump:
            for e in events:
                print(e[:1], struct.unpack("<" + ("2iI2iIIi" if e[:1] == b"L" else "8iIIi"), e[1:]))
        persos_field = ";".join("%d,%d,%d,%d,%d" % (s, st, f32_bits(p[0]), f32_bits(p[1]), f32_bits(p[2])) for s, st, p in persos)
        rows.append("\t".join(map(str, [n, map_index, ",".join(str(i) for i in chosen) if not full else "*", enabled, f32_bits(scale_value), f32_bits(distance), cl, ct, cr, cb,
                                       f32_bits(player[0]), f32_bits(player[1]), f32_bits(player[2]), f32_bits(yaw), f32_bits(scale_x), f32_bits(scale_y), w, h,
                                       player_slot, "".join(str(b) for b in marks), persos_field,
                                       "%016x" % fnv1a(b"".join(events)), len(events), "%016x" % fnv1a(out_marks)])))
        print(f"case {n}: {len(events)} commands", file=sys.stderr)

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# case, map (index in the list of nine), kept segments (*: all), enabled, scale and distance bits, clip left top right bottom, player X Y Z and heading bits, scene X Y scale bits, "
                "window width height, player slot, marks, characters (scene state, state, X Y Z bits), fnv1a64(commands), count, fnv1a64(marks after)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
