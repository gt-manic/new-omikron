#!/usr/bin/env python3
"""Generates tests/data/save_text_golden.tsv by running the machine code of `FormatSaveSlotListText` 0x47bc30 and `CopyStartMenuFooterChar` 0x47be50.

This covers `FormatUiListEntryText` 0x47bcb0, `FindNthSaveSlotByName` 0x408d20, `FormatSaveDateString` 0x41e690,
`FormatSaveTimeString` 0x41e6e0 and `GetTextLineByIndex` 0x4767e0, on a synthetic slot table (made-up names, dates, times,
labels), the screen strings (`IAM\\Menu` or `IAM\\Save`), and varied indices, save counts and time units.

Only the C library functions (`sprintf`, `strncmp`, `_strupr`) are Python hooks. The output keeps the inputs and the FNV-1a 64
hash of the rendered text, no game data. `tests/test_save_slot_text.cpp` replays the cases on the engine.

Usage:
    python3 tools/gen_save_text_golden.py --game-dir <installation>
"""

import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
from gen_ui_text_golden import fnv1a, Lcg  # noqa: E402

SPRINTF, STRNCMP, STRUPR = 0x4115AC, 0x4115B8, 0x4BBBD6
LIST_TEXT, FOOTER = 0x47BC30, 0x47BE50
INSTANCE, TEXTOBJ, OUT = 0x7E300000, 0x7E500000, 0x7E600000
SLOT_TABLE, SELECTED, SAME, CURRENT, TYPED = 0x69BDC0, 0x4CEBAC, 0x657968, 0x657970, 0x69BDA0
PADDING, FOOTER_CHAR = 0x657998, 0x65799C
UNIT_A, UNIT_B, UNIT_C = 0x4E7E98, 0x4E7E90, 0x4E7E94
OVERWRITE_PAGE = 0x4CF3B8


def cstr(m, a):
    out = bytearray()
    while m.rd8(a + len(out)):
        out.append(m.rd8(a + len(out)))
    return bytes(out)


def c_div(a, b):  # C division: toward zero
    q = abs(a) // abs(b)
    return q if (a < 0) == (b < 0) else -q


def add_crt_hooks(m):
    """Python hooks for the C library functions called by the emulated code: `sprintf`, `strncmp`, `_strupr`."""

    def ret(mc):
        return mc.pop()

    def sprintf(mc):
        r = ret(mc)
        args = [mc.read(mc.reg["esp"] + 4 * i, 4) for i in range(8)]
        dest, fmt = args[0], cstr(mc, args[1]).decode("latin1")
        values, out, k, i = args[2:], "", 0, 0
        while i < len(fmt):
            if fmt[i] != "%":
                out += fmt[i]
                i += 1
                continue
            spec = fmt[i + 1:i + 4]
            if spec.startswith("s"):
                out += cstr(mc, values[k]).decode("latin1")
                i += 2
            elif spec.startswith("02d") or spec.startswith("03d"):
                out += ("%" + spec[:3]) % Machine.sign(values[k], 32)
                i += 4
            elif spec.startswith("d"):
                out += "%d" % Machine.sign(values[k], 32)
                i += 2
            else:
                raise RuntimeError("sprintf: unhandled format " + fmt)
            k += 1
        for j, b in enumerate((out + "\0").encode("latin1")):
            mc.wr8(dest + j, b)
        mc.reg["eax"] = len(out)
        mc.eip = r

    def strncmp(mc):
        r = ret(mc)
        a, b, n = [mc.read(mc.reg["esp"] + 4 * i, 4) for i in range(3)]
        res = 0
        for i in range(n):
            x, y = mc.rd8(a + i), mc.rd8(b + i)
            if x != y:
                res = -1 if x < y else 1
                break
            if x == 0:
                break
        mc.reg["eax"] = res & 0xFFFFFFFF
        mc.eip = r

    def strupr(mc):
        r = ret(mc)
        a = mc.read(mc.reg["esp"], 4)
        i = 0
        while mc.rd8(a + i):
            c = mc.rd8(a + i)
            if 0x61 <= c <= 0x7A:
                mc.wr8(a + i, c - 32)
            i += 1
        mc.reg["eax"] = a
        mc.eip = r

    m.hooks[SPRINTF], m.hooks[STRNCMP], m.hooks[STRUPR] = sprintf, strncmp, strupr
    return m


