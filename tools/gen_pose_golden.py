#!/usr/bin/env python3
"""Generates tests/data/pose_golden.tsv: weighted sums of a skeleton pose for a few (`.3DO` model, animation bank) pairs.

Reference: an independent `ani_ctl.py` (`qmat`, `mm`, `vm`: engine math; `load_skeleton`: `.3DO` nodes), with forward
kinematics rewritten here over the child / sibling tree in double precision (the C++ walks up through the parent). Each line
gives, for one rotation key, `sum((i + 1) * x)` of the three world position coordinates and `sum((i + 1) * m)` of all world
matrix elements, `i` being the node (and element) index; compared with a tolerance since the C++ uses single precision.
Only numeric aggregates are written, no game assets.

A pair is valid when every bone of the bank (editor spheres excluded) animates a model node and vice versa, with at least
5 bones; each bank takes the first two valid models in alphabetical order of `MESHES/PERSOS`. Keys: 1, half, last (those
where every used track has a key).

Usage:
    python3 tools/gen_pose_golden.py --game-dir <installation>
"""

import argparse
import os
import struct
import sys

NO_ID = 0xFFFFFFFF
PER_RIG = 2


def rigs_of(A, anims_dir):
    """(source, bank): the first bank of each class of each `.ANI`, plus the `.3DA` files."""
    out = []
    for name in sorted(os.listdir(anims_dir)):
        ext = os.path.splitext(name)[1].lower()
        d = open(os.path.join(anims_dir, name), "rb").read()
        if ext == ".ani":
            classes, _ = A.parse_ani(d)
            for cid, recs in classes:
                for r in recs:
                    if r.bank:
                        out.append((f"{name}#{cid}", r.bank))
                        break
        elif ext == ".3da":
            out.append((name, A.parse_3da(d)))
    return out


def forward(A, nodes, top, bank, key):
    """Forward kinematics (child W = L . parent W, child P = parent P + offset . parent W); the root sits at its rest pivot."""
    byid = {n["id"]: n for n in nodes}
    tracks = bank.by_id()
    pos = {}
    rot = {}

    def local(n):
        if n["track_id"] == NO_ID:
            return A.ID3
        t = tracks.get(n["track_id"])
        if t is None:
            return A.ID3
        return A.qmat(t.rot[key]) if key < len(t.rot) else None

    def rec(nid, parent_w, parent_p):
        n = byid[nid]
        lm = local(n)
        if lm is None:
            raise IndexError
        if parent_w is None:
            w, p = lm, tuple(n["center"])
        else:
            w = A.mm(lm, parent_w)
            o = A.vm(n["off"], parent_w)
            p = tuple(parent_p[k] + o[k] for k in range(3))
        pos[n["index"]] = p
        rot[n["index"]] = w
        c = n["child"]
        while c in byid:
            rec(c, w, p)
            c = byid[c]["sibling"]

    rec(top, None, None)
    return pos, rot


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data", "pose_golden.tsv"))
    args = ap.parse_args()

    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "ref"))
    import ani_ctl as A  # noqa: E402

    rigs = rigs_of(A, os.path.join(args.game_dir, "ANIMS"))
    persos = os.path.join(args.game_dir, "MESHES", "PERSOS")
    models = []
    for name in sorted(os.listdir(persos)):
        if not name.lower().endswith(".3do"):
            continue
        path = os.path.join(persos, name)
        d = open(path, "rb").read(8)
        if struct.unpack("<II", d)[1] != 4:
            continue
        models.append((name, *A.load_skeleton(path)))

    rows = []
    for source, bank in rigs:
        ids = {t.track_id for t in bank.tracks if t.track_id != NO_ID}
        found = 0
        for name, nodes, top in models:
            animated = [n for n in nodes if n["track_id"] != NO_ID and n["track_id"] in ids]
            if len(animated) < 5 or len(animated) != len(ids):
                continue
            for key in sorted({1, bank.nframes // 2, bank.nframes}):
                if key < 1:
                    continue
                try:
                    pos, rot = forward(A, nodes, top, bank, key)
                except IndexError:
                    continue
                n = len(nodes)
                if len(pos) != n:
                    continue
                s = [sum((i + 1) * pos[i][c] for i in range(n)) for c in range(3)]
                r = sum((i + 1) * rot[i][a][b] for i in range(n) for a in range(3) for b in range(3))
                rows.append(f"{name}\t{source}\t{key}\t{s[0]:.6f}\t{s[1]:.6f}\t{s[2]:.6f}\t{r:.6f}")
            found += 1
            if found == PER_RIG:
                break
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# model\tbank\tkey\tsum x\tsum y\tsum z\tsum matrices\n" + "\n".join(rows) + "\n")
    print(f"{len(rows)} lines written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
