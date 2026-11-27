#!/usr/bin/env python3
"""Generates tests/data/ui_page_golden.tsv by EXECUTING the machine code of `Runtime.exe`'s `DrawUiNumber` (0x476040) (the page
background: black rectangle, one-block or tiled image) and `SetUiViewport` (0x476290) (the full-screen veil, `g_bGameActive`) on
every page (class) of the `ui_tables.cpp` tables, with variants of the class flags (+0x4C), screen, image and screen
id. The file holds only 64-bit FNV-1a fingerprints of the queued commands. `tests/test_ui_draw.cpp` replays the cases.

Usage:
    python3 tools/gen_ui_page_golden.py --game-dir <installation> --ui-tables <ui_tables.cpp>
"""

import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import gen_text_layout_golden as tl  # noqa: E402
import gen_ui_draw_golden as dg  # noqa: E402
import gen_ui_text_golden as ut  # noqa: E402
from gen_ui_text_golden import fnv1a  # noqa: E402

DRAW_NUMBER = 0x476040
SET_VIEWPORT = 0x476290
G_GAME_ACTIVE = 0x90E155


def class_addresses(path):
    src = open(path, encoding="utf-8").read()
    body = src[src.index("kClassDefs[]"):src.index("kClassDefCount")]
    return [int(a, 16) for a in re.findall(r"^    \{0x([0-9a-f]{8}),", body, re.M)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--ui-tables", required=True, help="generated ui_tables.cpp (tools/generate.py tables)")
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "ui_page_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    classes = class_addresses(args.ui_tables)
    screens = [(1280, 720), (640, 480), (960, 720), (800, 600), (320, 240)]
    bits = [0x800, 0x1000, 0x2000, 0x4000]
    rows = []
    n = 0
    for index, addr in enumerate(classes):
        base = pe.read(addr + 0x4C, 4)
        base = int.from_bytes(base, "little")
        rng = ut.Lcg(index * 31337 + 5)
        masks = [base] + [(base & ~0x7800) | (rng.next() & 0x7800) | 0x40000000 for _ in range(7)]
        for v, f4c in enumerate(masks):
            n += 1
            w, h = screens[(index + v) % len(screens)]
            image = (0, 0x55)[(index + v) % 4 != 0]
            screen_id = (0x1D, 0x1F)[(index + v) % 3 == 0]
            events = []
            m = dg.build(pe, args.game_dir, [], {"width": w, "height": h, "windowed": False}, events, [1, 1, 1], None, [])
            m.write(tl.G_RES, w | (h << 16), 4)
            m.write(ut.INSTANCE + 0x38, image, 4)
            m.write(ut.INSTANCE, screen_id, 4)
            m.write(addr + 0x4C, f4c, 4)
            m.write(G_GAME_ACTIVE, 0, 1)
            m.run(DRAW_NUMBER, [ut.INSTANCE, addr])
            m.run(SET_VIEWPORT, [ut.INSTANCE, addr])
            active = m.rd8(G_GAME_ACTIVE)
            rows.append("\t".join(map(str, [n, index, f4c, w, h, image, screen_id, "%016x" % fnv1a(b"".join(events)), len(events), active])))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# id\tclass\tclass flags +0x4C\twidth\theight\timage\tscreen\tfnv1a64(commands)\tcommand count\tg_bGameActive\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
