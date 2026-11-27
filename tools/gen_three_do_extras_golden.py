#!/usr/bin/env python3
"""Generates tests/data/three_do_extras_golden.tsv: the fingerprint of the lights and cameras of each `.3DO`.

Lights (header +0x28 table, root+0xF0 records of 0x130 bytes) and cameras ("table E", header +0x24, root+0xDC
records of 0x34 bytes) are read straight from the file. The fingerprint is a 64-bit FNV-1a over a canonical stream
(little-endian u32, floats by bit pattern, null-terminated strings) rebuilt in tests/test_three_do.cpp. Only fields
stored on disk are in the stream: the direction and squared radii computed by the loader are checked separately.
The output holds fingerprints only, no game asset.

Usage:
    python3 tools/gen_three_do_extras_golden.py --game-dir <game dir>
"""

import argparse
import os
import struct
import sys

DIRS = ("DECORS", "OBJETS", "PERSOS", "MISC")
FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
MASK = (1 << 64) - 1


def fnv1a(data):
    h = FNV_OFFSET
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & MASK
    return h


def cstr(raw):
    return raw.split(b"\0")[0] + b"\0"


def stream(path):
    d = open(path, "rb").read()
    magic, version = struct.unpack_from("<II", d, 0)
    if version != 4:
        return None
    root, = struct.unpack_from("<I", d, 8)
    camera_table, light_table = struct.unpack_from("<2I", d, 0x24)
    n_cameras, = struct.unpack_from("<I", d, root + 0xDC)
    n_lights, = struct.unpack_from("<I", d, root + 0xF0)

    out = bytearray()
    out += struct.pack("<2I", n_lights, n_cameras)
    for i in range(n_lights):
        b = light_table + i * 0x130
        flags, = struct.unpack_from("<I", d, b)
        out += struct.pack("<I", flags) + cstr(d[b + 4:b + 0x18])
        out += d[b + 0x18:b + 0x2C]                      # radii, intensity, extents (5 floats)
        out += d[b + 0x2C:b + 0x2F]                      # color: 3 bytes
        out += d[b + 0x30:b + 0x3C]                      # center
        out += d[b + 0x50:b + 0x5C]                      # base point
        for c in range(4):
            out += d[b + 0x70 + 0x20 * c:b + 0x7C + 0x20 * c]   # corners
    for i in range(n_cameras):
        b = camera_table + i * 0x34
        out += cstr(d[b:b + 0x10])
        out += d[b + 0x10:b + 0x34]                      # unknown word, position, target, roll, field of view
    return bytes(out), n_lights, n_cameras


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data",
                                                  "three_do_extras_golden.tsv"))
    args = ap.parse_args()

    meshes = os.path.join(args.game_dir, "MESHES")
    rows = []
    for dname in DIRS:
        for name in sorted(os.listdir(os.path.join(meshes, dname))):
            if not name.lower().endswith(".3do"):
                continue
            res = stream(os.path.join(meshes, dname, name))
            if res is None:
                rows.append(f"{dname}/{name}\tbad_version\t0\t0\t-")
            else:
                data, n_lights, n_cameras = res
                rows.append(f"{dname}/{name}\tok\t{n_lights}\t{n_cameras}\t{fnv1a(data):016x}")

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# path\tstatus\tlight_count\tcamera_count\tfnv1a64(canonical stream of lights and cameras)\n")
        f.write("\n".join(rows) + "\n")
    print(f"Wrote {len(rows)} models to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
