#!/usr/bin/env python3
"""Generates tests/data/ui_draw_golden.tsv by running the `Runtime.exe` machine code of `DrawUiElement` (0x4764a0)
(hence `DrawColoredQuad` (0x476fe0), `DrawBilinearQuad` (0x4777a0), `DrawClippedQuad` (0x476e60), `ClampRectToScreen`
(0x476d60), `GetObjectRenderFlags`, `ScaleWidthToScreen`..., and the text path: `BuildUiElementRenderParams`,
`ConfigureTextRenderer`...) on the real UI elements (every element of `ui_tables.cpp`) with variants of flags,
screen, timers, image and blend capabilities.

Hooks: fonts, `DrawTextString` (records the call), `Queue2DQuadCommand` and `QueueSurfaceBlitCommand` (record the
command; an empty-rect blit is refused as in the original, and so is a negative-priority quad, which the original would
index before its table), the `GetD3D*Supported` capabilities, `GetTimerSlot`, sparks and arrows (count the call). The
output holds only FNV-1a 64 hashes of the queued commands, in call order, and of the text calls.
`tests/test_ui_draw.cpp` replays the cases.

Usage:
    python3 tools/gen_ui_draw_golden.py --game-dir <install> --ui-tables <ui_tables.cpp>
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
from gen_ui_text_golden import fnv1a  # noqa: E402

DRAW_ELEMENT = 0x4764A0
QUEUE_QUAD = 0x4285E0
QUEUE_BLIT = 0x4287A0
GET_ADDITIVE, GET_ALPHA, GET_SUBTRACTIVE = 0x464730, 0x464740, 0x464750
GET_TIMER_SLOT = 0x42B5E0
PARTICLE, ARROWS, INDICATOR = 0x479920, 0x477290, 0x4775C0
FTOL = 0x4115A0
TIMER_BASE = 0x7E200000
CATEGORIES = ut.CATEGORIES


def sx(v):
    return Machine.sign(v, 32)


def build(pe, game_dir, calls, state, events, caps, timers, providers):
    m = ut.build_machine(pe, game_dir, calls, state, providers)
    counters = {"particle": 0, "arrows": 0, "indicator": 0}

    def ret(mc):
        mc.eip = mc.pop()

    def quad(mc):
        ret(mc)
        base = mc.reg["esp"]
        ptr, flags, prio = mc.read(base, 4), mc.read(base + 4, 4), sx(mc.read(base + 8, 4))
        if prio < 0 or prio >= 16:
            mc.reg["eax"] = 0
            return
        rec = [sx(mc.read(ptr + 4 * i, 4)) for i in range(12)]
        events.append(struct.pack("<c8iIIi", b"Q", rec[0], rec[1], rec[3], rec[4], rec[6], rec[7], rec[9], rec[10], mc.read(ptr + 8, 4), flags, prio))
        mc.reg["eax"] = 1

    def blit(mc):
        ret(mc)
        base = mc.reg["esp"]
        ptr, image, flags, prio = mc.read(base, 4), mc.read(base + 4, 4), mc.read(base + 8, 4), sx(mc.read(base + 12, 4))
        rec = [sx(mc.read(ptr + 4 * i, 4)) for i in range(12)]
        if prio < 0 or prio >= 16 or not (rec[3] > rec[0] and rec[4] > rec[1] and rec[6] < rec[9]):
            mc.reg["eax"] = 0
            return
        events.append(struct.pack("<c8iIIi", b"B", rec[0], rec[1], rec[3], rec[4], rec[6], rec[7], rec[9], rec[10], image, flags, prio))
        mc.reg["eax"] = 1

    def const(value_fn):
        def hook(mc):
            ret(mc)
            mc.reg["eax"] = value_fn()
        return hook

    def timer(mc):
        ret(mc)
        slot = sx(mc.read(mc.reg["esp"], 4))
        mc.reg["eax"] = TIMER_BASE + slot * 0x28

    def counting(name):
        def hook(mc):
            ret(mc)
            counters[name] += 1
        return hook

    def ftol(mc):
        import math
        v = mc.st.pop()
        mc.reg["eax"] = int(v) & 0xFFFFFFFF if not (math.isnan(v) or math.isinf(v)) else 0x80000000
        ret(mc)

    m.hooks[QUEUE_QUAD] = quad
    m.hooks[QUEUE_BLIT] = blit
    m.hooks[GET_ADDITIVE] = const(lambda: caps[0])
    m.hooks[GET_ALPHA] = const(lambda: caps[1])
    m.hooks[GET_SUBTRACTIVE] = const(lambda: caps[2])
    m.hooks[GET_TIMER_SLOT] = timer
    m.hooks[PARTICLE] = counting("particle")
    m.hooks[ARROWS] = counting("arrows")
    m.hooks[INDICATOR] = counting("indicator")
    m.hooks[FTOL] = ftol
    m.counters = counters
    return m


def variants(rng, base):
    """Flag words: as is, then combinations of the bits `DrawUiElement` tests."""
    f30, f34, f38 = base
    out = [(f30, f34, f38)]
    g34 = [0x2, 0x4, 0x8, 0x10, 0x20, 0x40, 0x80, 0x100, 0x200, 0x400, 0x40000, 0x80000, 0x100000, 0x200000, 0x400000, 0x2000000, 0x4000000]
    for _ in range(15):
        a, b = f30, f34
        for bit in (0x20000001, 0x20000002):
            if rng.next() & 1:
                a ^= bit
        for bit in g34:
            if rng.next() % 3 == 0:
                b ^= bit
        out.append((a, b, f38))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--ui-tables", required=True, help="generated ui_tables.cpp (tools/generate.py tables)")
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "ui_draw_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    elements = ut.parse_elements(args.ui_tables)
    providers = sorted({e["provider"] for e in elements if e["provider"] not in (0, ut.COPY_PROVIDER)})
    iam = os.path.join(args.game_dir, "IAM")
    names = {n.lower(): n for n in os.listdir(iam)}
    categories = [c for c in CATEGORIES if c.lower() in names]
    screens = [(1280, 720), (640, 480), (960, 720), (800, 600), (320, 240)]

    rows = []
    n = 0
    for index, el in enumerate(elements):
        rng = ut.Lcg(index * 104729 + 7)
        for v, (f30, f34, f38) in enumerate(variants(rng, (el["f30"], el["f34"], el["f38"]))):
            n += 1
            w, h = screens[(index + v) % len(screens)]
            timer1, timer2 = (index + v) & 1, (0, 77, 200, 255)[(index + 2 * v) % 4]
            image = (0, 0x55)[(index + v) % 3 != 0]
            caps = ((index + v) % 8 != 5, (index + v) % 7 != 3, (index + v) % 9 != 4)
            page_x, page_y = (n * 37) % 700 - 30, (n * 23) % 520 - 20  # sometimes off screen: the clamp
            category = categories[(index + 2 * v) % len(categories)]
            calls, events = [], []
            state = {"width": w, "height": h, "windowed": False}
            m = build(pe, args.game_dir, calls, state, events, [int(c) for c in caps], None, providers)
            m.write(tl.G_RES, w | (h << 16), 4)
            m.write(TIMER_BASE + 1 * 0x28 + 0x18, timer1, 4)
            m.write(TIMER_BASE + 2 * 0x28 + 0x18, timer2, 4)
            m.write(ut.G_MAXW, 0, 4)
            data = open(os.path.join(iam, names[category.lower()]), "rb").read()
            m.load(ut.TEXTOBJ, data)
            m.write(ut.INSTANCE + 0x30, ut.TEXTOBJ, 4)
            m.write(ut.INSTANCE + 0x34, len(data), 4)
            m.write(ut.INSTANCE + 0x38, image, 4)
            m.write(ut.INSTANCE + 0x70, 1, 4)
            m.write(ut.PAGE + 0x54, page_x & 0xFFFF, 2)
            m.write(ut.PAGE + 0x56, page_y & 0xFFFF, 2)
            addr = el["address"]
            m.write(addr + 0x14, 0, 4)  # no pre-draw hook: those are screen functions
            m.write(addr + 0x30, f30, 4)
            m.write(addr + 0x34, f34, 4)
            m.write(addr + 0x38, f38, 4)
            m.run(DRAW_ELEMENT, [ut.INSTANCE, ut.PAGE, addr])
            text = bytearray()
            for x, y, r, g, b, font, prio, t in calls:
                if t:
                    text += struct.pack("<iiBBBxiI", x, y, r, g, b, font, prio) + t + b"\0"
            unported = (m.counters["particle"] > 0) | (m.counters["arrows"] > 0) << 1 | (m.counters["indicator"] > 0) << 2
            rows.append("\t".join(map(str, [n, index, f30, f34, f38, w, h, timer1, timer2, image, int(caps[0]) | int(caps[1]) << 1 | int(caps[2]) << 2, category, page_x, page_y,
                                           "%016x" % fnv1a(b"".join(events)), len(events), "%016x" % fnv1a(bytes(text)), len(text), unported])))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# id\telement\tf30\tf34\tf38\twidth\theight\ttimer 1\ttimer 2\timage\tcapabilities (1 additive, 2 alpha, 4 subtractive)\tIAM category\tpage x\tpage y\tfnv1a64(commands)\tcommand count\tfnv1a64(text calls)\ttext bytes\tunported (1 sparks, 2 arrows, 4 indicator)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