def build(pe):
    return add_crt_hooks(Machine(pe))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "save_text_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    iam = os.path.join(args.game_dir, "IAM")
    names = {n.lower(): n for n in os.listdir(iam)}
    texts = {0x1D: open(os.path.join(iam, names["menu"]), "rb").read(), 0x1E: open(os.path.join(iam, names["save"]), "rb").read(), 5: open(os.path.join(iam, names["term"]), "rb").read()}
    pool = ["Alice", "Bob", "Chloe", "Dmitri"]
    labels = ["kay'l 669", "Ix-Fa 3", "a", "x" * 31, "Mixed Case 42"]
    rng = Lcg(2026)
    rows = []
    for n in range(600):
        screen = [0x1D, 0x1E, 0x1D, 0x1E, 5][n % 5]
        overwrite = rng.next() % 3 == 0
        current = pool[rng.next() % len(pool)]
        typed = ["", "NewName", "x" * 20][rng.next() % 3]
        padding = 0 if rng.next() % 4 else 0x41
        units = [3600000, 3600000, 1234567, 100000, 20000, 7200000][rng.next() % 6]
        entries = []
        for i in range(256):
            if rng.next() % 5 == 0:
                entries.append((pool[rng.next() % len(pool)], rng.next() * 97 + rng.next() % 41 * 13 if rng.next() % 4 else rng.next() % 5, rng.next() * 211 % (units * 3), labels[rng.next() % len(labels)]))
            else:
                entries.append(("", 0, 0, ""))
        same = sum(1 for e in entries if e[0] == current)
        selected = [-1, 0, 1, 2, same - 1, same, same + 1, same + 3][rng.next() % 8]
        if selected >= 0 and selected < same and same == 0:
            selected = -1
        m = build(pe)
        for i, (name, date, tm, label) in enumerate(entries):
            base = SLOT_TABLE + i * 0x48
            m.load(base, name.encode()[:0x20].ljust(0x20, b"\0"))
            m.write(base + 0x20, date, 4)
            m.write(base + 0x24, tm, 4)
            m.load(base + 0x28, label.encode()[:0x20].ljust(0x20, b"\0"))
        m.load(CURRENT, current.encode() + b"\0")
        m.load(TYPED, typed.encode() + b"\0")
        m.write(SELECTED, selected & 0xFFFFFFFF, 4)
        m.write(SAME, same, 4)
        m.write(PADDING, padding, 1)
        a = c_div(units, 21)
        b = c_div(a, 15)
        m.write(UNIT_A, a, 4)
        m.write(UNIT_B, b, 4)
        m.write(UNIT_C, c_div(b, 33), 4)
        data = texts[screen]
        m.load(TEXTOBJ, data)
        m.write(INSTANCE, screen, 4)
        m.write(INSTANCE + 0x1C, OVERWRITE_PAGE if overwrite else 0x4CF2E8, 4)
        m.write(INSTANCE + 0x30, TEXTOBJ, 4)
        m.write(INSTANCE + 0x34, len(data), 4)
        m.run(LIST_TEXT, [INSTANCE, 0, OUT])
        text = cstr(m, OUT)
        used = [e for e in entries if e[0] == current]
        rows.append("\t".join(map(str, [n, "%x" % screen, int(overwrite), selected, same, units, current, typed, padding, "%016x" % fnv1a(text), len(text),
                                       ";".join("%d|%d|%s" % (e[1], e[2], e[3]) for e in used)])))
    m = build(pe)
    m.write(FOOTER_CHAR, 0, 1)
    m.run(FOOTER, [0, 0, OUT])
    assert m.rd8(OUT) == 0
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# id\tscreen\toverwrite\tselected index\tsame name\tunits per hour\tcurrent name\ttyped name\tpadding byte\tfnv1a64(text)\tlength\tcurrent name slots (date|time|label;...)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
