#!/usr/bin/env python3
"""Generates tests/data/iam_dialog_golden.tsv: a hash of the decoded dialogue for each of the 420 records of `IAM\\DIALOG`.

Parsing uses the reference parser `dialog` (header, entries, texts), plus direct reads of the cameras and the `LoadDialogFile`
conversion (position and target: `ftol(x * 100 / 256 * 0.3937007874015748 - 1.0)`; roll and field of view:
`ftol(x * 0.087890625)`, constants at 0x4bc008..0x4bc020). The hash is FNV-1a 64 over the canonical stream of
`canonical_stream` (little-endian u32, signed integers extended to 32 bits, UTF-8 strings followed by a NUL), rebuilt
identically in tests/test_iam_dialog.cpp. No game asset is written.

Usage:
    python3 tools/gen_iam_dialog_golden.py --game-dir <installation>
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
    """LoadDialogFile conversion of a coordinate (m x 256 -> engine units)."""
    scaled = (raw * 100) & 0xFFFFFFFF  # 32-bit LEA / SHL
    if scaled >= 1 << 31:
        scaled -= 1 << 32
    v = float(scaled) * 0.00390625 * 0.39370078740157477 - 1.0
    return int(v)  # truncation toward zero, like _ftol


def angle(raw):
    return int(float(raw) * 0.087890625)


def canonical_stream(D, rec):
    d = rec.data
    owner, n_entries, n_cameras = struct.unpack_from("<3h", d, 0)
    out = bytearray(u32(owner, n_entries, n_cameras))
    for e in rec.entries:
        out += u32(*e.cond, *e.script, 0)  # the text offset is dropped: the strings replace it
        for s in e.strings:
            out += s.encode("latin1").decode("cp1252", errors="replace").encode("utf-8") + b"\0"
        out += u32(*e.next_ids, e.id) + text(e.voice.encode("latin1")) + u32(*e.cams_menu, *e.cams_line)
    cam_at = 8 + n_entries * 0x40
    for k in range(n_cameras):
        b = cam_at + k * 0x2C
        pos = struct.unpack_from("<3i", d, b)
        tgt = struct.unpack_from("<3i", d, b + 12)
        tag, mode, roll, fov, aim, pivot, s1, s2, s3, res = struct.unpack_from("<hHhhhhhhhh", d, b + 0x18)
        out += u32(*[coordinate(v) for v in pos], *[coordinate(v) for v in tgt])
        out += u32(*pos, *tgt)
        out += u32(tag, mode, angle(roll), angle(fov), roll, fov, aim, pivot, s1, s2, s3, res)
    out += d  # record bytes (scripts and texts included)
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data",
                                                  "iam_dialog_golden.tsv"))
    args = ap.parse_args()

    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "ref"))
    import dialog as D  # noqa: E402
    import iam_scene as S  # noqa: E402

    data, index = S.load_index(os.path.join(args.game_dir, "IAM", "DIALOG"))
    rows = []
    for i, (offset, size) in sorted(index.items()):
        rec = D.parse_record(i, data[offset:offset + size])
        rows.append(f"{i}\t{len(rec.entries)}\t{len(rec.cameras)}\t{fnv1a(canonical_stream(D, rec)):016x}")

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# index\tentry_count\tcamera_count\tfnv1a64(canonical dialogue stream)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} dialogues written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
