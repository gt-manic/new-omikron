#!/usr/bin/env python3
"""Generates tests/data/best_times_golden.tsv by running the `Runtime.exe` machine code of `InsertSortedTagStat`
(0x409370), which inserts a time into the best-times ranking (`DAT_0090e454`, 4 pages of 5 entries of 0x24 bytes) for
tag opcode 0x8E. Each case: a starting page (five name and time entries from an LCG, some empty), a 32-byte name, a time
and the page index; the file keeps the page before and after (the other pages are checked unchanged here). No game data.
`tests/test_best_times.cpp` replays the cases with `GameSettings::insertBestTime`.

Usage:
    python3 tools/gen_best_times_golden.py --game-dir <install>
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402

INSERT_SORTED = 0x409370
TABLE = 0x90E454
RECORD = 0x20000000
MASK64 = 0xFFFFFFFFFFFFFFFF


class Prng:
    def __init__(self, seed):
        self.s = seed & MASK64

    def next(self):
        self.s = (self.s * 6364136223846793005 + 1442695040888963407) & MASK64
        return self.s >> 32


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "best_times_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    rows = []
    for n in range(300):
        rng = Prng(0x8E000 + n)
        page = rng.next() % 4
        filled = rng.next() % 6  # how many page entries are filled (the first ones: a ranking is sorted with no gaps)
        times = sorted(rng.next() % 5 for _ in range(filled))
        tied = rng.next() % 3 == 0
        entries = []
        for i in range(5):
            if i < filled:
                name = bytes([0x41 + rng.next() % 26]) + bytes(0x41 + rng.next() % 26 for _ in range(rng.next() % 10)) + b"\0"
                t = (times[i] * 1000 + (0 if tied else rng.next() % 1000))
            else:
                name = b"\0"
                t = rng.next() % 3 * (rng.next() % 2)  # an empty entry may keep a stale time
            entries.append(name.ljust(32, b"\0") + struct.pack("<i", t))
        name = bytes([0x41 + rng.next() % 26]) + bytes(0x61 + rng.next() % 26 for _ in range(rng.next() % 12)) + b"\0"
        name = name.ljust(32, b"\0")
        time = rng.next() % 6000
        if tied and filled:
            time = struct.unpack("<i", entries[rng.next() % filled][32:])[0]
        m = Machine(pe)
        other = {p: bytes(rng.next() & 0xFF for _ in range(0xB4)) for p in range(4) if p != page}
        for p, data in other.items():
            m.load(TABLE + p * 0xB4, data)
        m.load(TABLE + page * 0xB4, b"".join(entries))
        m.load(RECORD, name)
        m.run(INSERT_SORTED, [RECORD, time & 0xFFFFFFFF, page])
        after = bytes(m.rd8(TABLE + page * 0xB4 + i) for i in range(0xB4))
        for p, data in other.items():
            assert bytes(m.rd8(TABLE + p * 0xB4 + i) for i in range(0xB4)) == data, "best times: another page changed"
        rows.append("\t".join(map(str, [n, page, time, name.hex(), b"".join(entries).hex(), after.hex()])))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# case, page, time, name (32 bytes, hex), page before (5 x 0x24 bytes), page after (InsertSortedTagStat run)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
