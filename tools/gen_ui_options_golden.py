#!/usr/bin/env python3
"""Generates tests/data/ui_options_golden.tsv by running the `Runtime.exe` machine code of `RenderUiElementText`
(0x493380), the pre-draw hook of the 16 slots of options screen 0x23, with `GetKeyNameFromScanCode` (0x490bb0),
`BuildUiElementRenderParams`, `GetTextLineByIndex`, `ParseTextSection`, `ConfigureTextRenderer`, `FormatTextString`,
`sprintf`... on the real slot elements (0x4dcde8 + 0x48 n) and varied option records: category (0 to 7), current choice,
name and value lines and sections (-1 included), slider values (beyond 0..100 too: the bar color overflows a byte), key
codes (valid or not), the selected row on the Controls page (`INT_004dd628`), the display mode list (category 4), the
screen, the element box and its flags.

Hooks as in `gen_ui_hooks_golden.py`, a `Queue2DQuadCommand` hook recording the four vertices and their colors, and the
two system calls of `GetKeyNameFromScanCode` (`MapVirtualKeyA`, `GetKeyboardLayout`) replaced by deterministic functions
(see `virtual_key`). The output keeps only the synthetic inputs and FNV-1a 64 hashes of commands and text calls.
`tests/test_ui_options.cpp` replays the cases.

Usage:
    python3 tools/gen_ui_options_golden.py --game-dir <install>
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

FUNCTION = 0x493380
SLOTS = [0x4DCDE8 + 0x48 * i for i in range(16)]
RECORDS = 0x4DA574
RECORD_SIZE = 0x8C
DEVICE_MODE = 0x4DD628
IAT_MAP_VIRTUAL_KEY, IAT_KEYBOARD_LAYOUT = 0x93168C, 0x931688
FAKE_MAP, FAKE_LAYOUT = 0xDEAD2000, 0xDEAD2010
MODES = 0x7E600000
LAYOUTS = [9, 0x10, 0xA, 3, 0xC, 7, 0x40, 0x15]
SCREENS = [(1280, 720), (640, 480), (960, 720), (800, 600), (320, 240)]
NAMES = ["800x600", "640x480 high", "1024x768", "A", "a very long mode name that will not fit in a box of this size"]


def virtual_key(code):
    """Deterministic `MapVirtualKeyA(code, 1)`: a printable character, zero or a byte in 0x80..0xFF (the C++ side computes the same)."""
    return (code * 5 + 3) & 0xFF if code % 7 else 0


def sx(v):
    return Machine.sign(v, 32)


def build(pe, game_dir, calls, state, events, caps, layout):
    m = dg.build(pe, game_dir, calls, state, events, caps, None, [])
    st.add_crt_hooks(m)  # C library `sprintf`, `strlen`...

    def quad(mc):
        mc.eip = mc.pop()
        base = mc.reg["esp"]
        ptr, flags, prio = mc.read(base, 4), mc.read(base + 4, 4), sx(mc.read(base + 8, 4))
        if prio < 0 or prio >= 16:
            mc.reg["eax"] = 0
            return
        rec = [sx(mc.read(ptr + 4 * i, 4)) for i in range(12)]
        events.append(struct.pack("<c8i4III", b"Q", rec[0], rec[1], rec[3], rec[4], rec[6], rec[7], rec[9], rec[10], mc.read(ptr + 8, 4), mc.read(ptr + 20, 4), mc.read(ptr + 32, 4), mc.read(ptr + 44, 4), flags, prio))
        mc.reg["eax"] = 1

    def map_virtual_key(mc):  # stdcall (code, type): the caller does not adjust the stack
        ret = mc.pop()
        code = mc.pop()
        mc.pop()
        mc.reg["eax"] = virtual_key(code)
        mc.eip = ret

    def keyboard_layout(mc):  # stdcall (0)
        ret = mc.pop()
        mc.pop()
        mc.reg["eax"] = (layout << 16) | 0x409
        mc.eip = ret

    m.hooks[dg.QUEUE_QUAD] = quad
    m.hooks[FAKE_MAP], m.hooks[FAKE_LAYOUT] = map_virtual_key, keyboard_layout
    m.write(IAT_MAP_VIRTUAL_KEY, FAKE_MAP, 4)
    m.write(IAT_KEYBOARD_LAYOUT, FAKE_LAYOUT, 4)
    return m


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "ui_options_golden.tsv"))
    ap.add_argument("--cases", type=int, default=1500)
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    iam = os.path.join(args.game_dir, "IAM")
    names = {n.lower(): n for n in os.listdir(iam)}
    data = open(os.path.join(iam, names["options"]), "rb").read()
    codes = {1: [], 2: [], 3: []}
    base = 0x4D10C8
    for i in range(142):
        code, kind = struct.unpack("<II", pe.read(base + i * 0x10C, 8))
        if kind in codes:
            codes[kind].append(code)
    rng = Lcg(15102026)
    rows = []
    for n in range(1, args.cases + 1):
        w, h = SCREENS[rng.next() % len(SCREENS)]
        timer1 = rng.next() & 1
        page_x, page_y = (rng.next() % 700) - 30, (rng.next() % 520) - 20
        slot = SLOTS[rng.next() % 16]
        option = rng.next() % 74
        category = [0, 1, 2, 3, 4, 5, 6, 7][rng.next() % 8] if rng.next() % 3 == 0 else None
        device = [0, 1, 2, 3][rng.next() % 4]
        layout = LAYOUTS[rng.next() % len(LAYOUTS)]
        screen_flags = (rng.next() & 1)
        calls, events = [], []
        state = {"width": w, "height": h, "windowed": False}
        m = build(pe, args.game_dir, calls, state, events, [1, 1, 1], layout)
        m.write(tl.G_RES, w | (h << 16), 4)
        m.write(dg.TIMER_BASE + 1 * 0x28 + 0x18, timer1, 4)
        m.write(ut.G_MAXW, 0, 4)
        m.load(ut.TEXTOBJ, data)
        m.write(ut.INSTANCE, 0x23, 4)
        m.write(ut.INSTANCE + 0x30, ut.TEXTOBJ, 4)
        m.write(ut.INSTANCE + 0x34, len(data), 4)
        m.write(ut.PAGE + 0x54, page_x & 0xFFFF, 2)
        m.write(ut.PAGE + 0x56, page_y & 0xFFFF, 2)
        # The option record: the table's, then variants.
        rec = list(struct.unpack("<35I", bytes(m.rd8(RECORDS + option * RECORD_SIZE + i) for i in range(RECORD_SIZE))))
        if category is not None:
            rec[0] = category
        r = rng.next() % 5
        if r:
            rec[1] = rng.next() % 6
        sel = rng.next() % 5  # the current choice is an index 0..4 (beyond, `word 8 + choice` would read a line or section as a text pointer)
        rec[2] = sel
        line = lambda: [0xFFFFFFFF, 0, 1, 5, 0x10, 0x21, 0x3C, 0x4D, 0x50, 0x70][rng.next() % 10]
        section = lambda: [0xFFFFFFFF, 0, 0, 1, 2][rng.next() % 5]
        if rng.next() % 2:
            rec[6], rec[7] = line(), section()
        for k in range(5):
            if rng.next() % 2:
                rec[13 + k], rec[18 + k] = line(), section()
            rec[23 + k] = [0, 10, 50, 100, 33, 0xFFFFFFFB, 150, 1, 120][rng.next() % 9]
        pick = lambda kind: codes[kind][rng.next() % len(codes[kind])] if rng.next() % 5 else rng.next() % 300
        rec[24], rec[25], rec[26] = pick(1), pick(2), pick(3)
        modes = None
        if rec[0] == 4 and rng.next() % 3:
            modes = [NAMES[rng.next() % len(NAMES)] if rng.next() % 4 else "" for _ in range(rng.next() % 5 + 1)]
            pointer = MODES
            strings = MODES + 0x100
            m.write(pointer + 0xC, strings + 0x40, 4)
            for i, name in enumerate(modes):
                if name:
                    m.load(strings + 0x100 * (i + 1), name.encode() + b"\0")
                    m.write(strings + 0x40 + 4 * i, strings + 0x100 * (i + 1), 4)
                else:
                    m.write(strings + 0x40 + 4 * i, 0, 4)
            rec[23] = pointer
        if option == 8 and rec[0] == 4 and modes is not None and rng.next() % 2:
            rec[1] = len(modes)
            rec[2] = len(modes) - 1
        for i, word in enumerate(rec):
            m.write(RECORDS + option * RECORD_SIZE + 4 * i, word, 4)
        m.write(DEVICE_MODE, device, 4)
        # The element: box, color, layer, font, section and flags.
        ex, ey = (rng.next() % 500) - 10, (rng.next() % 400) - 10
        ew, eh = [200, 400, 540, 360, 100, 20, 481][rng.next() % 7], [20, 36, 60, 1, 7, 300][rng.next() % 6]
        layer = [6, 0, 5, 15, 16][rng.next() % 5]
        color = (rng.next() & 0xFF, rng.next() & 0xFF, rng.next() & 0xFF)
        f30, f34, f38 = [m.read(slot + o, 4) for o in (0x30, 0x34, 0x38)]
        for bit in (0x20000001, 0x20000002):
            if rng.next() % 3 == 0:
                f30 ^= bit
        for bit in (0x40000002, 0x40000004, 0x40000008, 0x40000200):
            if rng.next() % 3 == 0:
                f34 ^= bit
        for bit in (0x80000001, 0x80000002, 0x80000004, 0x80000008, 0x80000010, 0x80000020, 0x80000040, 0x80000080, 0x80000100, 0x80000200):
            if rng.next() % 3 == 0:
                f38 ^= bit
        font = [m.rd8(slot + 0x24), ord("J"), ord("C"), ord("G")][rng.next() % 4]
        for off, v, size in ((0, ex, 2), (2, ey, 2), (4, ew, 2), (6, eh, 2), (8, color[0], 1), (9, color[1], 1), (10, color[2], 1), (11, layer & 0xFF, 1), (0x24, font, 1), (0x30, f30, 4), (0x34, f34, 4), (0x38, f38, 4)):
            m.write(slot + off, v & ((1 << (8 * size)) - 1), size)
        m.write(slot + 0x3C, option, 4)
        m.run(FUNCTION, [ut.INSTANCE, ut.PAGE, slot])
        text = bytearray()
        for x, y, r, g, b2, fnt, prio, t in calls:
            if t:
                text += struct.pack("<iiBBBxiI", x, y, r, g, b2, fnt, prio) + t + b"\0"
        rows.append("\t".join(map(str, [
            n, "%x" % slot, w, h, timer1, page_x, page_y, ex, ey, ew, eh, layer, font, color[0], color[1], color[2], f30, f34, f38, option, device, layout, rec[0] if modes is None else rec[0],
            ";".join(modes) if modes is not None else "-", ",".join("%x" % v for v in rec), "%016x" % fnv1a(b"".join(events)), len(events), "%016x" % fnv1a(bytes(text)), len(text)])))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# id\telement\twidth\theight\ttimer 1\tpage x\tpage y\tx\ty\tw\th\tlayer\tfont\tred\tgreen\tblue\tf30\tf34\tf38\toption\tdevice mode\tlayout\tcategory\tdisplay modes\trecord words\tfnv1a64(commands)\tcommand count\tfnv1a64(text)\ttext bytes\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
