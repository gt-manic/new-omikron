#!/usr/bin/env python3
"""Generates tests/data/ctl_golden.tsv: the hash of each of the 7 decoded `.CTL` files of `ANIMS\\`.

Decoding uses `ani_ctl.parse_ctl` from the reverse-engineering tools, plus list resolution (parents and children looked
up by id in the move's table, links looked up in all tables: `FindTableEntry`, rewritten here) and tail field decoding.
The hash is FNV-1a 64 over the `canonical_stream` (little-endian u32, floats by their bits, UTF-8 strings followed by a
null byte), rebuilt identically in tests/test_ctl.cpp. No game asset is written.

Usage:
    python3 tools/gen_ctl_golden.py --game-dir <install>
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


def bank_stream(bank):
    out = bytearray(u32(bank.nframes, len(bank.tracks)))
    for t in bank.tracks:
        out += u32(t.track_id) + text(t.name.encode("latin1"))
        out += u32(len(t.pos))
        for p in t.pos:
            out += f32(*p)
        out += u32(len(t.rot))
        for q in t.rot:
            out += f32(*q)
    return bytes(out)


def canonical_stream(A, d):
    ctl = A.parse_ctl(d)
    out = bytearray()
    entries = list(ctl.entries())
    # distinct banks, in order of first appearance
    bank_index = {}
    banks = []
    for e in entries:
        if e.bank is not None and e.bank_shared_with is None:
            bank_index[e.off] = len(banks)
            banks.append(e.bank)
    out += u32(ctl.header[1], len(ctl.tables), len(ctl.profiles), len(banks), ctl.end)

    def find_in_table(table, wanted):
        for i, e in enumerate(table.entries):
            if e.id == wanted:
                return i
        raise SystemExit("CTL: reference not found")

    def find_global(wanted):
        for t, table in enumerate(ctl.tables):
            for i, e in enumerate(table.entries):
                if e.id == wanted:
                    return t, i
        raise SystemExit("CTL: link not found")

    for table in ctl.tables:
        out += u32(table.raw[0], table.raw[2], len(table.entries)) + text(struct.pack("<8I", *table.raw)[0x14:0x20])
        for e in table.entries:
            r = e.raw
            w = struct.unpack_from("<6H", d, e.off + 0x4C)
            owner = e if e.bank_shared_with is None else next(x for x in entries if x.off == e.bank_shared_with)
            bank_ref = 0 if e.bank is None else bank_index[owner.off] + 1
            out += u32(r[0], r[1], r[2], r[3], r[4], r[5], r[6], w[0], w[1], w[2], w[3], w[4], bank_ref)
            out += text(e.name if e.name is not None else b"")
            out += u32(len(e.parents)) + u32(*[find_in_table(table, p) for p in e.parents])
            out += u32(len(e.children)) + u32(*[find_in_table(table, c) for c in e.children])
            if e.link:
                lt, li = find_global(e.link)
                out += u32(lt + 1, li + 1)
            else:
                out += u32(0, 0)
            b = ctl.blocks.get(e.off, {})
            if "x2C" in b:
                out += u32(1) + b["x2C"][:20]
            else:
                out += u32(0)
            if "x30" in b:
                out += u32(1) + b["x30"][:20]
            else:
                out += u32(0)
            out += text(b["x40"]) if "x40" in b else b"\0"
            if "x34" in b:
                out += u32(1) + b["x34"]
            else:
                out += u32(0)
            if "h1C" in b:
                n = struct.unpack_from("<I", b["h1C"], 0)[0]
                out += u32(n)
                for k in range(n):
                    q = b["h1C"][8 + k * 0x20:8 + (k + 1) * 0x20]
                    life, rs, re_, trig, tint = struct.unpack_from("<4fI", q, 0)
                    loop_sound, sound = struct.unpack_from("<2h", q, 0x14)
                    out += f32(life, rs, re_, trig) + u32(tint, loop_sound & 0xFFFF, sound & 0xFFFF, q[0x18], q[0x19]) + f32(struct.unpack_from("<f", q, 0x1C)[0])
            else:
                out += u32(0)
    for prof in ctl.profiles:
        raw = prof["raw"]
        d4 = struct.unpack("<4H", struct.pack("<2I", raw[1], raw[2]))
        out += u32(raw[0], *d4)
        for g in range(12):
            items = prof["groups"][g]
            out += u32(raw[3 + g * 3], len(items))
            for item, acts in items:
                out += u32(item[0], item[3], len(acts), *acts)
    for bank in banks:
        out += bank_stream(bank)
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data", "ctl_golden.tsv"))
    args = ap.parse_args()

    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "ref"))
    import ani_ctl as A  # noqa: E402

    anims = os.path.join(args.game_dir, "ANIMS")
    rows = []
    for name in sorted(os.listdir(anims)):
        if not name.lower().endswith(".ctl"):
            continue
        d = open(os.path.join(anims, name), "rb").read()
        ctl = A.parse_ctl(d)
        moves = sum(len(t.entries) for t in ctl.tables)
        rows.append(f"ANIMS/{name}\t{len(ctl.tables)}\t{moves}\t{fnv1a(canonical_stream(A, d)):016x}")
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# file\ttables\tmoves\tfnv1a64(canonical stream)\n" + "\n".join(rows) + "\n")
    print(f"{len(rows)} files written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
