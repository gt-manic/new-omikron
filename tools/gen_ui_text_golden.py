#!/usr/bin/env python3
"""Generates tests/data/ui_text_golden.tsv by EXECUTING the machine code of `RenderUiTextElement` (0x476c70) (hence
`BuildUiElementRenderParams` (0x4769a0), `CopyUiElementDisplayText` (0x476860), the `GetTextLineByIndex` equivalent,
`ParseTextSection`, `ConfigureTextRenderer`, `FormatTextString`...) on every interface element of `Runtime.exe` (the static
tables in `ui_tables.cpp`), with variants of flags, screen, timer, scrolling and string table.

Around the code (`x86emu.py` interpreter): the `.FNT` fonts, the stack probe, `GetTimerSlot`, `DrawTextString` (a hook that
records the call), and the text providers other than `CopyUiElementDisplayText` (hooks writing a deterministic text, see
`provider_text`). The output holds only fingerprints (64-bit FNV-1a of the draw calls, parameter block and scrolling), no game
text. `tests/test_ui_text.cpp` replays the same cases with the C++ port.

Usage:
    python3 tools/gen_ui_text_golden.py --game-dir <installation> --ui-tables <ui_tables.cpp>
"""

import argparse
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
import gen_text_layout_golden as tl  # noqa: E402

CATEGORIES = ["Menu", "Options", "Save", "Pause", "Buy", "Sneak", "Lift", "Multip", "Term", "HScore"]
INSTANCE = 0x7E300000
PAGE = 0x7E400000
TEXTOBJ = 0x7E500000
G_MAXW = 0x6A5090
G_PARAMS = 0x6A4C60
G_INITIAL_CHAR = 0x657948
COPY_PROVIDER = 0x476860
FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3


def fnv1a(data):
    h = FNV_OFFSET
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & 0xFFFFFFFFFFFFFFFF
    return h


def provider_text(address, text_index):
    """Text filled by a provider other than CopyUiElementDisplayText (same computation on the C++ side): long for odd indices, to exercise wrapping and scrolling."""
    base = "P%x.%d" % (address, text_index)
    if text_index & 1:
        base += " the quick brown fox jumps over the lazy dog and keeps running across the wide open field until the sun goes down"
    return base


class Lcg:
    def __init__(self, seed):
        self.s = seed & 0xFFFFFFFF

    def next(self):
        self.s = (self.s * 1103515245 + 12345) & 0xFFFFFFFF
        return (self.s >> 16) & 0x7FFF


def parse_elements(path):
    src = open(path, encoding="utf-8").read()
    rows = re.findall(r"^    \{0x([0-9a-f]{8}), (0x[0-9a-f]{8}|-?\d+), (0|0x[0-9a-f]{8}), (0x[0-9a-f]+), (0|0x[0-9a-f]{8}), (-?\d+), (0x[0-9a-f]{8}), (0x[0-9a-f]{8}), (0x[0-9a-f]{8})\}",
                      src[src.index("kElementDefs"):src.index("kElementDefCount")], re.M)
    out = []
    for r in rows:
        ident = int(r[1], 0)
        if ident >= 0x80000000:
            ident -= 1 << 32
        out.append(dict(address=int(r[0], 16), id=ident, provider=int(r[2], 0), f30=int(r[6], 16), f34=int(r[7], 16), f38=int(r[8], 16)))
    return out


def build_machine(pe, game_dir, calls, state, providers):
    m = tl.build(pe, game_dir, calls, state)

    def make_provider_hook(address):
        def hook(mc):
            ret = mc.pop()
            elem = mc.read(mc.reg["esp"] + 4, 4)
            buf = mc.read(mc.reg["esp"] + 8, 4)
            text_index = Machine.sign(mc.read(elem + 0x1C, 2), 16)
            for i, b in enumerate((provider_text(address, text_index) + "\0").encode("latin1")):
                mc.wr8(buf + i, b)
            mc.eip = ret
        return hook

    def strncpy_hook(mc):
        """CRT `strncpy(dest, source, n)` (0x4115b2): copies up to the null byte then pads with zeros up to n; returns dest."""
        ret = mc.pop()
        dest, src, n = [mc.read(mc.reg["esp"] + 4 * i, 4) for i in range(3)]
        ended = False
        for i in range(n):
            b = 0 if ended else mc.rd8(src + i)
            if b == 0:
                ended = True
            mc.wr8(dest + i, b)
        mc.reg["eax"] = dest
        mc.eip = ret

    m.hooks[0x4115B2] = strncpy_hook
    for a in providers:
        m.hooks[a] = make_provider_hook(a)
    return m


