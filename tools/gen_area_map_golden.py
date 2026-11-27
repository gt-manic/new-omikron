#!/usr/bin/env python3
"""Generates tests/data/area_map_golden.tsv by running the `Runtime.exe` machine code of the slider map (the Sneak
background image page):

  M  `DrawAreaLocationOverlay` (0x49e6f0, with `DrawCameraConeIndicator` (0x49e5b0), `PackColorRGBA`,
     `BuildUiElementRenderParams`, `ConfigureTextRenderer`, `ScaleWidth/HeightToScreen`) on the real element 0x4decc0
     and the real tables (0x4df1f8: cities, 0x4df2c8: places), with a synthetic player (position, heading), timer 2,
     screen, element box and destinations (labels that do or do not start with the city name, table places or
     shortkeys at integer positions).
  B  `BlitUiElementSurface` (0x477ca0) on element 0x4dec78 (a surface of any size).

Hooks as in `gen_ui_screens_golden.py`, plus `Queue2DPolygonCommand` (records the triangle: three vertices, the first
color (the other two are read only with the Gouraud flag), flags, priority), `QueueSurfaceBlitCommand`,
`CountVisibleObjects`, `GetObjectNameCopy`, `SwitchSceneArea` (the shortkey: three ints), `FetchCharacterStatPointer` and
`strstr`. The output keeps only the synthetic inputs and FNV-1a 64 hashes of commands and text.
`tests/test_area_map.cpp` replays the cases.

Usage:
    python3 tools/gen_area_map_golden.py --game-dir <install>
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
import gen_text_layout_golden as tl  # noqa: E402
import gen_ui_text_golden as ut  # noqa: E402
import gen_ui_draw_golden as dg  # noqa: E402
import gen_ui_screens_golden as sg  # noqa: E402
from gen_ui_text_golden import fnv1a, Lcg  # noqa: E402

OVERLAY, BLIT_ELEMENT = 0x4DECC0, 0x4DEC78
OVERLAY_FN, BLIT_FN = 0x49E6F0, 0x477CA0
POLYGON, SURFACE_BLIT, STRSTR = 0x428560, 0x4287A0, 0x4BBBD0
COUNT_VISIBLE, OBJECT_NAME, SWITCH_AREA, STAT_POINTER = 0x40E8E0, 0x42B220, 0x40E630, 0x42B1F0
G_PLAYER = 0x930724
PLAYER, SHORTKEYS, NAME_TEXT = 0x7EA00000, 0x7EB00000, 0x7EC00000
ZONES = 0x4DF1F8
SCREENS = [(1280, 720), (640, 480), (960, 720), (800, 600), (320, 240)]
PLAYER_NAMES = [b"KAY'L", b"Ahriman", b"A long long character name that wraps in the box"]


def sx(v):
    return Machine.sign(v, 32)


def f32_bits(v):
    return struct.unpack("<I", struct.pack("<f", v))[0]


def bits_f32(b):
    return struct.unpack("<f", struct.pack("<I", b))[0]


def cstr(m, a):
    out = bytearray()
    while m.rd8(a + len(out)):
        out.append(m.rd8(a + len(out)))
    return bytes(out)


def text_of(calls):
    out = bytearray()
    for x, y, r, g, b, font, prio, t in calls:
        if t:
            out += struct.pack("<iiBBBxiI", x, y, r, g, b, font, prio) + t + b"\0"
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "area_map_golden.tsv"))
    ap.add_argument("--dump", type=int, default=-1, help="print the triangles and text calls of this map case")
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    zones = []
    for i in range(4):
        e = pe.read(ZONES + i * 0x34, 0x34)
        zones.append((struct.unpack("<i", e[:4])[0], e[4:0x24].split(b"\0")[0], struct.unpack("<4f", e[0x24:0x34])))
    places = []
    for i in range(15):
        e = pe.read(0x4DF2C8 + i * 0x2C, 0x2C)
        places.append(e[:0x20].split(b"\0")[0])

    rng = Lcg(15102026)
    rows = []

    def build(w, h, events, dest, name_index):
        calls = []
        m = sg.build(pe, args.game_dir, calls, {"width": w, "height": h, "windowed": False}, events)

        def polygon(mc):
            mc.eip = mc.pop()
            base = mc.reg["esp"]
            ptr, flags, prio = mc.read(base, 4), mc.read(base + 4, 4), sx(mc.read(base + 8, 4))
            if prio < 0 or prio >= 16:
                mc.reg["eax"] = 0
                return
            v = [(sx(mc.read(ptr + 12 * k, 4)), sx(mc.read(ptr + 12 * k + 4, 4)), mc.read(ptr + 12 * k + 8, 4)) for k in range(3)]
            gouraud = flags & 8
            events.append(struct.pack("<c6iIIIIi", b"P", v[0][0], v[0][1], v[1][0], v[1][1], v[2][0], v[2][1], v[0][2], v[1][2] if gouraud else 0, v[2][2] if gouraud else 0, flags, prio))
            mc.reg["eax"] = 1

        def surface_blit(mc):  # `QueueSurfaceBlitCommand`: as in `gen_ui_draw_golden`
            mc.eip = mc.pop()
            base = mc.reg["esp"]
            ptr, image, flags, prio = mc.read(base, 4), mc.read(base + 4, 4), mc.read(base + 8, 4), sx(mc.read(base + 12, 4))
            rec = [sx(mc.read(ptr + 4 * i, 4)) for i in range(12)]
            if prio < 0 or prio >= 16 or not (rec[3] > rec[0] and rec[4] > rec[1] and rec[6] < rec[9]):
                mc.reg["eax"] = 0
                return
            events.append(struct.pack("<c8iIIi", b"B", rec[0], rec[1], rec[3], rec[4], rec[6], rec[7], rec[9], rec[10], image, flags, prio))
            mc.reg["eax"] = 1

        def strstr(mc):
            mc.eip = mc.pop()
            a, b = mc.read(mc.reg["esp"], 4), mc.read(mc.reg["esp"] + 4, 4)
            hay, needle = cstr(mc, a), cstr(mc, b)
            at = hay.find(needle)
            mc.reg["eax"] = 0 if at < 0 else a + at

        def count(mc):
            mc.eip = mc.pop()
            mc.reg["eax"] = len(dest)

        def object_name(mc):
            mc.eip = mc.pop()
            rank, buf = sx(mc.read(mc.reg["esp"], 4)), mc.read(mc.reg["esp"] + 4, 4)
            for i, b in enumerate(dest[rank][0] + b"\0"):
                mc.wr8(buf + i, b)

        def switch_area(mc):
            mc.eip = mc.pop()
            rank = sx(mc.read(mc.reg["esp"], 4))
            pos = dest[rank][1]
            if pos is None:
                mc.reg["eax"] = 0
                return
            mc.write(SHORTKEYS + 16 * rank, pos[0] & 0xFFFFFFFF, 4)
            mc.write(SHORTKEYS + 16 * rank + 8, pos[1] & 0xFFFFFFFF, 4)
            mc.reg["eax"] = SHORTKEYS + 16 * rank

        def stat_pointer(mc):
            mc.eip = mc.pop()
            assert mc.read(mc.reg["esp"], 4) == 6
            mc.load(NAME_TEXT, PLAYER_NAMES[name_index] + b"\0")
            mc.reg["eax"] = NAME_TEXT

        for a, hook in ((POLYGON, polygon), (SURFACE_BLIT, surface_blit), (STRSTR, strstr), (COUNT_VISIBLE, count), (OBJECT_NAME, object_name), (SWITCH_AREA, switch_area), (STAT_POINTER, stat_pointer)):
            m.hooks[a] = hook
        return m, calls

    def setup(m, w, h, timer2):
        m.write(tl.G_RES, w | (h << 16), 4)
        m.write(dg.TIMER_BASE + 1 * 0x28 + 0x18, rng.next() & 1, 4)
        m.write(dg.TIMER_BASE + 2 * 0x28 + 0x18, timer2, 4)
        m.write(ut.G_MAXW, 0, 4)
        m.write(ut.INSTANCE + 0x1C, 0x4DF190, 4)

    def label_of(zone_name, place, kind):
        city = zone_name.decode().title().encode()
        if kind == 0:
            return city + b" - " + place
        if kind == 1:
            return city + b": " + place
        if kind == 2:
            return zone_name.lower() + b" - " + place  # case does not matter: `_strupr`
        if kind == 3:
            return zone_name[:3] + b" - " + place  # shorter than the city name
        if kind == 4:
            return b"Jaunpur - " + place if zone_name != b"JAUNPUR" else b"Qalisar - " + place
        if kind == 5:
            return zone_name  # the name alone
        return city + b" - " + place

    # --- DrawAreaLocationOverlay ---
    for n in range(500):
        w, h = SCREENS[rng.next() % len(SCREENS)]
        events = []
        zone = rng.next() % 4 if rng.next() % 10 else -1 - rng.next() % 3
        zone_id, zone_name, (ox, oz, scx, scz) = zones[zone] if zone >= 0 else (zone, b"-", (0, 0, 1, 1))
        if zone < 0:
            zone_id = 7 + rng.next() % 3 if rng.next() & 1 else -1
        timer2 = [0, 0x2D, 0x80, 0xC8, 0xFF, rng.next() & 0xFF][rng.next() % 6]
        ex, ey, ew, eh = [(0, 0, 640, 480), (rng.next() % 100, rng.next() % 100, 200 + rng.next() % 440, 200 + rng.next() % 280)][rng.next() % 2]
        layer = [6, 6, 1, 15, 16, 0][rng.next() % 6]
        name_index = rng.next() % len(PLAYER_NAMES)
        # the player: around the city (up to 20 % off the map), heading drawn in [-720, 720]
        fx, fz = (rng.next() % 1400 - 200) / 1000.0, (rng.next() % 1400 - 200) / 1000.0
        px, pz = (ox + fx * scx, oz + fz * scz) if zone >= 0 else (1000.0, 2000.0)
        px, pz = bits_f32(f32_bits(px)), bits_f32(f32_bits(pz))
        yaw = bits_f32(f32_bits((rng.next() % 144000 - 72000) / 100.0))
        dest = []
        for _ in range(rng.next() % 7):
            kind = rng.next() % 7
            place = places[rng.next() % len(places)] if rng.next() % 2 else [b"Kay'l 's Apartment", b"Security HQ", b"Zone 24", b"A somewhat longer place name 123"][rng.next() % 4]
            if rng.next() % 5 == 0:
                place = place + b"\xe9"  # a non-ASCII byte
            pos = None if rng.next() % 6 == 0 else (rng.next() % 200000 - 100000, rng.next() % 200000 - 100000)
            if kind == 6:  # a 31-byte label
                dest.append((label_of(zone_name, place, 0)[:31], pos))
            else:
                dest.append((label_of(zone_name, place, kind)[:31], pos))
        m, calls = build(w, h, events, dest, name_index)
        setup(m, w, h, timer2)
        m.write(G_PLAYER, PLAYER, 4)
        m.write(PLAYER + 0xF4, f32_bits(px), 4)
        m.write(PLAYER + 0xFC, f32_bits(pz), 4)
        m.write(PLAYER + 0x1A4, f32_bits(yaw), 4)
        m.write(OVERLAY + 0, ex & 0xFFFF, 2)
        m.write(OVERLAY + 2, ey & 0xFFFF, 2)
        m.write(OVERLAY + 4, ew & 0xFFFF, 2)
        m.write(OVERLAY + 6, eh & 0xFFFF, 2)
        m.write(OVERLAY + 0xB, layer, 1)
        m.write(OVERLAY + 0x3C, zone_id & 0xFFFFFFFF, 4)
        m.run(OVERLAY_FN, [ut.INSTANCE, ut.PAGE, OVERLAY])
        if n == args.dump:
            for e in events:
                print("triangle", struct.unpack("<6iIIIIi", e[1:]))
            for c in calls:
                print("text", c)
        dest_field = ";".join("%s:%s" % (d[0].hex(), "-" if d[1] is None else "%d,%d" % d[1]) for d in dest) or "-"
        rows.append("\t".join(map(str, ["map", n, zone_id, ex, ey, ew, eh, layer, w, h, timer2, f32_bits(px), f32_bits(pz), f32_bits(yaw), name_index, dest_field,
                                       "%016x" % fnv1a(b"".join(events)), len(events), "%016x" % fnv1a(text_of(calls)), len(text_of(calls))])))

    # --- BlitUiElementSurface ---
    for n in range(120):
        w, h = SCREENS[rng.next() % len(SCREENS)]
        events = []
        m, calls = build(w, h, events, [], 0)
        setup(m, w, h, 0x80)
        ex, ey, ew, eh = [(0, 0, 640, 480), (rng.next() % 300 - 20, rng.next() % 300 - 20, rng.next() % 600, rng.next() % 480)][rng.next() % 2]
        layer = [6, 6, 1, 0, 16][rng.next() % 5]
        surface = [0, 0x7EF00000][rng.next() % 2]
        sw, sh = (rng.next() % 700 + 1, rng.next() % 500 + 1) if surface else (0, 0)
        m.surface_size[0], m.surface_size[1] = sw, sh
        page_x, page_y = rng.next() % 200 - 40, rng.next() % 200 - 40
        m.write(ut.PAGE + 0x54, page_x & 0xFFFF, 2)
        m.write(ut.PAGE + 0x56, page_y & 0xFFFF, 2)
        for off, v in ((0, ex), (2, ey), (4, ew), (6, eh)):
            m.write(BLIT_ELEMENT + off, v & 0xFFFF, 2)
        m.write(BLIT_ELEMENT + 0xB, layer, 1)
        m.write(BLIT_ELEMENT + 0x3C, surface, 4)
        m.run(BLIT_FN, [ut.INSTANCE, ut.PAGE, BLIT_ELEMENT])
        rows.append("\t".join(map(str, ["blit", n, ex, ey, ew, eh, layer, w, h, page_x, page_y, surface, sw, sh, "%016x" % fnv1a(b"".join(events)), len(events)])))

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# map: case, city id (+0x3c), element x, y, width, height, layer, screen width and height, timer 2, float bits of player X Z and heading, player name, destinations (hex label: shortkey x,z or -), fnv1a64(triangles), count, fnv1a64(text), bytes; blit: case, x, y, width, height, layer, screen width and height, page x and y, surface (0: none), surface width and height, fnv1a64(blits), count\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
