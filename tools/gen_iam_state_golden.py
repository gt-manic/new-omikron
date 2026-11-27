#!/usr/bin/env python3
"""Generates tests/data/iam_start_golden.tsv: the fingerprint of the `IAM\\START` scenario state.

The fingerprint is a 64-bit FNV-1a over `canonical_stream` (little-endian u32; each bit or 2-bit field is written
as 0..1 or 0..3, without the sign extension of the engine accessors); tests/test_iam_state.cpp rebuilds the same
stream. The buffer is zero-padded to 0x2000, as in memory. No game asset is written.

Usage:
    python3 tools/gen_iam_state_golden.py --game-dir <game dir>
"""

import argparse
import os
import struct
import sys

FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
MASK = (1 << 64) - 1
STATE_SIZE = 0x2000


def fnv1a(data):
    h = FNV_OFFSET
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & MASK
    return h


def u32(*values):
    return b"".join(struct.pack("<I", v & 0xFFFFFFFF) for v in values)


def canonical_stream(st, padded):
    d = padded
    out = bytearray(u32(*st.magic))
    names = ("vars", "area_scene", "placements", "spawns", "addresses", "zones")
    out += u32(*[st.counts[n] for n in names])
    out += u32(*[st.ptrs[n] for n in names])
    out += u32(*struct.unpack_from("<3i", d, 0x2C), struct.unpack_from("<i", d, 0x38)[0])
    out += u32(struct.unpack_from("<h", d, 0x586)[0], struct.unpack_from("<h", d, 0x588)[0],
               struct.unpack_from("<h", d, 0x3C + 0x110)[0])
    for off, n in ((0x350, 18), (0x374, 256), (0x574, 9)):
        out += u32(*struct.unpack_from(f"<{n}h", d, off))
    out += u32(*struct.unpack_from(f"<{st.counts['vars']}i", d, st.ptrs["vars"]))
    out += u32(*struct.unpack_from(f"<{st.counts['area_scene'] + 1}h", d, st.ptrs["area_scene"]))
    out += u32(*[st.two_bit(i) for i in range(st.counts["placements"])])
    for name in ("spawns", "addresses", "zones"):
        out += u32(*[st.bit(name, i) for i in range(st.counts[name])])
    out += d
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data",
                                                  "iam_start_golden.tsv"))
    args = ap.parse_args()

    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "ref"))
    import iam_state as T  # noqa: E402

    start = open(os.path.join(args.game_dir, "IAM", "START"), "rb").read()
    padded = start + b"\0" * (STATE_SIZE - len(start))
    st = T.parse_state(padded)
    c = st.counts
    row = (f"START\t{len(start)}\t{c['vars']}\t{c['area_scene']}\t{c['placements']}\t{c['spawns']}\t"
           f"{c['addresses']}\t{c['zones']}\t{fnv1a(canonical_stream(st, padded)):016x}")
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# file\tsize\tvariables\tarea_scene\tplacements\tspawns\taddresses\tzones\tfnv1a64(canonical stream)\n"
                + row + "\n")
    print(f"Wrote {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
