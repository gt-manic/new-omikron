#!/usr/bin/env python3
"""Generates tests/data/iam_global_golden.tsv: the fingerprint of decoded `IAM\\GLOBAL`.

Applies the conversions of `LoadGlobalGameData` (same camera formula as scenes: `ftol(x * 100 / 256 * 0.3937... - 1.0)`
for coordinates, `ftol(a * 0.087890625)` for signed angles; pair state becomes 1 when non-zero). The fingerprint is a
64-bit FNV-1a over `canonical_stream` (little-endian u32, signed integers extended to 32 bits, UTF-8 strings followed
by a null byte), rebuilt in tests/test_iam_global.cpp. No game asset is written.

Usage:
    python3 tools/gen_iam_global_golden.py --game-dir <game dir>
"""

import argparse
import os
import struct
import sys

FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
MASK = (1 << 64) - 1


def fnv1a(data):
    h = FNV_OFFSET
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & MASK
    return h


def u32(*values):
    return b"".join(struct.pack("<I", v & 0xFFFFFFFF) for v in values)


def text(raw):
    return raw.split(b"\0")[0].decode("cp1252", errors="replace").encode("utf-8") + b"\0"


def coordinate(raw):
    scaled = (raw * 100) & 0xFFFFFFFF
    if scaled >= 1 << 31:
        scaled -= 1 << 32
    return int(float(scaled) * 0.00390625 * 0.39370078740157477 - 1.0)


def angle(raw):
    return int(float(raw) * 0.087890625)


def canonical_stream(g):
    d = g.data
    out = bytearray(u32(*g.magic, g.counts["scripts"], g.counts["pairs"], g.counts["destinations"],
                        g.counts["cameras"]))
    for k in range(g.counts["scripts"]):
        o = g.ptrs["scripts"] + 8 * k
        out += u32(*struct.unpack_from("<Ihh", d, o))
    for k in range(g.counts["pairs"]):
        o = g.ptrs["pairs"] + 8 * k
        a, b, result, state = struct.unpack_from("<4h", d, o)
        out += u32(a, b, result, 1 if state else 0, state)
    for k in range(g.counts["destinations"]):
        o = g.ptrs["destinations"] + 0x24 * k
        addr, area = struct.unpack_from("<hh", d, o)
        out += u32(addr, area) + text(d[o + 4:o + 0x24])
    for k in range(g.counts["cameras"]):
        o = g.ptrs["cameras"] + 0x2C * k
        pos = struct.unpack_from("<3i", d, o)
        tgt = struct.unpack_from("<3i", d, o + 12)
        tag, mode, roll, fov, aim, pivot, s1, s2, s3, res = struct.unpack_from("<hHhhhhhhhh", d, o + 0x18)
        out += u32(*[coordinate(v) for v in pos], *[coordinate(v) for v in tgt])
        out += u32(*pos, *tgt)
        out += u32(tag, mode, angle(roll), angle(fov), roll, fov, aim, pivot, s1, s2, s3, res)
    out += u32(*struct.unpack_from("<16h", d, 0x20))
    out += u32(struct.unpack_from("<h", d, 0x40)[0], *struct.unpack_from("<3h", d, 0x42),
               struct.unpack_from("<h", d, 0x48)[0])
    out += d[0x4A:0x50]
    out += d
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data",
                                                  "iam_global_golden.tsv"))
    args = ap.parse_args()

    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "ref"))
    import iam_state as T  # noqa: E402

    g = T.parse_global(open(os.path.join(args.game_dir, "IAM", "GLOBAL"), "rb").read())
    c = g.counts
    row = f"GLOBAL\t{c['scripts']}\t{c['pairs']}\t{c['destinations']}\t{c['cameras']}\t{fnv1a(canonical_stream(g)):016x}"
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# file\tscripts\tpairs\tdestinations\tcameras\tfnv1a64(canonical stream)\n" + row + "\n")
    print(f"Wrote {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
