#!/usr/bin/env python3
"""Generates tests/data/ui_screens_golden.tsv by running the `Runtime.exe` machine code of the pre-draw hooks of the Sneak,
shop and Multiplan screens: `DrawSelectedListEntryQuad` (0x49c090), `DrawScenarTextElement` (0x477f60, with the real
`GetObjectType` scenario command), `RenderUiElementByType` (0x4780a0, 3D model and image stubbed), `DrawUiNoiseOverlay`
(0x477ed0, with the real `QueueUiNoiseOverlayCommand` (0x4286f0)), on the real `.data` elements, with synthetic object
lists, page states, screens, page positions and flag variants.

Hooks as in `gen_ui_hooks_golden.py`, plus `InsertRenderCommand` (records the noise). The output keeps only the synthetic
inputs and FNV-1a 64 hashes of commands and text calls; `tests/test_ui_screens.cpp` replays the cases.

Usage:
    python3 tools/gen_ui_screens_golden.py --game-dir <install> --ui-tables <ui_tables.cpp>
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
import gen_save_text_golden as st  # noqa: E402
import gen_ui_objects_golden as og  # noqa: E402
from gen_ui_text_golden import fnv1a, Lcg  # noqa: E402

INSERT = 0x4284B0
STUBS_RETURNING_MINUS_ONE = (0x42B2C0,)  # `ResolveActiveObjectRecord`
SELECT_ELEMENTS = [0x4DE440, 0x4DE488, 0x4DE4D0, 0x4DE518, 0x4DE560, 0x4DE5A8, 0x4DE5F0, 0x4DE638, 0x4DE680]
SCENAR_ELEMENTS = [0x4DEA98, 0x4E2B10]
TYPE_ELEMENTS = [0x4DE710, 0x4E57E0]
NOISE_ELEMENTS = [0x4DE1A8, 0x4DED08, 0x4E4090, 0x4E5850]
DESCRIPTION = 0x4E6720
SNEAK_LIST = 0x4DE6F0
HIGHLIGHT_MODE = 0x670BE0
HIGHLIGHT = (0x670BE4, 0x670BE8, 0x670BEC)
G_NOISE = {"render_count": 0x4E97B4, "render_pool": 0x4E97A8, "blit_count": 0x4E97B0, "blit_pool": 0x4E9780, "noise_pool": 0x4E9784, "noise_index": 0x4E97A4}
SCREENS = [(1280, 720), (640, 480), (960, 720), (800, 600), (320, 240)]


def sx(v):
    return Machine.sign(v, 32)


def build(pe, game_dir, calls, state, events, seed=None):
    m = dg.build(pe, game_dir, calls, state, events, [1, 1, 1], None, [])
    st.add_crt_hooks(m)
    m.hooks.pop(0x42B5E0, None)  # real `GetTimerSlot`: the `.data` timer table
    m.hooks.pop(dg.GET_TIMER_SLOT, None)

    def timer(mc):
        mc.eip = mc.pop()
        slot = sx(mc.read(mc.reg["esp"], 4))
        mc.reg["eax"] = dg.TIMER_BASE + slot * 0x28

    m.hooks[0x42B5E0] = timer
    for a in STUBS_RETURNING_MINUS_ONE:
        def minus_one(mc):
            mc.eip = mc.pop()
            mc.reg["eax"] = 0xFFFFFFFF
        m.hooks[a] = minus_one

    def insert(mc):
        mc.eip = mc.pop()
        base = mc.reg["esp"]
        rec, prio = mc.read(base + 4, 4), sx(mc.read(base + 8, 4))
        events.append(struct.pack("<c5i", b"N", prio, *[sx(mc.read(rec + 4 * i, 4)) for i in (0, 1, 3, 4)]))
        mc.reg["eax"] = 1

    m.hooks[INSERT] = insert

    def surface_desc(mc):  # `GetSurfaceDesc(out, surface)`: {width, height} of the synthetic surface
        mc.eip = mc.pop()
        out = mc.read(mc.reg["esp"], 4)
        mc.write(out, surface_size[0], 4)
        mc.write(out + 4, surface_size[1], 4)

    surface_size = [0, 0]
    m.surface_size = surface_size
    m.hooks[0x4289D0] = surface_desc

    def line(mc):
        mc.eip = mc.pop()
        base = mc.reg["esp"]
        ptr, flags, prio = mc.read(base, 4), mc.read(base + 4, 4), sx(mc.read(base + 8, 4))
        if prio < 0 or prio >= 16:
            mc.reg["eax"] = 0
            return
        rec = [sx(mc.read(ptr + 4 * i, 4)) for i in range(5)]
        events.append(struct.pack("<c4iIIi", b"L", rec[0], rec[1], rec[3], rec[4], mc.read(ptr + 8, 4), flags, prio))  # the second vertex color is an uninitialized stack word
        mc.reg["eax"] = 1

    def quad(mc):  # as in `gen_ui_draw_golden`, with all four colors (gradient gauges)
        mc.eip = mc.pop()
        base = mc.reg["esp"]
        ptr, flags, prio = mc.read(base, 4), mc.read(base + 4, 4), sx(mc.read(base + 8, 4))
        if prio < 0 or prio >= 16:
            mc.reg["eax"] = 0
            return
        rec = [sx(mc.read(ptr + 4 * i, 4)) for i in range(12)]
        events.append(struct.pack("<c8i4IIi", b"G", rec[0], rec[1], rec[3], rec[4], rec[6], rec[7], rec[9], rec[10], rec[2] & 0xFFFFFFFF, rec[5] & 0xFFFFFFFF, rec[8] & 0xFFFFFFFF, rec[11] & 0xFFFFFFFF, flags, prio))
        mc.reg["eax"] = 1

    def stat_value(mc):
        mc.eip = mc.pop()
        mc.reg["eax"] = stat_value_of(mc.read(mc.reg["esp"], 4), seed) & 0xFFFFFFFF

    def stat_pointer(mc):
        mc.eip = mc.pop()
        stat = mc.read(mc.reg["esp"], 4)
        address = 0x7EC00000 + stat * 0x400
        mc.load(address, stat_text_of(stat, seed) + b"\0")
        mc.reg["eax"] = address

    m.hooks[0x428430] = line
    if seed is not None:
        m.hooks[dg.QUEUE_QUAD] = quad
        m.hooks[0x42B1C0] = stat_value
        m.hooks[0x42B1F0] = stat_pointer
    return m


def stat_value_of(stat, seed):
    """`FetchCharacterStatValue` for the panel cases; the C++ side computes the same."""
    if stat == 0x13:
        return (seed * 7) % 260
    return (seed * 13 + stat * 53) % 260 - 8


def stat_text_of(stat, seed):
    return ("S%d-%d" % (stat, seed) + " lorem ipsum dolor sit amet consectetur adipiscing elit" * ((seed + stat) % 3)).encode()


def hex_or_dash(b):
    return b.hex() if b else "-"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--ui-tables", required=True, help="generated ui_tables.cpp (tools/generate.py tables)")
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "ui_screens_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    iam = os.path.join(args.game_dir, "IAM")
    names = {n.lower(): n for n in os.listdir(iam)}
    texts = {"Sneak": open(os.path.join(iam, names["sneak"]), "rb").read(), "Save": open(os.path.join(iam, names["save"]), "rb").read(), "Multip": open(os.path.join(iam, names["multip"]), "rb").read()}
    elements, widgets, flat_elements, flat_class_widgets, classes = og.parse_tables(args.ui_tables)
    widget_of = {a: (count, first) for a, count, first in widgets}
    list_elements = [elements[flat_elements[widget_of[SNEAK_LIST][1] + k]] for k in range(widget_of[SNEAK_LIST][0])]
    rng = Lcg(14102028)
    rows = []

    def make_list():
        lst = [-1, 0, 0, 1, 2, 3][rng.next() % 6]
        entries = []
        for _ in range(rng.next() % 12):
            entries.append((b"X", [0xF, 0x10, 2, 5, 0xE, 0, 0x11][rng.next() % 7], 0, 0, 0))
        return lst, entries, [0] * 16

    def description():
        words = ["alpha", "beta", "gamma", "delta", "kay'l", "omikron"]
        parts = []
        for _ in range(1 + rng.next() % 4):
            parts.append("[" + " ".join(words[rng.next() % len(words)] for _ in range(1 + rng.next() % 40)) + "]")
        text = "".join(parts) if rng.next() % 3 else " ".join(words[rng.next() % len(words)] for _ in range(60))
        return text.encode()

    def setup(m, w, h, timer2, page_x, page_y, screen_text, cls, lst, entries):
        m.write(tl.G_RES, w | (h << 16), 4)
        m.write(dg.TIMER_BASE + 1 * 0x28 + 0x18, rng.next() & 1, 4)
        m.write(dg.TIMER_BASE + 2 * 0x28 + 0x18, timer2, 4)
        m.write(ut.G_MAXW, 0, 4)
        data = texts[screen_text]
        m.load(ut.TEXTOBJ, data)
        m.write(ut.INSTANCE + 0x1C, cls, 4)
        m.write(ut.INSTANCE + 0x30, ut.TEXTOBJ, 4)
        m.write(ut.INSTANCE + 0x34, len(data), 4)
        m.write(ut.PAGE + 0x54, page_x & 0xFFFF, 2)
        m.write(ut.PAGE + 0x56, page_y & 0xFFFF, 2)
        og_install_list(m, lst, entries)

    def og_install_list(m, lst, entries):
        m.write(og.G_LIST, lst & 0xFFFFFFFF, 4)
        if lst >= 0:
            base = og.DESC_TABLE + lst * 12
            m.write(base, 0x20, 2)
            m.write(base + 2, len(entries), 2)
            m.write(base + 8, og.ENTRIES, 4)
            for i, (name, typ, flags, qty, value) in enumerate(entries):
                b = og.ENTRIES + i * 0x38
                m.write(b + 0x20, i, 2)
                m.write(b + 0x22, typ, 2)
                m.write(b + 0x24, flags, 2)

    def encode_entries(lst, entries):
        return "%d\t%s" % (lst, ",".join(str(t) for _n, t, _f, _q, _v in entries) or "-")

    def common():
        w, h = SCREENS[rng.next() % len(SCREENS)]
        return w, h, (0, 77, 200, 255)[rng.next() % 4], (rng.next() % 700) - 30, (rng.next() % 520) - 20

    def text_of(calls):
        out = bytearray()
        for x, y, r, g, b, font, prio, t in calls:
            if t:
                out += struct.pack("<iiBBBxiI", x, y, r, g, b, font, prio) + t + b"\0"
        return bytes(out)

    # --- DrawSelectedListEntryQuad ---
    for n in range(300):
        element = SELECT_ELEMENTS[rng.next() % len(SELECT_ELEMENTS)]
        w, h, timer2, page_x, page_y = common()
        calls, events = [], []
        m = build(pe, args.game_dir, calls, {"width": w, "height": h, "windowed": False}, events)
        cls = [0x4DEEB8, 0x4DEEB8, 0x4DEE50][rng.next() % 3]
        setup(m, w, h, timer2, page_x, page_y, "Sneak", cls, -1, [])
        mode = rng.next() & 1
        ints = [rng.next() % 11 - 1 for _ in range(3)]
        m.write(HIGHLIGHT_MODE, mode, 4)
        for a, v in zip(HIGHLIGHT, ints):
            m.write(a, v & 0xFFFFFFFF, 4)
        selected = rng.next() % 9
        m.write(SNEAK_LIST + 2, selected, 2)
        list_index = rng.next() % 11 - 1
        if rng.next() % 3 == 0 and mode:
            list_index = ints[rng.next() % 3]
        m.write(element + 0x3C, list_index & 0xFFFFFFFF, 4)
        f34 = m.read(element + 0x34, 4) ^ [0, 0x20, 0x40, 0x42000000][rng.next() % 4]
        m.write(element + 0x34, f34, 4)
        m.run(0x49C090, [ut.INSTANCE, ut.PAGE, element])
        rows.append("\t".join(map(str, ["select", n, "%x" % element, w, h, timer2, page_x, page_y, "%x" % cls, mode, ",".join(map(str, ints)), selected, list_index, f34, "%016x" % fnv1a(b"".join(events)), len(events)])))

    # --- DrawScenarTextElement and RenderUiElementByType ---
    for kind, fn, pool, count in (("scenar", 0x477F60, SCENAR_ELEMENTS, 200), ("bytype", 0x4780A0, TYPE_ELEMENTS, 300)):
        for n in range(count):
            element = pool[rng.next() % len(pool)]
            w, h, timer2, page_x, page_y = common()
            calls, events = [], []
            m = build(pe, args.game_dir, calls, {"width": w, "height": h, "windowed": False}, events)
            lst, entries, _ = make_list()
            text_name = "Multip" if element == 0x4E57E0 else "Sneak"
            setup(m, w, h, timer2, page_x, page_y, text_name, 0x4DEEB8, lst, entries)
            desc = description()
            m.load(DESCRIPTION, desc + b"\0")
            index = rng.next() % (len(entries) + 1) - (1 if rng.next() % 6 == 0 else 0)
            valid = lst >= 0 and 0 <= index < len(entries)
            if index != -1 and not valid and not (kind == "bytype" and lst == -1):
                index = -1  # an out-of-list index leaves `args[1]` / `args[2]` as stack garbage; only the no-list state is defined (type code 3, nothing drawn)
            m.write(element + 0x3C, index & 0xFFFFFFFF, 4)
            image_w, image_h = ((rng.next() % 300 + 1, rng.next() % 200 + 1) if rng.next() % 2 == 0 else (0, 0)) if kind == "bytype" else (0, 0)
            if image_w:
                m.write(0x6A5094, 0x7EF00000, 4)  # `DAT_006a5094`: the global surface (object image)
                m.surface_size[0], m.surface_size[1] = image_w, image_h
            section = [-1, 0, 1, 2][rng.next() % 4]
            m.write(element + 0x1E, section & 0xFFFF, 2)
            f30, f34, f38 = [m.read(element + o, 4) for o in (0x30, 0x34, 0x38)]
            m.write(element + 0x34, f34 ^ [0, 0x20000, 0x8][rng.next() % 3], 4)
            m.run(fn, [ut.INSTANCE, ut.PAGE, element])
            f34 = m.read(element + 0x34, 4)
            rows.append("\t".join(map(str, [kind, n, "%x" % element, w, h, timer2, page_x, page_y, encode_entries(lst, entries), index, section, f34, hex_or_dash(desc), image_w, image_h,
                                           "%016x" % fnv1a(b"".join(events)), len(events), "%016x" % fnv1a(text_of(calls)), len(text_of(calls))])))

    # --- DrawUiNoiseOverlay (real QueueUiNoiseOverlayCommand) ---
    for n in range(240):
        element = NOISE_ELEMENTS[rng.next() % len(NOISE_ELEMENTS)]
        w, h, timer2, page_x, page_y = common()
        calls, events = [], []
        m = build(pe, args.game_dir, calls, {"width": w, "height": h, "windowed": False}, events)
        setup(m, w, h, timer2, page_x, page_y, "Sneak", 0x4DEEB8, -1, [])
        blits = [0, 0, 0xDB, 0xDC, 0xDD][rng.next() % 5]
        extra = [0, 0, 0, 5, 0x12FD - blits, 0x12FE - blits][rng.next() % 6]  # other commands already queued: the original's command count = blits + others
        render_count = blits + extra
        m.write(G_NOISE["render_count"], render_count, 4)
        m.write(G_NOISE["render_pool"], 0x7E000000, 4)
        m.write(G_NOISE["blit_count"], blits, 4)
        m.write(G_NOISE["blit_pool"], 0x7E000100, 4)
        m.write(G_NOISE["noise_pool"], 0x7EB00000, 4)
        m.write(G_NOISE["noise_index"], 0, 4)
        layer = [m.read(element + 0x0B, 1), 0x10, 0x20, 0xF][rng.next() % 4] if n % 5 == 0 else m.read(element + 0x0B, 1)
        m.write(element + 0x0B, layer, 1)
        m.run(0x477ED0, [ut.INSTANCE, ut.PAGE, element])
        rows.append("\t".join(map(str, ["noise", n, "%x" % element, w, h, timer2, page_x, page_y, blits, extra, layer, "%016x" % fnv1a(b"".join(events)), len(events)])))

    # --- DrawCharacterStatPanel and DrawCharacterVitalsPanel (DrawStatValueGauge) ---
    for kind, fn, element, count in (("statpanel", 0x49C2B0, 0x4DE810, 160), ("vitals", 0x49CA30, 0x4DE858, 160)):
        for n in range(count):
            w, h, timer2, page_x, page_y = common()
            calls, events = [], []
            seed = rng.next() % 5000
            m = build(pe, args.game_dir, calls, {"width": w, "height": h, "windowed": False}, events, seed)
            setup(m, w, h, timer2, page_x, page_y, "Sneak", 0x4DEEB8, -1, [])
            f30, f34, f38 = [m.read(element + o, 4) for o in (0x30, 0x34, 0x38)]
            f30 ^= [0, 0x20000001, 0x20000004, 0x20000002][rng.next() % 4]
            f34 ^= [0, 0x2, 0x4, 0x8, 0x200, 0x40000000 & 0][rng.next() % 6]
            f38 ^= [0, 0x80000010, 0x80000004, 0x80000001, 0x80000002][rng.next() % 5]
            m.write(element + 0x30, f30, 4)
            m.write(element + 0x34, f34, 4)
            m.write(element + 0x38, f38, 4)
            m.run(fn, [ut.INSTANCE, ut.PAGE, element])
            rows.append("\t".join(map(str, [kind, n, "%x" % element, w, h, timer2, page_x, page_y, seed, f30, f34, f38, "%016x" % fnv1a(b"".join(events)), len(events), "%016x" % fnv1a(text_of(calls)), len(text_of(calls))])))

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# select: case, element, width, height, timer 2, page x, page y, instance class, highlight mode, the three objects, selected list row, element +0x3c, f34, fnv1a64(commands), count; scenar / bytype: case, element, width, height, timer 2, page x, page y, current list, entry type codes, element +0x3c, section, f34, description (hex), global surface width and height (0: none), fnv1a64(commands), count, fnv1a64(text), bytes; noise: case, element, width, height, timer 2, page x, page y, blits already queued, other commands already queued, layer, fnv1a64(commands), count; statpanel / vitals: case, element, width, height, timer 2, page x, page y, stat seed, f30, f34, f38, fnv1a64(commands: L lines, G quads with all four colors), count, fnv1a64(text), bytes\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
