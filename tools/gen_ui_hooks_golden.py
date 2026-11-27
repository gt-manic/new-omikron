#!/usr/bin/env python3
"""Generates tests/data/ui_hooks_golden.tsv by running the machine code of the start menu pre-draw hooks of `Runtime.exe`.

Covers `DrawUiListEntries` 0x47b180, `DrawUiListHighlight` 0x47b470, `DrawSaveSlotEntryText` 0x47a510 and `DrawUiSaveThumbnail`
0x477e00 (with `FormatUiListEntryText`, `ConfigureTextRenderer`, `DrawBilinearQuad`...), on the real elements (0x4ceb70,
0x4ceb00, 0x4ce840, 0x4ceab8), with list states (selected index, window, name count, cursor...), a synthetic slot table,
screen sizes, timers and flag variants.

Setup as in `gen_ui_draw_golden.py` (fonts, `DrawTextString`, `Queue2DQuadCommand`, `GetTimerSlot`...), plus
`Queue2DPolygonCommand` and `QueueUiSaveThumbnailCommand` hooks that record the command, and the C library hooks of
`gen_save_text_golden.py`. The output keeps the inputs and FNV-1a 64 hashes of the commands and text calls.
`tests/test_ui_hooks.cpp` replays the cases.

Usage:
    python3 tools/gen_ui_hooks_golden.py --game-dir <installation>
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
from gen_ui_text_golden import fnv1a, Lcg  # noqa: E402

POLYGON, THUMBNAIL = 0x428560, 0x428660
HOOKS = {  # hook: (function address, element address)
    "entries": (0x47B180, 0x4CEB70),
    "highlight": (0x47B470, 0x4CEB00),
    "entry_text": (0x47A510, 0x4CE840),
    "thumbnail": (0x477E00, 0x4CEAB8),
    "arrows": (0x477290, 0x4CEBB8),      # `DrawUiDirectionArrows`: not a hook, a step of `DrawUiElement`
    "indicator": (0x4775C0, 0x4CEBB8),   # `DrawUiArrowIndicator`
}
ARROW_ELEMENTS = [0x4CEBB8, 0x4CEB70, 0x4CE840, 0x4CEAB8, 0x4CEB00]
CLASS = 0x4CF2E8
ARROWS_ELEMENT = 0x4CEBB8


def sx(v):
    return Machine.sign(v, 32)


def build(pe, game_dir, calls, state, events, caps):
    m = dg.build(pe, game_dir, calls, state, events, caps, None, [])
    st.add_crt_hooks(m)
    for address in (dg.PARTICLE, dg.ARROWS, dg.INDICATOR):  # `gen_ui_draw_golden` stubs them as counters; run their code here
        m.hooks.pop(address, None)

    def polygon(mc):
        mc.eip = mc.pop()
        base = mc.reg["esp"]
        ptr, flags, prio = mc.read(base, 4), mc.read(base + 4, 4), sx(mc.read(base + 8, 4))
        if prio < 0 or prio >= 16:
            mc.reg["eax"] = 0
            return
        rec = [sx(mc.read(ptr + 4 * i, 4)) for i in range(9)]
        events.append(struct.pack("<c6iIIi", b"P", rec[0], rec[1], rec[3], rec[4], rec[6], rec[7], mc.read(ptr + 8, 4), flags, prio))
        mc.reg["eax"] = 1

    def thumbnail(mc):
        mc.eip = mc.pop()
        base = mc.reg["esp"]
        ptr, prio = mc.read(base, 4), sx(mc.read(base + 4, 4))
        rec = [sx(mc.read(ptr + 4 * i, 4)) for i in range(5)]
        if prio < 0 or prio >= 16 or not rec[0] < rec[3]:
            mc.reg["eax"] = 0
            return
        events.append(struct.pack("<c4ii", b"T", rec[0], rec[1], rec[3], rec[4], prio))
        mc.reg["eax"] = 1

    m.hooks[POLYGON], m.hooks[THUMBNAIL] = polygon, thumbnail
    return m


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "ui_hooks_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    iam = os.path.join(args.game_dir, "IAM")
    names = {n.lower(): n for n in os.listdir(iam)}
    texts = {0x1D: open(os.path.join(iam, names["menu"]), "rb").read(), 0x1E: open(os.path.join(iam, names["save"]), "rb").read()}
    pool = ["Alice", "Bob", "Chloe"]
    labels = ["kay'l 669", "Ix-Fa 3", "a", "Mixed Case 42"]
    screens = [(1280, 720), (640, 480), (960, 720), (800, 600), (320, 240)]
    rng = Lcg(14102026)
    rows = []
    n = 0
    for hook, (function, element) in HOOKS.items():
        for k in range(300):
            n += 1
            screen = (0x1D, 0x1E)[rng.next() % 4 == 0]
            w, h = screens[rng.next() % len(screens)]
            timer1, timer2 = rng.next() & 1, (0, 77, 200, 255)[rng.next() % 4]
            page_x, page_y = (rng.next() % 700) - 30, (rng.next() % 520) - 20
            current = pool[rng.next() % len(pool)]
            typed = ["", "Ab", "NewName", "x" * 20][rng.next() % 4]
            units = [3600000, 3600000, 1234567][rng.next() % 3]
            entries = []
            for i in range(256):
                if rng.next() % 6 == 0:
                    entries.append((pool[rng.next() % len(pool)], rng.next() * 97 + rng.next() % 41 * 13, rng.next() * 211 % (units * 3), labels[rng.next() % len(labels)]))
                else:
                    entries.append(("", 0, 0, ""))
            same = sum(1 for e in entries if e[0] == current)
            window = [0, 1, 5, 9, 10, 11, 14, 20, same + 1, same + 2][rng.next() % 10]
            unique = [0, 1, 2, 3][rng.next() % 4]
            max_index = [same - 1, same, 4, 12][rng.next() % 4]
            selected = [-1, 0, 1, 3, 4, 5, 8, 9, same - 1, same, same + 1, max_index][rng.next() % 12]
            cursor = rng.next() % (len(typed) + 1)
            class_current = rng.next() % 5
            f34_flip = (0, 0x400000, 0x100, 0x40000000 & 0)[rng.next() % 3]
            if hook in ("arrows", "indicator"):
                element = ARROW_ELEMENTS[rng.next() % len(ARROW_ELEMENTS)]
            m_calls, events = [], []
            state = {"width": w, "height": h, "windowed": False}
            caps = [1, 1, 1]
            m = build(pe, args.game_dir, m_calls, state, events, caps)
            m.write(tl.G_RES, w | (h << 16), 4)
            m.write(dg.TIMER_BASE + 1 * 0x28 + 0x18, timer1, 4)
            m.write(dg.TIMER_BASE + 2 * 0x28 + 0x18, timer2, 4)
            m.write(ut.G_MAXW, 0, 4)
            data = texts[screen]
            m.load(ut.TEXTOBJ, data)
            m.write(ut.INSTANCE, screen, 4)
            m.write(ut.INSTANCE + 0x1C, CLASS, 4)
            m.write(ut.INSTANCE + 0x30, ut.TEXTOBJ, 4)
            m.write(ut.INSTANCE + 0x34, len(data), 4)
            m.write(CLASS + 0x18, class_current, 4)
            m.write(ut.PAGE + 0x54, page_x & 0xFFFF, 2)
            m.write(ut.PAGE + 0x56, page_y & 0xFFFF, 2)
            for i, (name, date, tm, label) in enumerate(entries):
                base = st.SLOT_TABLE + i * 0x48
                m.load(base, name.encode().ljust(0x20, b"\0"))
                m.write(base + 0x20, date, 4)
                m.write(base + 0x24, tm, 4)
                m.load(base + 0x28, label.encode().ljust(0x20, b"\0"))
            m.load(st.CURRENT, current.encode() + b"\0")
            m.load(st.TYPED, typed.encode() + b"\0")
            m.write(st.SELECTED, selected & 0xFFFFFFFF, 4)
            m.write(st.SAME, same, 4)
            m.write(st.PADDING, 0, 1)
            m.write(0x657960, window, 4)
            m.write(0x65796C, unique, 4)
            m.write(0x657964, max_index & 0xFFFFFFFF, 4)
            m.write(0x657994, cursor, 4)
            a = st.c_div(units, 21)
            b = st.c_div(a, 15)
            m.write(st.UNIT_A, a, 4)
            m.write(st.UNIT_B, b, 4)
            m.write(st.UNIT_C, st.c_div(b, 33), 4)
            # element: its original flags, with a variant
            f30, f34, f38 = [m.read(element + o, 4) for o in (0x30, 0x34, 0x38)]
            f34 ^= f34_flip
            if hook in ("arrows", "indicator"):
                f34 = sum(bit for bit in (0x40000, 0x80000, 0x100000, 0x200000) if rng.next() & 1)
                f30 = rng.next() & 1
            if hook == "entry_text":
                f38 = [f38, 0x80000004, 0x80000008, 0x80000010, 0x80000040][rng.next() % 5]
            m.write(element + 0x30, f30, 4)
            m.write(element + 0x34, f34, 4)
            m.write(element + 0x38, f38, 4)
            if hook not in ("arrows", "indicator"):  # carousel arrows element: its visibility is a side effect of `DrawUiListEntries`
                m.write(ARROWS_ELEMENT + 0x34, 0x400C0000, 4)
                m.write(ARROWS_ELEMENT + 0x38, 0, 4)
            m.write(element + 0x14, 0, 4)
            m.run(function, [ut.INSTANCE, ut.PAGE, element])
            buttons_focused = int(m.read(CLASS + 0x20 + class_current * 4, 4) == 0x4CEA98)
            arrows = m.read(ARROWS_ELEMENT + 0x34, 4) & 0x40000001
            text = bytearray()
            for x, y, r, g, b2, font, prio, t in m_calls:
                if t:
                    text += struct.pack("<iiBBBxiI", x, y, r, g, b2, font, prio) + t + b"\0"
            used = [e for e in entries if e[0] == current]
            rows.append("\t".join(map(str, [n, hook + ":%x" % element, "%x" % screen, w, h, timer1, timer2, page_x, page_y, selected, window, unique, max_index, cursor, typed, current, same, units, class_current, buttons_focused,
                                           f30, f34, f38, "%d" % arrows, ";".join("%d|%d|%s" % (e[1], e[2], e[3]) for e in used),
                                           "%016x" % fnv1a(b"".join(events)), len(events), "%016x" % fnv1a(bytes(text)), len(text)])))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# id\thook\tscreen\twidth\theight\ttimer 1\ttimer 2\tpage x\tpage y\tselected\twindow\tnames\tlast\tcursor\ttyped name\tcurrent name\tsame name\tunits\tclass index\tbuttons focused\tf30\tf34\tf38\tarrow flags\tslots (date|time|label;...)\tfnv1a64(commands)\tcommand count\tfnv1a64(text)\ttext bytes\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
