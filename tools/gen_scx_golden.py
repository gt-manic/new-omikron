#!/usr/bin/env python3
"""Generates tests/data/scx_golden.tsv: the fingerprint of each decoded `SCPTDATA\\*.SCX` file.

Adds the object links of `LoadSCXScene` (parent lookup by name, `LinkSceneObject`, `TransferLinkedObjectVisibility`,
rewritten here) and `ResetSceneObjectFlags` (layer 0, flag bits 0..3 cleared). The fingerprint is a 64-bit FNV-1a over
`canonical_stream` (little-endian u32, signed integers extended to 32 bits, UTF-8 strings followed by a null byte, floats
by bit pattern), rebuilt in tests/test_scx.cpp. No game asset is written.

Usage:
    python3 tools/gen_scx_golden.py --game-dir <game dir>
"""

import argparse
import os
import struct
import sys

FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
MASK = (1 << 64) - 1

TAG_SOUND3D, TAG_ANIM, TAG_WAV, TAG_SPRITES, TAG_MODELS, TAG_NODES, TAG_MESSAGES, TAG_CAMERA = (
    0xDEAD0000, 0xDEAD0001, 0xDEAD0003, 0xDEAD0004, 0xDEAD0005, 0xDEAD0006, 0xDEAD0007, 0xDEAD000A)


def fnv1a(data):
    h = FNV_OFFSET
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & MASK
    return h


def u32(*values):
    return b"".join(struct.pack("<I", v & 0xFFFFFFFF) for v in values)


def text(raw):
    return raw.split(b"\0")[0].decode("cp1252", errors="replace").encode("utf-8") + b"\0"


def link_objects(objects):
    """`LoadSCXScene`: links by name, in object order. Returns (partner, active, lock) per object."""
    n = len(objects)
    partner = [-1] * n
    active = [o.raw[0x5C] for o in objects]
    lock = [o.raw[0x5D] for o in objects]
    names = [o.raw[4:0x18].split(b"\0")[0] for o in objects]
    for i, o in enumerate(objects):
        if o.link_name is None:
            continue
        target = o.link_name.encode("latin1")
        found = next((k for k in range(n) if names[k] == target), -1)
        if found < 0:
            continue
        partner[i] = -1
        partner[found] = -1
        if found == i:
            continue
        partner[i] = found
        partner[found] = i
        lock[i], lock[found] = 1, 0

        def transfer(x):
            p = partner[x]
            lock[x] = 1
            active[x] |= 1
            active[p] &= 0xFE
            lock[p] = 0

        if active[i] & 1:
            transfer(i)
        elif active[found] & 1:
            transfer(found)
    return partner, active, lock


def canonical_stream(s):
    out = bytearray()
    entries = s.entries
    sound3d = entries.get(TAG_SOUND3D, [])
    anims = entries.get(TAG_ANIM, [])
    wavs = entries.get(TAG_WAV, [])
    sprites = entries.get(TAG_SPRITES, [])
    models = entries.get(TAG_MODELS, [])
    nodes = entries.get(TAG_NODES, [])
    messages = entries.get(TAG_MESSAGES, [])
    out += u32(s.payload_size, s.total_skipped, len(s.objects), len(s.params), len(sound3d), len(anims), len(wavs), len(sprites),
               len(models), len(nodes), len(messages), 1 if any(r.tag == TAG_CAMERA for r in s.records) else 0)
    for e in sound3d:
        out += text(e[0:0x18]) + u32(struct.unpack_from("<I", e, 0x1C)[0])
    for e in anims:
        out += text(e[0:0x18]) + u32(struct.unpack_from("<I", e, 0x20)[0])
    for e in wavs:
        out += text(e[0:0x16]) + u32(struct.unpack_from("<H", e, 0x18)[0])
    for e in sprites:
        out += text(e[0:0x17]) + u32(struct.unpack_from("<H", e, 0x20)[0])
    for e in models:
        out += text(e[0:0x18])
    for e in messages:
        out += text(e[0:0x20])
    out += u32(*s.params)
    partner, active, lock = link_objects(s.objects)
    for i, o in enumerate(s.objects):
        raw = o.raw
        out += text(raw[4:0x18])
        out += u32(struct.unpack_from("<h", raw, 0x1A)[0], 0, struct.unpack_from("<H", raw, 0x1E)[0] & 0xFFF0,
                   struct.unpack_from("<I", raw, 0x24)[0], struct.unpack_from("<i", raw, 0x34)[0],
                   struct.unpack_from("<I", raw, 0x38)[0], struct.unpack_from("<I", raw, 0x58)[0], active[i], lock[i],
                   1 if o.link_name is not None else 0)
        out += text(o.link_name.encode("latin1")) if o.link_name is not None else b"\0"
        out += u32(partner[i], len(o.steps), len(o.commands), len(o.names1), len(o.names2))
        for c in o.steps:
            out += u32(*c)
        for c in o.commands:
            out += u32(*c)
        for n in o.names1:
            out += text(n.encode("latin1"))
        for n in o.names2:
            out += text(n.encode("latin1"))
    # chunk area: markers, then 3DP paths (name, duration, raw keys) and 3DA headers
    d = s.data
    out += u32(len(s.chunks), s.chunks[-1].end if s.chunks else 0x10 + s.payload_size)
    kinds = {"3DP": 0, "3DA": 1, "WAV": 2, "SPR": 3, "3DO": 4, "CAM": 5}
    for c in s.chunks:
        out += u32(kinds[c.kind], c.offset, c.size, c.extra)
        if c.kind == "3DP":
            q = c.data_offset
            n = struct.unpack_from("<I", d, q)[0]
            q += 4
            out += u32(n)
            for _ in range(n):
                head = d[q:q + 0x14]
                duration, m = struct.unpack_from("<II", d, q + 0x14)
                q += 0x1C
                out += text(head) + u32(duration, m)
                for k in range(m):
                    out += u32(*struct.unpack_from("<8I", d, q + k * 0x20))
                q += m * 0x20
        elif c.kind == "3DA":
            out += u32(*struct.unpack_from("<2I", d, c.data_offset))
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data", "scx_golden.tsv"))
    args = ap.parse_args()

    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "ref"))
    import scx as S  # noqa: E402

    folder = os.path.join(args.game_dir, "SCPTDATA")
    names = sorted(f for f in os.listdir(folder) if f.lower().endswith(".scx"))
    rows = []
    for name in names:
        s = S.parse(os.path.join(folder, name))
        rows.append(f"{name}\t{len(s.objects)}\t{len(s.params)}\t{fnv1a(canonical_stream(s)):016x}")
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# file\tobjects\tparameters\tfnv1a64(canonical stream)\n" + "\n".join(rows) + "\n")
    print(f"Wrote {len(rows)} files to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
