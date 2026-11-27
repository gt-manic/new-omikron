#!/usr/bin/env python3
"""Generates tests/data/iam_golden.tsv: fingerprints of the `IAM\\SCENE`, `AREA` and `DIALOG` containers and of the
`IAM\\OBJECT` catalogue.

Independent of the C++ (direct struct.unpack). For page-directory containers, the 64-bit FNV-1a covers, for each record in
order, `offset`, `size` (u32 little-endian) then its bytes. For `OBJECT`, it covers for each block the seven u16 fields (widened
to u32), then the three strings (CP1252 converted to UTF-8, each followed by a null byte). The output holds only fingerprints, no
game asset.

Usage:
    python3 tools/gen_iam_golden.py --game-dir <installation>
"""

import argparse
import os
import struct
import sys

FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
MASK = (1 << 64) - 1


def fnv1a(h, data):
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & MASK
    return h


def container(path):
    d = open(path, "rb").read()
    entries, pages, first = [], 0, None
    while True:
        for i in range(256):
            o, s = struct.unpack_from("<II", d, pages * 0x800 + i * 8)
            entries.append((o, s))
            if o or s:
                first = o if first is None else min(first, o)
        pages += 1
        if first is not None and first <= pages * 0x800:
            break
        assert pages < 64
    while entries and entries[-1] == (0, 0):
        entries.pop()
    h = FNV_OFFSET
    for o, s in entries:
        h = fnv1a(h, struct.pack("<II", o, s))
        h = fnv1a(h, d[o:o + s])
    return len(entries), h


def text(raw):
    return raw.split(b"\0")[0].decode("cp1252", errors="replace").encode("utf-8") + b"\0"


def objects(path):
    d = open(path, "rb").read()
    blocks = len(d) // 0x800
    h = FNV_OFFSET
    for i in range(blocks):
        b = d[i * 0x800:i * 0x800 + 0x518]
        fields = struct.unpack_from("<7H", b, 0)
        h = fnv1a(h, b"".join(struct.pack("<I", f) for f in fields))
        h = fnv1a(h, text(b[0x0E:0x18]) + text(b[0x18:0x38]) + text(b[0x118:0x518]))
    return blocks, h


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data",
                                                  "iam_golden.tsv"))
    args = ap.parse_args()
    iam = os.path.join(args.game_dir, "IAM")
    rows = []
    for name in ("SCENE", "AREA", "DIALOG"):
        n, h = container(os.path.join(iam, name))
        rows.append(f"{name}\tcontainer\t{n}\t{h:016x}")
    n, h = objects(os.path.join(iam, "OBJECT"))
    rows.append(f"OBJECT\tobjects\t{n}\t{h:016x}")
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# file\ttype\trecord_count\tfnv1a64\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} rows written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
