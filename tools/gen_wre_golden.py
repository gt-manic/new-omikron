#!/usr/bin/env python3
"""Generates tests/data/wre_golden.tsv: an independent decoder of the radar maps `RADAR\\*.WRE`, run on the 15 installed files.

Per file: the name, then `coupé` if the size is below `8 + 12 x vertices + 4 x segments` (or a segment index is out of range),
otherwise the vertex count, segment count and FNV-1a 64 hash of the canonical form (three floats per vertex, then two `u16`
per segment, all little-endian). `tests/test_radar.cpp` checks `formats::parseWre` against it.

Usage:
    python3 tools/gen_wre_golden.py --game-dir <installation>
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def fnv1a(data):
    h = 0xCBF29CE484222325
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "wre_golden.tsv"))
    args = ap.parse_args()
    folder = os.path.join(args.game_dir, "RADAR")
    rows = []
    for name in sorted(os.listdir(folder), key=str.upper):
        with open(os.path.join(folder, name), "rb") as f:
            data = f.read()
        vcount, scount = struct.unpack_from("<II", data, 0)
        if len(data) < 8 + 12 * vcount + 4 * scount:
            rows.append(f"{name}\tcoupé")
            continue
        segs = [struct.unpack_from("<2H", data, 8 + 12 * vcount + 4 * i) for i in range(scount)]
        if any(a >= vcount or b >= vcount for a, b in segs):
            rows.append(f"{name}\tcoupé")
            continue
        canon = data[8:8 + 12 * vcount] + b"".join(struct.pack("<2H", a, b) for a, b in segs)
        rows.append(f"{name}\t{vcount}\t{scount}\t{fnv1a(canon):016x}")
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write('# file, vertex count, segment count, fnv1a64(vertices then segments); "coupé": the file is rejected\n')
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} files written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
