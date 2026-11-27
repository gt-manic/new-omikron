#!/usr/bin/env python3
"""Generates tests/data/text_layout_golden.tsv by EXECUTING the machine code of `Runtime.exe`'s `ConfigureTextRenderer`
(0x43f180), `FormatTextString` (0x43f3e0), `GetGlyphWidth` (0x43eef0) and `FindGlyphEntry` (0x440080) in a small x86 interpreter
(capstone): the text layout oracle, which the game's text surface does not let us capture.

Simulated around the code: memory (PE image plus a write overlay), the stack, the 13 `.FNT` fonts mapped behind the
`g_abFontDescriptorTable` descriptors, the stack probe (`CheckStackSpace` (0x4115c0)), `GetTimerSlot` (blinking) and
`DrawTextString` (0x43ea10), replaced by a hook that records the call and returns what the real code would (x after the last
character if something is drawn inside the clip, else x).

The output holds only the cases and their results, no game asset. `tests/test_text_layout.cpp` replays the same cases with the
C++ port.

Usage:
    python3 tools/gen_text_layout_golden.py --game-dir <installation> --runtime <Runtime.exe>
"""

import argparse
import os
import struct
import sys

sys_path_dir = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, sys_path_dir)
from x86emu import Machine, MASK32, RET_SENTINEL, STACK_TOP  # noqa: E402

FONT_CODES = "IMDRPCSJV123L"
FONT_NAMES = ["MENUINTR", "MENUSAVE", "DIALOGUE", "DIALSELE", "PARCHEMI", "COMPUTER", "SNEAK", "JOURNAL", "VOIXOFF", "GENERIC1", "GENERIC2", "GENERIC3", "SMALL"]

TABLE = 0x4C7090
G_RES = 0x90E18C
G_CURRENT_FONT_DESC = 0x52F5FC
TEXT_ADDR = 0x7E000000
PARAMS_ADDR = 0x7E100000
TIMER_ADDR = 0x7E200000
FONT_BASE = 0x7D000000

def build(pe, game_dir, calls, state):
    m = Machine(pe)
    fonts_dir = os.path.join(game_dir, "FONTS")
    names = {n.lower(): n for n in os.listdir(fonts_dir)}
    fonts = {}
    for k, name in enumerate(FONT_NAMES):
        data = open(os.path.join(fonts_dir, names[name.lower() + ".fnt"]), "rb").read()
        m.load(FONT_BASE + k * 0x40000, data)
        m.write(TABLE + k * 0x14 + 0x10, FONT_BASE + k * 0x40000, 4)  # each descriptor's data pointer (filled by LoadFonts)
        fonts[ord(FONT_CODES[k])] = (data, k)
    m.write(G_CURRENT_FONT_DESC, 0, 4)

    m.fonts = fonts

    # stack probe (`CheckStackSpace`): on exit ESP = the probed function's entry ESP - EAX
    def probe_hook(mc):
        ret = mc.read(mc.reg["esp"], 4)
        entry = (mc.reg["esp"] + 4) & MASK32
        mc.reg["esp"] = (entry - mc.reg["eax"]) & MASK32
        mc.eip = ret

    m.hooks[0x4115C0] = probe_hook

    def timer_hook(mc):
        ret = mc.pop()
        mc.reg["eax"] = TIMER_ADDR
        mc.eip = ret

    m.hooks[0x42B5E0] = timer_hook

    def draw_hook(mc):
        ret = mc.pop()
        a = [mc.read(mc.reg["esp"] + 4 * i, 4) for i in range(9)]
        x, y, ptr = a[0], a[1], a[2]
        text = bytearray()
        while True:
            b = mc.rd8(ptr + len(text))
            if b == 0:
                break
            text.append(b)
        sx = lambda v: Machine.sign(v, 32)
        r, g, b, font, clip, prio = a[3] & 0xFF, a[4] & 0xFF, a[5] & 0xFF, sx(a[6]), a[7], a[8]
        calls.append((sx(x), sx(y), r, g, b, font, prio, bytes(text)))
        mc.reg["eax"] = draw_result(mc, state, sx(x), sx(y), bytes(text), font, clip)
        mc.eip = ret

    m.hooks[0x43EA10] = draw_hook
    return m


