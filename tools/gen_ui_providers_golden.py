#!/usr/bin/env python3
"""Generates tests/data/ui_providers_golden.tsv by RUNNING the machine code of element text providers:
`FormatSneakClockText` (0x49e090, game date and time) and `FormatCharacterStatText` (0x4aef10, element label and stat 4
of the active character), with `CopyUiElementDisplayText`, `FormatSaveDateString` / `FormatSaveTimeString` run for real.

Environment: as in `gen_ui_text_golden.py` (fonts, string tables), plus the C library hooks of `gen_save_text_golden.py`
and `FetchCharacterStatValue` (0x42b1c0, hooked to return the given value). The output keeps only the inputs and the
64-bit FNV-1a of the text; `tests/test_ui_providers.cpp` replays the cases.

Usage:
    python3 tools/gen_ui_providers_golden.py --game-dir <game dir>
"""

import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
import gen_ui_text_golden as ut  # noqa: E402
import gen_save_text_golden as st  # noqa: E402
from gen_ui_text_golden import fnv1a, Lcg  # noqa: E402

CLOCK, STAT, FETCH_STAT = 0x49E090, 0x4AEF10, 0x42B1C0
G_CLOCK, G_MS, G_UNITS = 0x4C2BD4, 0x4C2BD0, 0x4C2C0C
STAT_ELEMENT = 0x4E3840
OUT = 0x7E600000


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "ui_providers_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    iam = os.path.join(args.game_dir, "IAM")
    names = {n.lower(): n for n in os.listdir(iam)}
    sneak = open(os.path.join(iam, names["sneak"]), "rb").read()
    rng = Lcg(14102026)
    rows = []

    def machine():
        m = ut.build_machine(pe, args.game_dir, [], {"width": 640, "height": 480, "windowed": False}, [])
        st.add_crt_hooks(m)
        return m

    for n in range(200):  # Sneak clock
        m = machine()
        clock = rng.next() * 91 + rng.next()
        ms = rng.next() * 2897 + rng.next()
        units = [3600000, 3600000, 1234567, 100000][rng.next() % 4]
        m.write(G_CLOCK, clock, 4)
        m.write(G_MS, ms, 4)
        m.write(G_UNITS, units, 4)
        a = st.c_div(units, 21)
        b = st.c_div(a, 15)
        m.write(st.UNIT_A, a, 4)
        m.write(st.UNIT_B, b, 4)
        m.write(st.UNIT_C, st.c_div(b, 33), 4)
        m.run(CLOCK, [0, 0, OUT])
        text = st.cstr(m, OUT)
        rows.append("\t".join(map(str, ["clock", n, clock, ms, units, "%016x" % fnv1a(text), len(text)])))
    for n in range(100):  # stat 4
        m = machine()
        stat = rng.next() % 3000 - 5
        flags = [(0, 0x40000018, 0x80000011), (0x20000001, 0x40000018, 0x80000211), (0, 0x40000200, 0x80000001)][rng.next() % 3]

        def fetch(mc, value=stat):
            mc.eip = mc.pop()
            mc.reg["eax"] = value & 0xFFFFFFFF

        m.hooks[FETCH_STAT] = fetch
        m.load(ut.TEXTOBJ, sneak)
        m.write(ut.INSTANCE + 0x30, ut.TEXTOBJ, 4)
        m.write(ut.INSTANCE + 0x34, len(sneak), 4)
        m.write(STAT_ELEMENT + 0x30, flags[0], 4)
        m.write(STAT_ELEMENT + 0x34, flags[1], 4)
        m.write(STAT_ELEMENT + 0x38, flags[2], 4)
        m.run(STAT, [ut.INSTANCE, STAT_ELEMENT, OUT])
        text = st.cstr(m, OUT)
        rows.append("\t".join(map(str, ["stat", n, stat, flags[0], flags[1], flags[2], "%016x" % fnv1a(text), len(text)])))
    # `GetMenuEntryHelpText` (0x4af5d0): the line asked from `GetTextLineByIndex` (the hook records the 16-bit index), -1 if none
    help_fn, timer_table, widget = 0x4AF5D0, 0x4C3EA0, 0x4E3FE0
    for n in range(400):
        m = machine()
        asked = []

        def line_hook(mc, asked=asked):
            mc.eip = mc.pop()
            a = [mc.read(mc.reg["esp"] + 4 * i, 4) for i in range(4)]
            asked.append((Machine.sign(a[2] & 0xFFFF, 16), Machine.sign(a[3], 32)))

        m.hooks[0x4767E0] = line_hook
        m.hooks.pop(0x42B5E0, None)  # real `GetTimerSlot`: timer table at 0x4c3ea0
        mode = rng.next() % 9
        terminal = rng.next() % 3 != 0
        t6, t5 = rng.next() & 1, rng.next() & 1
        index = rng.next() % 11
        value = rng.next() % 40 - 5
        m.write(ut.INSTANCE + 4, mode, 4)
        m.write(ut.INSTANCE + 0x1C, 0x4E4108 if terminal else 0x4E41F0, 4)
        for slot, armed in ((6, t6), (5, t5)):
            flags = m.read(timer_table + slot * 0x28 + 0xC, 4)
            m.write(timer_table + slot * 0x28 + 0xC, (flags & ~1) | armed, 4)
        m.write(widget + 2, index, 2)
        elements = m.read(widget + 0xC, 4)
        m.write(m.read(elements + index * 4, 4) + 0x3C, value & 0xFFFFFFFF, 4)
        m.run(help_fn, [ut.INSTANCE, 0, OUT])
        rows.append("\t".join(map(str, ["help", n, mode, int(terminal), t6, t5, value, asked[0][0] if asked else -1, asked[0][1] if asked else 0, len(asked)])))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# clock: case, clock, game time, units per hour, fnv1a64, length; stat: case, value, f30, f34, f38, fnv1a64, length; help: case, mode, main menu class, timer 6, timer 5, entry +0x3c, asked line (-1: none), section, call count\n")
        f.write("\n".join(rows) + "\n")
    print(f"Wrote {len(rows)} cases to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
