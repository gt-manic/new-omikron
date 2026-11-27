#!/usr/bin/env python3
"""Generates tests/data/animation_golden.tsv: a hash of each `.ANI` / `.3DA` in `ANIMS\\` and of each `SCX` (embedded 3DA banks).

Parsing uses the reference parsers `ani_ctl` (`parse_ani`, `parse_bank`) and `scx`, plus direct reads of the fields they do not
decode (`.ANI` class record). The hash is FNV-1a 64 over the canonical stream built by `bank_stream` and `ani_stream`
(little-endian u32, floats by their bits, UTF-8 strings followed by a NUL), rebuilt identically in tests/test_animation.cpp.
No game asset is written.

Usage:
    python3 tools/gen_animation_golden.py --game-dir <installation>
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


def f32(*values):
    return b"".join(struct.pack("<f", v) for v in values)


def text(raw):
    return raw.split(b"\0")[0].decode("cp1252", errors="replace").encode("utf-8") + b"\0"


def bank_stream(bank, raw_names):
    """A bank: frames, tracks (id, name, translation keys, rotation keys)."""
    out = bytearray(u32(bank.nframes, len(bank.tracks)))
    for t, raw_name in zip(bank.tracks, raw_names):
        out += u32(t.track_id) + text(raw_name)
        out += u32(len(t.pos))
        for p in t.pos:
            out += f32(*p)
        out += u32(len(t.rot))
        for q in t.rot:
            out += f32(*q)
    return bytes(out)


def raw_track_names(d, offset, n_nodes):
    return [d[offset + 8 + i * 0x28 + 4: offset + 8 + i * 0x28 + 0x18] for i in range(n_nodes)]


def bank_at(ref, d, offset):
    bank = ref.parse_bank(d, offset)
    n_nodes = struct.unpack_from("<I", d, offset + 4)[0]
    return bank, raw_track_names(d, offset, n_nodes)


def ani_stream(ref, d):
    classes, _ = ref.parse_ani(d)
    out = bytearray(u32(len(classes)))
    for i, (cid, recs) in enumerate(classes):
        base = 8 + i * 0x18
        flags, = struct.unpack_from("<I", d, base + 8)
        w0, w1 = struct.unpack_from("<2H", d, base + 0x0C)
        duration, = struct.unpack_from("<h", d, base + 0x10)
        out += u32(cid, flags, w0, w1, duration & 0xFFFFFFFF, len(recs))
        for r in recs:
            ia, ib = struct.unpack("<2h", struct.pack("<I", r.f5))
            out += u32(r.kind, r.id, r.f3, r.f4, ia & 0xFFFFFFFF, ib & 0xFFFFFFFF)
            out += text(d[r.off + 0x1C: r.off + 0x24])
            tab, = struct.unpack_from("<I", d, r.off + 8)
            if tab:
                bank, names = bank_at(ref, d, tab)
                out += u32(1) + bank_stream(bank, names)
            else:
                out += u32(0)
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data", "animation_golden.tsv"))
    args = ap.parse_args()

    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "ref"))
    import ani_ctl as A  # noqa: E402
    import scx as S  # noqa: E402

    rows = []
    anims = os.path.join(args.game_dir, "ANIMS")
    for name in sorted(os.listdir(anims)):
        ext = os.path.splitext(name)[1].lower()
        if ext not in (".ani", ".3da"):
            continue
        d = open(os.path.join(anims, name), "rb").read()
        if ext == ".ani":
            classes, _ = A.parse_ani(d)
            count = sum(len(r) for _, r in classes)
            rows.append(f"ANIMS/{name}\t{count}\t{fnv1a(ani_stream(A, d)):016x}")
        else:
            bank, names = bank_at(A, d, 0)
            rows.append(f"ANIMS/{name}\t1\t{fnv1a(bank_stream(bank, names)):016x}")

    folder = os.path.join(args.game_dir, "SCPTDATA")
    banks_total = 0
    for name in sorted(f for f in os.listdir(folder) if f.lower().endswith(".scx")):
        s = S.parse(os.path.join(folder, name))
        stream = bytearray()
        count = 0
        for c in s.chunks:
            if c.kind != "3DA":
                continue
            bank, names = bank_at(A, s.data, c.data_offset)
            stream += u32(c.size) + bank_stream(bank, names)
            count += 1
        banks_total += count
        rows.append(f"SCPTDATA/{name}\t{count}\t{fnv1a(bytes(stream)):016x}")

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# file\tanimations (.ANI) or banks\tfnv1a64(canonical stream)\n" + "\n".join(rows) + "\n")
    print(f"{len(rows)} files, {banks_total} SCX banks, written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