def font_entry(m, code):
    """Table entry (index) for a font code, like FindGlyphEntry: the first one when not found."""
    for k in range(13):
        if ord(FONT_CODES[k]) == code:
            return k
    return 0


def draw_result(m, state, x, y, text, font, clip):
    """DrawTextString's return value: x after the last character if a defined glyph falls inside the clip, else x."""
    width, height = state["width"], state["height"]
    low = width < 0x280 or height < 0x1E0
    entry = font_entry(m, ord("L") if low else font)
    data, _ = m.fonts[ord(FONT_CODES[entry])]
    adv = Machine.sign(m.read(TABLE + entry * 0x14 + 8, 2), 16)
    space = Machine.sign(m.read(TABLE + entry * 0x14 + 0xA, 2), 16)
    line = Machine.sign(m.read(TABLE + entry * 0x14 + 0xC, 2), 16)
    baseline = line - 2 if low else line
    if not text:
        return x
    if not clip:
        left, top, right, bottom = 0, 0, width, height
    else:
        L, T, R, B = [Machine.sign(m.read(a, 4), 32) for a in (0x907A14, 0x907A18, 0x907A08, 0x907A1C)]
        left, top, right, bottom = L, T, R, B
        if state["windowed"]:
            bottom += 2
        if width <= L or R < 0 or height <= T or bottom < 0:
            return x
        if L < 0:
            left = 0
        if width <= R:
            right = width - 1
        if T < 0:
            top = 0
        if height <= bottom:
            bottom = height - 1
    xmin, ymin, xmax, ymax = 1 << 31, 1 << 31, -(1 << 31), -(1 << 31)
    cur = x
    for ch in text:
        rec = struct.unpack_from("<Hhhh", data, ch * 8)
        if rec[0] == 0:
            end = cur + space
        else:
            top_ = rec[1] + y + baseline - rec[3]
            xmin = min(xmin, cur)
            end = cur + rec[2]
            xmax = max(xmax, end)
            ymin = min(ymin, top_)
            ymax = max(ymax, top_ + rec[3])
        cur = end + adv
    xmax, ymax = min(xmax, right), min(ymax, bottom)
    xmin, ymin = max(xmin, left), max(ymin, top)
    if not (xmin < xmax and ymin < ymax):
        return x
    return cur


def run_case(pe, game_dir, case):
    calls = []
    state = {"width": case["w"], "height": case["h"], "windowed": False}
    m = build(pe, game_dir, calls, state)
    m.write(G_RES, case["w"] | (case["h"] << 16), 4)
    m.write(TIMER_ADDR + 0x18, 1 if case["blink"] else 0, 4)
    text = case["text"] + b"\0"
    m.load(TEXT_ADDR, text)
    params_ptr = 0
    if case["params"] is not None:
        m.load(PARAMS_ADDR, case["params"])
        params_ptr = PARAMS_ADDR
    result = m.run(0x43F180, [case["x"], case["y"], case["right"], case["bottom"], TEXT_ADDR, params_ptr])
    return Machine.sign(result, 32), calls


def make_params(**kw):
    """The 0x40-byte parameter block (see `TextRenderParams`)."""
    b = bytearray(0x40)
    struct.pack_into("<I", b, 0, kw.get("flags", 0))
    for k, v in enumerate(kw.get("color", (0, 0, 0))):
        b[4 + k] = v
    struct.pack_into("<I", b, 8, kw.get("font", 0))
    struct.pack_into("<I", b, 0xC, kw.get("offsetX", 0))
    struct.pack_into("<I", b, 0x10, kw.get("offsetY", 0))
    struct.pack_into("<I", b, 0x14, kw.get("effect", 0))
    struct.pack_into("<I", b, 0x28, kw.get("priority", 0))
    struct.pack_into("<I", b, 0x2C, kw.get("section", 0))
    for k, v in enumerate(kw.get("sectionColor", (0, 0, 0))):
        b[0x30 + k] = v
    struct.pack_into("<I", b, 0x34, kw.get("sectionFont", 0))
    struct.pack_into("<I", b, 0x38, kw.get("sectionMode", 0))
    struct.pack_into("<I", b, 0x3C, kw.get("sectionEffect", 0))
    return bytes(b)


