#!/usr/bin/env python3
"""Generates tests/data/iam_scene_golden.tsv (71 scenes of `IAM\\SCENE`) and tests/data/iam_area_golden.tsv (259 areas
of `IAM\\AREA`): one hash of each decoded record.

Reference: an independent `iam_scene.py` (page directory, header, pointers and counts), plus direct field reads and the
conversions of `LoadSceneResource` (`Runtime.exe` constants: 0x004bc030 = 1/256, 0x004bc038 = 0.3937007874015748,
0x004bc040 = 1.0, 0x004bc048 = 0.087890625):
  coordinate: ftol(x * 100 / 256 * 0.3937... - 1.0); zone corner Y: same, then - 9;
  angle: ftol(a * 0.087890625), read unsigned for zone angles, signed elsewhere.
The hash is a 64-bit FNV-1a over the canonical stream (little-endian u32, signed integers extended to 32 bits, UTF-8
strings followed by a null byte), rebuilt identically in tests/test_iam_scene.cpp. No game assets are written.

Usage:
    python3 tools/gen_iam_scene_golden.py --game-dir <installation>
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
    scaled = (raw * 100) & 0xFFFFFFFF  # 32-bit LEA / SHL
    if scaled >= 1 << 31:
        scaled -= 1 << 32
    return int(float(scaled) * 0.00390625 * 0.39370078740157477 - 1.0)


def corner_y(raw):
    return coordinate(raw) - 9


def angle(raw):
    return int(float(raw) * 0.087890625)


def unpack(fmt, d, o):
    return struct.unpack_from("<" + fmt, d, o)


def tables_stream(sc, convert_shortkeys):
    d = sc.data
    P, N = sc.ptrs, sc.counts
    out = bytearray(u32(sc.entry_script, N["spawns"], N["placements"], N["zones"], N["objects"], N["persos"],
                        N["shortkeys"], N["cameras"], N["addresses"]))

    for k in range(N["spawns"]):
        o = P["spawns"] + k * 0x14
        slot, perso, x, y, z, ang, flag = unpack("hhiiiHh", d, o)
        out += u32(slot, perso, coordinate(x), coordinate(y), coordinate(z), angle(unpack("h", d, o + 0x10)[0]), flag)

    for k in range(N["placements"]):
        o = P["placements"] + k * 0x18
        slot, obj, x, y, z, rx, ry, rz, flags = unpack("hhiiihhhh", d, o)
        out += u32(slot, obj, coordinate(x), coordinate(y), coordinate(z), angle(rx), angle(ry), angle(rz), flags)

    for k in range(N["zones"]):
        o = P["zones"] + k * 0x44
        scripts = unpack("3I", d, o)
        corners = unpack("12i", d, o + 0x0C)
        a, w, tag, res = unpack("HHHh", d, o + 0x3C)
        conv = []
        for c in range(4):
            x, y, z = corners[3 * c:3 * c + 3]
            conv += [coordinate(x), corner_y(y), coordinate(z)]
        out += u32(*scripts, *conv, angle(a), angle(w), tag, res)

    for k in range(N["objects"]):
        o = P["objects"] + k * 0x18
        out += u32(*unpack("7H", d, o)) + text(d[o + 0x0E:o + 0x18])

    for k in range(N["persos"]):
        o = P["persos"] + k * 0x114
        r = d[o:o + 0x114]
        a_off, b_off = unpack("II", r, 0)
        out += u32(a_off, b_off)
        out += (text(d[a_off:]) if a_off else b"\0") + (text(d[b_off:]) if b_off else b"\0")
        for off, n in ((0x08, 32), (0x28, 32), (0x48, 9), (0x51, 9), (0x5A, 9), (0x6C, 8), (0x74, 8), (0x7C, 4),
                       (0x80, 8), (0x88, 8), (0x90, 8)):
            out += text(r[off:off + n])
        out += u32(*unpack("hh", r, 0x10E)) + r

    for k in range(N["shortkeys"]):  # LoadAreaResource converts shortkeys, LoadSceneResource does not
        o = P["shortkeys"] + k * 0x10
        x, y, z, ang, addr = unpack("3ihh", d, o)
        if convert_shortkeys:
            out += u32(coordinate(x), coordinate(y), coordinate(z), angle(ang), addr)
        else:
            out += u32(x, y, z, ang, addr)

    for k in range(N["cameras"]):
        o = P["cameras"] + k * 0x2C
        pos = unpack("3i", d, o)
        tgt = unpack("3i", d, o + 12)
        tag, mode, roll, fov, aim, pivot, s1, s2, s3, res = unpack("hHhhhhhhhh", d, o + 0x18)
        out += u32(*[coordinate(v) for v in pos], *[coordinate(v) for v in tgt])
        out += u32(*pos, *tgt)
        out += u32(tag, mode, angle(roll), angle(fov), roll, fov, aim, pivot, s1, s2, s3, res)

    for k in range(N["addresses"]):
        o = P["addresses"] + k * 8
        out += u32(*unpack("II", d, o))

    return bytes(out)


def scene_stream(sc):
    return tables_stream(sc, False) + sc.data


def area_stream(sc):
    d = sc.data
    out = bytearray(tables_stream(sc, True))
    out += u32(*unpack("16h", d, 0x08))
    for off in (0x58, 0x61, 0x6A, 0x73, 0x7C, 0x85):
        out += text(d[off:off + 9])
    music, = unpack("h", d, 0x8E)
    colors = unpack("4I", d, 0x90)
    clip, psh, fsh = unpack("3I", d, 0xA0)
    slide, motor, mode, byte = unpack("hhHH", d, 0xAC)
    out += u32(music, *colors, clip, psh, fsh, slide, motor, mode, byte)
    return bytes(out) + d


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    here = os.path.join(os.path.dirname(__file__), "..", "tests", "data")
    ap.add_argument("--out", default=os.path.join(here, "iam_scene_golden.tsv"))
    ap.add_argument("--out-area", default=os.path.join(here, "iam_area_golden.tsv"))
    args = ap.parse_args()

    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "ref"))
    import iam_scene as S  # noqa: E402

    data, index = S.load_index(os.path.join(args.game_dir, "IAM", "SCENE"))
    rows = []
    for i, (offset, size) in sorted(index.items()):
        sc = S.parse_scene(i, data[offset:offset + size])
        c = sc.counts
        rows.append(f"{i}\t{c['spawns']}\t{c['placements']}\t{c['zones']}\t{c['persos']}\t{c['cameras']}\t"
                    f"{fnv1a(scene_stream(sc)):016x}")

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# index\tspawns\tplacements\tzones\tpersos\tcameras\tfnv1a64(canonical scene stream)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} scenes written to {args.out}", file=sys.stderr)

    data, index = S.load_index(os.path.join(args.game_dir, "IAM", "AREA"))
    rows = []
    for i, (offset, size) in sorted(index.items()):
        sc = S.parse_scene(i, data[offset:offset + size], shift=0x20, header_size=0xB4)
        c = sc.counts
        rows.append(f"{i}\t{c['spawns']}\t{c['placements']}\t{c['zones']}\t{c['persos']}\t{c['cameras']}\t"
                    f"{c['shortkeys']}\t{fnv1a(area_stream(sc)):016x}")
    with open(args.out_area, "w", encoding="utf-8", newline="\n") as f:
        f.write("# index\tspawns\tplacements\tzones\tpersos\tcameras\tshortkeys\tfnv1a64(canonical area stream)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} areas written to {args.out_area}", file=sys.stderr)


if __name__ == "__main__":
    main()