def variants(rng, base):
    """Element flag words: as is, then combinations of the bits the draw code tests."""
    f30, f34, f38 = base
    out = [(f30, f34, f38)]
    g30 = [0x20000001, 0x20000002]
    g34 = [0x40000002, 0x40000004, 0x40000008, 0x40000200]
    g38 = [0x80000001, 0x80000002, 0x80000004, 0x80000008, 0x80000010, 0x80000020, 0x80000040, 0x80000080, 0x80000100, 0x80000200]
    for _ in range(9):
        a, b, c = f30, f34, f38
        for bit in g30:
            if rng.next() & 1:
                a ^= bit
        for bit in g34:
            if rng.next() & 1:
                b ^= bit
        for bit in g38:
            if rng.next() % 3 == 0:
                c ^= bit
        out.append((a, b, c))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--ui-tables", required=True, help="generated ui_tables.cpp (tools/generate.py tables)")
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "ui_text_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    runtime = os.path.join(args.game_dir, "Runtime.exe")
    pe = Pe(runtime)
    elements = parse_elements(args.ui_tables)
    providers = sorted({e["provider"] for e in elements if e["provider"] not in (0, COPY_PROVIDER)})

    iam = os.path.join(args.game_dir, "IAM")
    names = {n.lower(): n for n in os.listdir(iam)}
    categories = [c for c in CATEGORIES if c.lower() in names]
    screens = [(1280, 720), (640, 480), (320, 240), (800, 600)]

    rows = []
    n = 0
    for index, el in enumerate(elements):
        rng = Lcg(index * 7919 + 13)
        for v, (f30, f34, f38) in enumerate(variants(rng, (el["f30"], el["f34"], el["f38"]))):
            n += 1
            w, h = screens[(index + v) % len(screens)]
            timer1 = (index + v) & 1
            max_width = [0, 5, -3, 1000, 40][(index * 3 + v) % 5]
            category = categories[(index + 2 * v) % len(categories)]
            page_x, page_y = (n * 7) % 50, (n * 3) % 40
            calls = []
            state = {"width": w, "height": h, "windowed": False}
            m = build_machine(pe, args.game_dir, calls, state, providers)
            m.write(tl.G_RES, w | (h << 16), 4)
            m.write(tl.TIMER_ADDR + 0x18, timer1, 4)
            m.write(G_MAXW, max_width & 0xFFFFFFFF, 4)
            data = open(os.path.join(iam, names[category.lower()]), "rb").read()
            m.load(TEXTOBJ, data)
            m.write(INSTANCE + 0x30, TEXTOBJ, 4)
            m.write(INSTANCE + 0x34, len(data), 4)
            m.write(PAGE + 0x54, page_x, 2)
            m.write(PAGE + 0x56, page_y, 2)
            addr = el["address"]
            m.write(addr + 0x30, f30, 4)
            m.write(addr + 0x34, f34, 4)
            m.write(addr + 0x38, f38, 4)
            m.run(0x476C70, [INSTANCE, PAGE, addr])
            stream = bytearray(bytes(m.rd8(G_PARAMS + i) for i in range(0x40)))
            stream += struct.pack("<i", Machine.sign(m.read(G_MAXW, 4), 32))
            for x, y, r, g, b, font, prio, text in calls:
                if text:
                    stream += struct.pack("<iiBBBxiI", x, y, r, g, b, font, prio) + text + b"\0"
            rows.append("\t".join(map(str, [n, index, f30, f34, f38, w, h, timer1, max_width, category, page_x, page_y, "%016x" % fnv1a(stream), len(calls)])))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# id\telement\tf30\tf34\tf38\twidth\theight\ttimer 1\tmax scroll\tIAM category\tpage x\tpage y\tfnv1a64(parameter block, scroll, calls)\tcall count\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