def cases():
    texts = [
        b"Welcome to Omikron, stranger. This city never sleeps and neither do the people who live in it.",
        b"Kay'l, I have been waiting for you for a long time. Please sit down and listen carefully.",
        b"One two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen",
        b"Line one\nLine two is a little longer than line one\n\nLine four",
        b"Supercalifragilisticexpialidocious and short words",
        b"{C}Centered title{G}\nthen left text that wraps over several lines of the box for sure",
        b"{D}Right aligned text that also wraps across lines{G} and back",
        b"{I255000000}red {I000255000}green {I000000255}blue{I255255255} white again and a long tail of plain words",
        b"before {fD}dialogue font {f2}generic two {f3}generic three {fL}small ",
        b"{B}blinking {B}steady {E5}effect",
        b"{L}bottom anchored text{M}middle anchored text{H}top anchored text",
        b"{X020030}positioned at twenty thirty percent{X060070} then sixty seventy",
        b"[first section][second section][third]",
        b"plain [bracketed] text [another one] end",
        b"{F}flush{C} center{D} right",
        b"a  b   c    d     e",
        b" leading space and trailing space ",
        b"{Z}unknown command {g}no-op and {}empty",
        b"",
        b"x",
        b"{I1",
        b"{I255000000}red [x] still red [y] and more text so that it wraps around the box",
        b"[one]{D}[two]{G}[three] mixed {C}[four] end",
    ]
    out = []
    n = 0
    for t in texts:
        for (w, h) in ((1280, 720), (320, 240)):
            for right in (140, 300, 620):
                for params in (None, make_params(flags=0x20, font=ord("D")), make_params(flags=0x20 | 0x4 | 0x800, font=ord("S"), priority=7 | 0, ),
                               make_params(flags=0x1 | 0x8 | 0x1000, color=(10, 200, 30)),
                               make_params(flags=0x200 | 0x20, font=ord("D"), section=1, sectionColor=(5, 6, 7), sectionFont=ord("M"), sectionMode=4),
                               make_params(flags=0x80 | 0x20, font=ord("J"), offsetX=3, offsetY=2),
                               make_params(flags=0x10000 | 0x20, font=ord("D")),
                               make_params(flags=0x40 | 0x20, font=ord("D")),
                               make_params(flags=0x4000 | 0x1 | 0x8000, color=(1, 2, 3), priority=9)):
                    for blink in (False, True):
                        if blink and n % 3:
                            continue
                        n += 1
                        out.append(dict(id=n, w=w, h=h, blink=blink, x=20, y=30 + (n % 5), right=right, bottom=400, text=t, params=params))
    return out


def fmt_bytes(b):
    return b.hex() if b else "-"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--runtime", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data", "text_layout_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(args.runtime)
    rows = []
    for case in cases():
        height, calls = run_case(pe, args.game_dir, case)
        enc = ";".join(f"{x},{y},{r},{g},{b},{f},{p},{fmt_bytes(t)}" for x, y, r, g, b, f, p, t in calls if t)
        rows.append("\t".join([str(case["id"]), str(case["w"]), str(case["h"]), "1" if case["blink"] else "0", str(case["x"]), str(case["y"]), str(case["right"]), str(case["bottom"]),
                               fmt_bytes(case["params"]), fmt_bytes(case["text"]), str(height), enc or "-"]))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# id\twidth\theight\tblink\tx\ty\tright\tbottom\tparameters (hex, 0x40 bytes)\ttext (hex)\treturned height\tcalls: x,y,r,g,b,font,priority,text(hex) separated by ;\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
