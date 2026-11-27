#!/usr/bin/env python3
"""Generates tests/data/fnt_golden.tsv: a fingerprint of each of the 13 `FONTS\\*.FNT` fonts.

Reads the format independently: 256 records `{u16 offset/8; i16 y; i16 width; i16 height}`, then the pixels of the defined
glyphs (non-zero first word). The fingerprint is a 64-bit FNV-1a over, for each code 0 to 255, the four record words (u32
little-endian each) followed, if the glyph is defined, by its width x height bytes. The output holds only fingerprints, no game
asset.

Usage:
    python3 tools/gen_fnt_golden.py --game-dir <installation>
"""

import argparse
import os
import struct
import sys

NAMES = ["MENUINTR", "MENUSAVE", "DIALOGUE", "DIALSELE", "PARCHEMI", "COMPUTER", "SNEAK", "JOURNAL", "VOIXOFF", "GENERIC1", "GENERIC2", "GENERIC3", "SMALL"]
FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
MASK = (1 << 64) - 1


def fnv1a(data):
    h = FNV_OFFSET
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & MASK
    return h


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data", "fnt_golden.tsv"))
    args = ap.parse_args()

    fonts = os.path.join(args.game_dir, "FONTS")
    files = {n.lower(): n for n in os.listdir(fonts)}
    rows = []
    for name in NAMES:
        data = open(os.path.join(fonts, files[name.lower() + ".fnt"]), "rb").read()
        stream = bytearray()
        defined = 0
        for code in range(256):
            off, y, w, h = struct.unpack_from("<Hhhh", data, code * 8)
            stream += struct.pack("<IIII", off, y & 0xFFFFFFFF, w & 0xFFFFFFFF, h & 0xFFFFFFFF)
            if off:
                defined += 1
                stream += data[off * 8:off * 8 + w * h]
        rows.append(f"{name}\t{len(data)}\t{defined}\t{fnv1a(stream):016x}")

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# font\tfile size\tdefined glyphs\tfnv1a64(records and pixels)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} fonts written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
