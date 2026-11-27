#!/usr/bin/env python3
"""Generates tests/data/three_do_golden.tsv: a fingerprint of the decoded model of each `.3DO`.

Nodes, counts and ranges come from the reference `3do2gltf.py` decoder; the fields it does not decode are read directly. The
fingerprint is a 64-bit FNV-1a over the canonical stream described in `canonical_stream` (all u32 little-endian, floats by bit
pattern); tests/test_three_do.cpp rebuilds the same stream from the C++ side. The output holds only fingerprints, no game asset.

Usage:
    python3 tools/gen_three_do_golden.py --game-dir <installation>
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
NONE = 0xFFFFFFFF


def fnv1a(data):
    h = FNV_OFFSET
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & MASK
    return h


def u32(*values):
    return b"".join(struct.pack("<I", v & 0xFFFFFFFF) for v in values)


def f32(*values):
    return b"".join(struct.pack("<f", v) for v in values)


def cstr(raw):
    return raw.split(b"\0")[0]


def canonical_stream(ref, path):
    """Canonical stream of a version 4 `.3DO`, or None if the engine rejects the version."""
    d = open(path, "rb").read()
    magic, version = struct.unpack_from("<II", d, 0)
    if version != 4:
        return None
    sc, _ = ref.load_3do(path)
    root, tex_t, vert_t, tri_t, quad_t, node_t, mat_t = struct.unpack_from("<7I", d, 8)
    nodes = sc["nodes"]

    top_id, = struct.unpack_from("<I", d, root + 0xB4)
    brightness, = struct.unpack_from("<f", d, root + 0xB8)
    n_mat, = struct.unpack_from("<I", d, root + 0xE4)
    n_light, = struct.unpack_from("<I", d, root + 0xF0)
    n_sph, = struct.unpack_from("<I", d, root + 0xF4)
    spheres = struct.unpack_from(f"<{4 * n_sph}f", d, root + 0xF8) if n_sph else ()

    ids = [n["node_id"] for n in nodes]

    def last_index(wanted):  # the last node found wins, as in Parse3DOScene
        found = NONE
        for j, i in enumerate(ids):
            if i == wanted:
                found = j
        return found

    top = next((j for j, i in enumerate(ids) if i == top_id), NONE)

    # a node's material: the last material citing its id (first node carrying that id)
    material_of = {}
    materials = []
    for m in range(n_mat):
        b = mat_t + m * 0x1C
        name = cstr(d[b:b + 0x14])
        count, offset = struct.unpack_from("<II", d, b + 0x14)
        mids = list(struct.unpack_from(f"<{count}I", d, mat_t + offset)) if count else []
        materials.append((name, mids))
        for i in mids:
            if i in ids:
                material_of[ids.index(i)] = m

    out = bytearray()
    out += u32(len(nodes), sc["n_vert"], sc["n_tri"], sc["n_quad"], n_mat, sc["n_tex"], top)
    out += f32(brightness) + u32(n_light, n_sph) + f32(*spheres)

    for j, n in enumerate(nodes):
        b = node_t + j * 0x8C
        flags = n["flags"]
        factor, after = 1.0, flags
        if flags & 0x1000:
            factor = 0.5
        if flags & 0x20000000:
            factor, after = 0.7, (flags | 0x1000) & ~0x2000 & ~0x4000
        pivot = struct.unpack_from("<3f", d, b + 0x24)
        bounds = struct.unpack_from("<4f", d, b + 0x4C)
        rest = struct.unpack_from("<3f", d, b + 0x80)
        out += u32(flags, n["node_id"], n["track_id"], last_index(n["parent"]),
                   last_index(n["child"]), last_index(n["sibling"]), material_of.get(j, NONE),
                   n["v0"], n["n_vert"], n["t0"], n["n_tri"], n["q0"], n["n_quad"])
        out += f32(*pivot) + f32(*rest) + f32(*bounds[:3]) + f32(bounds[3])
        out += f32(factor) + u32(after)
        out += cstr(d[b + 0x10:b + 0x24]) + b"\0"  # name: 0x14 bytes, like the engine

    for i in range(sc["n_vert"]):
        x, y, z, nx, ny, nz, w, color = struct.unpack_from("<7fI", d, vert_t + i * 0x20)
        out += f32(x, y, z, nx, ny, nz, w) + u32(color)
    for i in range(sc["n_tri"]):
        b = tri_t + i * 0x1C
        v = struct.unpack_from("<3H", d, b)
        uv = struct.unpack_from("<6B", d, b + 6)
        tex, = struct.unpack_from("<I", d, b + 0x0C)
        out += u32(*v, *uv, tex) + f32(*struct.unpack_from("<3f", d, b + 0x10))
    for i in range(sc["n_quad"]):
        b = quad_t + i * 0x20
        v = struct.unpack_from("<4H", d, b)
        uv = struct.unpack_from("<8B", d, b + 8)
        tex, = struct.unpack_from("<I", d, b + 0x10)
        out += u32(*v, *uv, tex) + f32(*struct.unpack_from("<3f", d, b + 0x14))
    for name, mids in materials:
        out += name + b"\0" + u32(len(mids), *mids)
    return bytes(out), len(nodes)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--ref", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "ref", "3do2gltf.py"), help="reference decoder")
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data",
                                                  "three_do_golden.tsv"))
    args = ap.parse_args()

    spec = importlib.util.spec_from_file_location("ref3do", args.ref)
    ref = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(ref)

    meshes = os.path.join(args.game_dir, "MESHES")
    rows = []
    for dname in DIRS:
        for name in sorted(os.listdir(os.path.join(meshes, dname))):
            if not name.lower().endswith(".3do"):
                continue
            res = canonical_stream(ref, os.path.join(meshes, dname, name))
            if res is None:
                rows.append(f"{dname}/{name}\tbad_version\t0\t-")
            else:
                stream, n_nodes = res
                rows.append(f"{dname}/{name}\tok\t{n_nodes}\t{fnv1a(stream):016x}")

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# path\tstatus\tnode_count\tfnv1a64(canonical model stream)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} models written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
