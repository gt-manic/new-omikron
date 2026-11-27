#!/usr/bin/env python3
"""Generates tests/data/three_dt_golden.tsv: one hash per .3DO / .3DT pair of the game.

`--ref` is an independent reference .3DT decoder exposing `read_3dt`. The hash is a 64-bit FNV-1a
over, for each texture in order, the palette then the decoded indices. The output holds only hashes, no game assets.

Usage:
    python3 tools/gen_three_dt_golden.py --game-dir <installation>
"""

import argparse
import importlib.util
import os
import struct
import sys

DIRS = ("DECORS", "OBJETS", "PERSOS", "MISC")
FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
MASK = (1 << 64) - 1


def fnv1a(h, data):
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & MASK
    return h


def load_reference(path):
    spec = importlib.util.spec_from_file_location("ref3dt", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--ref", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "ref", "3dt.py"), help="reference decoder")
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data",
                                                  "three_dt_golden.tsv"))
    args = ap.parse_args()

    ref = load_reference(args.ref)
    meshes = os.path.join(args.game_dir, "MESHES")
    rows = []
    for d in DIRS:
        for name in sorted(os.listdir(os.path.join(meshes, d))):
            if not name.lower().endswith(".3do"):
                continue
            path = os.path.join(meshes, d, name)
            version = struct.unpack_from("<I", open(path, "rb").read(8), 4)[0]
            textures = ref.read_3dt(path)
            h = FNV_OFFSET
            for t in textures:
                h = fnv1a(h, t["palette"])
                h = fnv1a(h, t["indices"])
            status = "ok" if version == 4 else "bad_version"
            rows.append(f"{d}/{name}\t{status}\t{len(textures)}\t{h:016x}")

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# path\tstatus\ttexture_count\tfnv1a64(palette+indices)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} pairs written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
