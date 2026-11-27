#!/usr/bin/env python3
"""Generates tests/data/hud_draw_golden.tsv by RUNNING the HUD drawing machine code: `DrawHudGauge` (0x4480d0, vertical
gauge), `DrawHudBar` (0x447b10) in mode 1 (horizontal swim time bar), `DrawHudPanels` (0x447000, the six stat panels, with
`ConfigureTextRenderer`) and `LoadHudResources` (0x4490d0, panel strings from `IAM\\SNEAK`), over several resolutions,
with and without swimming (reduced viewport), all useful percentages and missing images.

Environment: fonts, `DrawTextString` (hook recording the call), `Queue2DQuadCommand` and `QueueSurfaceBlitCommand` (hooks
recording the command, as in `gen_ui_draw_golden.py`). The output holds only 64-bit FNV-1a fingerprints of the queued
commands, text calls and panel strings; `tests/test_hud_draw.cpp` replays the cases.

Usage:
    python3 tools/gen_hud_draw_golden.py --game-dir <game dir>
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
import gen_text_layout_golden as tl  # noqa: E402
import gen_ui_draw_golden as dg  # noqa: E402
import gen_ui_text_golden as ut  # noqa: E402
from gen_ui_text_golden import fnv1a  # noqa: E402

DRAW_GAUGE = 0x4480D0
DRAW_BAR = 0x447B10
DRAW_PANELS = 0x447000
LOAD_RESOURCES = 0x4490D0
LOAD_IMAGE, SURFACE_DESC, LOAD_FILE, ELAPSED = 0x428A20, 0x4289D0, 0x411940, 0x412100

G_PLAYER = 0x930724
G_VIEW_LEFT, G_Y_OFFSET, G_VIEW_RIGHT, G_SCREEN_HEIGHT = 0x90DFF0, 0x90DFF4, 0x90DFF8, 0x90DFFC
G_GAUGE_WIDTH, G_FILL_WIDTH, G_SURFACE0, G_SURFACE1, G_BAR_OFFSET = 0x530C98, 0x530C9C, 0x530CA0, 0x530CA4, 0x530CA8
G_STATS, G_STRING_INDEX, G_PANEL_STRINGS, G_STRING_ARRAY = 0x530CB0, 0x530CB4, 0x530CC8, 0x531038
G_GAUGE_IMAGE, G_BAR_COUNTER = 0x53104C, 0x531050
PERSO = 0x7E600000
SWIMMING = 0xE
SURFACE = [0x7F000001, 0x7F000002, 0x7F000003]  # jauge1, jauge2, jaugeg: ids returned by the hooks (the engine uses its own)
STRINGS_BASE = 0x7E900000


def bmp_size(path):
    with open(path, "rb") as f:
        head = f.read(26)
    return struct.unpack_from("<i", head, 18)[0], abs(struct.unpack_from("<i", head, 22)[0])


def find(directory, name):
    """`directory`/`name` with every component of `name` matched regardless of case, like the game under Windows."""
    for part in name.replace("\\", "/").split("/"):
        names = {n.lower(): n for n in os.listdir(directory)}
        directory = os.path.join(directory, names[part.lower()])
    return directory


def cstring(m, address):
    out = bytearray()
    while True:
        b = m.rd8(address + len(out))
        if b == 0:
            return bytes(out)
        out.append(b)


def load_resources(pe, game_dir):
    """Runs `LoadHudResources`: the `jauge1.bmp` size and the eleven strings (6 panel, 5 text array)."""
    m = Machine(pe)
    images = {}
    sneak = open(find(game_dir, "IAM/SNEAK"), "rb").read()
    counter = [0]

    def ret(mc):
        mc.eip = mc.pop()

    def load_image(mc):
        ret(mc)
        path = cstring(mc, mc.read(mc.reg["esp"], 4)).decode("latin1").replace("\\", "/")
        counter[0] += 1
        images[0x7F100000 + counter[0]] = bmp_size(find(game_dir, path))
        mc.reg["eax"] = 0x7F100000 + counter[0]

    def surface_desc(mc):
        ret(mc)
        out, surf = mc.read(mc.reg["esp"], 4), mc.read(mc.reg["esp"] + 4, 4)
        w, h = images[surf]
        mc.write(out, w, 4)
        mc.write(out + 4, h, 4)

    def load_file(mc):
        ret(mc)
        out = mc.read(mc.reg["esp"] + 4, 4)
        m.load(STRINGS_BASE, sneak)
        mc.write(out, len(sneak), 4)
        mc.reg["eax"] = STRINGS_BASE

    def elapsed(mc):
        ret(mc)
        mc.reg["eax"] = 0

    m.hooks[LOAD_IMAGE] = load_image
    m.hooks[SURFACE_DESC] = surface_desc
    m.hooks[LOAD_FILE] = load_file
    m.hooks[ELAPSED] = elapsed
    m.run(LOAD_RESOURCES, [])
    width, fill = m.read(G_GAUGE_WIDTH, 4), m.read(G_FILL_WIDTH, 4)
    texts = [cstring(m, m.read(G_PANEL_STRINGS + 4 * i, 4)) for i in range(6)]
    array = [cstring(m, m.read(G_STRING_ARRAY + 4 * i, 4)) for i in range(5)]
    return width, fill, texts, array


def event_stream(events):
    return b"".join(events)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "hud_draw_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    width, fill, texts, array = load_resources(pe, args.game_dir)

    rows = []
    n = 0
    # Strings: fingerprint only (game text is not copied).
    for kind, group in (("S", texts), ("A", array)):
        for i, t in enumerate(group):
            rows.append("\t".join(map(str, [kind, i, "%016x" % fnv1a(t), len(t)])))

    screens = [(640, 480), (960, 720), (1280, 720), (800, 600), (320, 240)]
    rng = ut.Lcg(20261014)

    def machine(w, h, swim, view, gw, gfw, mask, bar_offset, counter):
        calls, events = [], []
        state = {"width": w, "height": h, "windowed": False}
        m = dg.build(pe, args.game_dir, calls, state, events, [1, 1, 1], None, [])
        m.write(tl.G_RES, w | (h << 16), 4)
        m.write(ut.G_MAXW, 0, 4)
        m.write(G_PLAYER, PERSO if swim else 0, 4)
        m.write(PERSO + 0x194, SWIMMING if swim else 0, 4)
        vl, vr, vh, vyo = view
        m.write(G_VIEW_LEFT, vl, 4)
        m.write(G_VIEW_RIGHT, vr, 4)
        m.write(G_SCREEN_HEIGHT, vh, 4)
        m.write(G_Y_OFFSET, vyo, 4)
        m.write(G_GAUGE_WIDTH, gw, 4)
        m.write(G_FILL_WIDTH, gfw, 4)
        m.write(G_SURFACE0, SURFACE[0] if mask & 1 else 0, 4)
        m.write(G_SURFACE1, SURFACE[1] if mask & 2 else 0, 4)
        m.write(G_GAUGE_IMAGE, SURFACE[2] if mask & 4 else 0, 4)
        m.write(G_BAR_OFFSET, bar_offset, 4)
        m.write(G_BAR_COUNTER, counter, 4)
        return m, calls, events

    def text_stream(calls):
        text = bytearray()
        for x, y, r, g, b, font, prio, t in calls:
            if t:
                text += struct.pack("<iiBBBxiI", x, y, r, g, b, font, prio) + t + b"\0"
        return bytes(text)

    def view_for(w, h, swim):
        if not swim:
            return (0, w, h, 0)
        return (rng.next() % 120, w // 2 + rng.next() % (w // 2 + 1), h // 2 + rng.next() % (h // 2 + 1), rng.next() % 60)

    def add(kind, w, h, swim, view, gw, gfw, mask, bar_offset, counter, a, b, index, stats, m, calls, events, ret):
        nonlocal n
        n += 1
        text = text_stream(calls)
        rows.append("\t".join(map(str, [kind, n, w, h, int(swim), *view, gw, gfw, mask, bar_offset, counter, a, b, index, *stats, "%016x" % fnv1a(event_stream(events)), len(events),
                                        "%016x" % fnv1a(text), len(text), ret])))

    # Vertical gauge: each resolution, swimming or not, both sides, percentages, images present or not.
    for w, h in screens:
        for swim in (False, True):
            for side in (0, 1):
                for percent in (0, 1, 7, 33, 50, 64, 99, 100):
                    for mask in (7, 0, 1, 2):
                        if mask != 7 and percent not in (0, 50, 100):
                            continue
                        view = view_for(w, h, swim)
                        gw, gfw = (width, fill) if mask != 2 else (rng.next() % 50 + 40, rng.next() % 300 + 100)
                        bar_offset = rng.next() % (gw - 3)
                        m, calls, events = machine(w, h, swim, view, gw, gfw, mask, bar_offset, 0)
                        ret = m.run(DRAW_GAUGE, [percent, side])
                        add("G", w, h, swim, view, gw, gfw, mask, bar_offset, 0, percent, side, 0, [0] * 6, m, calls, events, Machine.sign(ret, 32))

    # Swim time bar: `DrawHudBar(value, 1000, side, 1)`.
    for w, h in screens:
        for swim in (True, False):
            for value in (-5, 0, 1, 250, 777, 999, 1000, 1500):
                for mask in (7, 3, 0):
                    if mask != 7 and value not in (0, 500 if False else 250):
                        continue
                    view = view_for(w, h, swim)
                    counter = rng.next() % 5000
                    m, calls, events = machine(w, h, swim, view, width, fill, mask, 0, counter)
                    m.run(DRAW_BAR, [value, 1000, 0, 1])
                    add("T", w, h, swim, view, width, fill, mask, 0, counter, value, 1000, 0, [0] * 6, m, calls, events, m.read(G_BAR_OFFSET, 4))

    # Stat panels: values 0 to 200, text index, swimming; strings come from `LoadHudResources`.
    for w, h in screens:
        for swim in (False, True):
            for variant in range(6):
                view = view_for(w, h, swim)
                stats = [rng.next() % 201 for _ in range(6)]
                if variant == 0:
                    stats = [0, 0, 0, 0, 0, 0]
                elif variant == 1:
                    stats = [200, 4, 200, 200, 200, 200]
                index = variant % 5
                stats[1] = index
                bar_offset = rng.next() % (width - 3)
                mask = 7 if variant != 5 else 0
                m, calls, events = machine(w, h, swim, view, width, fill, mask, bar_offset, 0)
                for i, t in enumerate(texts):
                    m.load(STRINGS_BASE + 0x10000 + 0x400 * i, t + b"\0")
                    m.write(G_PANEL_STRINGS + 4 * i, STRINGS_BASE + 0x10000 + 0x400 * i, 4)
                for i, t in enumerate(array):
                    m.load(STRINGS_BASE + 0x20000 + 0x400 * i, t + b"\0")
                    m.write(G_STRING_ARRAY + 4 * i, STRINGS_BASE + 0x20000 + 0x400 * i, 4)
                for i, s in enumerate(stats):
                    m.write(G_STATS + 4 * i, s, 4)
                m.write(G_STRING_INDEX, index, 4)
                m.run(DRAW_PANELS, [])
                add("P", w, h, swim, view, width, fill, mask, bar_offset, 0, 0, 0, index, stats, m, calls, events, 0)

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# S/A: panel / array string (index, fingerprint, length); G/T/P: gauge, swim bar, panels: id, width, height, swimming, viewport (left, right, height, y offset), "
                "image width, image height, images present (1 jauge1, 2 jauge2, 4 jaugeg), texture offset, counter, a, b, text index, six stats, "
                "fnv1a64(commands), command count, fnv1a64(text calls), text bytes, return (gauge level, or bar offset)\n")
        f.write("# jauge1.bmp size: %d x %d\n" % (width, fill))
        f.write("\n".join(rows) + "\n")
    print(f"Wrote {len(rows)} rows to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
