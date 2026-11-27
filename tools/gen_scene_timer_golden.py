#!/usr/bin/env python3
"""Generates tests/data/scene_timer_golden.tsv by EXECUTING the machine code of `Runtime.exe`'s `DrawSceneTimerPage` (0x4adad0)
(the best-times ranking of I2D screen 0x24, with `ConvertMsToTimeParts` (0x42b8e0), `CopyCurrentObjectEntryName` (0x478d60),
`FetchTimerSlotFlags` (0x42b5f0), `BuildUiElementRenderParams`, `ConfigureTextRenderer`...) on the REAL element 0x004e2280, with
the REAL `IAM\\HScore` string table, a synthetic ranking (5 entries of the chosen page: names of any length, some empty, times
from 0 to several hours), an instance page, an element box, a screen, and a pending message or none. The file keeps only the
synthetic entries and 64-bit FNV-1a fingerprints of the drawn text, no game data. `tests/test_scene_timer.cpp` replays the cases
with the port.

Usage:
    python3 tools/gen_scene_timer_golden.py --game-dir <installation>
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
import gen_ui_screens_golden as sg  # noqa: E402
from gen_ui_text_golden import fnv1a, Lcg  # noqa: E402

ELEMENT, FUNCTION = 0x4E2280, 0x4ADAD0
TABLE, MESSAGE = 0x90E454, 0x6A4CA0
SCREENS = [(1280, 720), (640, 480), (960, 720), (800, 600), (320, 240)]
NAMES = [b"", b"KAY'L", b"AHRIMAN", b"Jenna", b"A very long character name over thirty chars", b"X"]


def text_of(calls):
    out = bytearray()
    for x, y, r, g, b, font, prio, t in calls:
        if t:
            out += struct.pack("<iiBBBxiI", x, y, r, g, b, font, prio) + t + b"\0"
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "scene_timer_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    iam = os.path.join(args.game_dir, "IAM")
    names = {n.lower(): n for n in os.listdir(iam)}
    text = open(os.path.join(iam, names["hscore"]), "rb").read()
    rng = Lcg(15102027)
    rows = []
    for n in range(240):
        w, h = SCREENS[rng.next() % len(SCREENS)]
        page_index = rng.next() % 4
        calls, events = [], []
        m = sg.build(pe, args.game_dir, calls, {"width": w, "height": h, "windowed": False}, events)
        m.write(tl.G_RES, w | (h << 16), 4)
        m.write(dg.TIMER_BASE + 1 * 0x28 + 0x18, rng.next() & 1, 4)
        m.write(dg.TIMER_BASE + 2 * 0x28 + 0x18, 0x80, 4)
        m.write(ut.G_MAXW, 0, 4)
        m.load(ut.TEXTOBJ, text)
        m.write(ut.INSTANCE + 0x1C, 0x4E22F0, 4)
        m.write(ut.INSTANCE + 0x04, page_index, 4)
        m.write(ut.INSTANCE + 0x30, ut.TEXTOBJ, 4)
        m.write(ut.INSTANCE + 0x34, len(text), 4)
        page_x, page_y = rng.next() % 200 - 40, rng.next() % 200 - 40
        m.write(ut.PAGE + 0x54, page_x & 0xFFFF, 2)
        m.write(ut.PAGE + 0x56, page_y & 0xFFFF, 2)
        ex, ey, ew, eh = [(120, 0, 400, 480), (rng.next() % 200, rng.next() % 100, 100 + rng.next() % 500, 100 + rng.next() % 380)][rng.next() % 2]
        for off, v in ((0, ex), (2, ey), (4, ew), (6, eh)):
            m.write(ELEMENT + off, v & 0xFFFF, 2)
        # the page's ranking: five entries (32-byte name, time), sometimes empty ones
        entries = []
        for i in range(5):
            name = NAMES[rng.next() % len(NAMES)][:31]
            t = [0, rng.next() % 1000, rng.next() * 100, rng.next() * 1000 + rng.next(), 3599999, 3600000 + rng.next() * 37][rng.next() % 6]
            entries.append(name.ljust(32, b"\0") + struct.pack("<i", t))
        page_bytes = b"".join(entries)
        m.load(TABLE + page_index * 0xB4, page_bytes)
        message = [None, b"New record!", b"A message longer than the box is wide, to make it wrap on a few lines of text"][rng.next() % 3]
        if message is not None:
            m.write(dg.TIMER_BASE + 0x0C, 1, 4)  # `FetchTimerSlotFlags(GetTimerSlot(0), 1)`
            m.load(MESSAGE, message + b"\0")
        m.run(FUNCTION, [ut.INSTANCE, ut.PAGE, ELEMENT])
        rows.append("\t".join(map(str, [n, w, h, page_index, page_x, page_y, ex, ey, ew, eh, page_bytes.hex(), "-" if message is None else message.hex(), "%016x" % fnv1a(text_of(calls)), len(text_of(calls))])))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# case, screen width and height, instance page, page x and y, element x y width height, ranking page (5 x 0x24 bytes, hex), message (hex, -: none), fnv1a64(text), bytes\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
