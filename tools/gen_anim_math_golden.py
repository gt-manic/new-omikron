#!/usr/bin/env python3
"""Generates tests/data/anim_math_golden.tsv: weighted sums of the engine slerp and root motion over real banks.

Computed with `ani_ctl` from the reverse-engineering tools (`slerp_engine`, `root_delta`, `perso_matrix`, `world_delta`),
in double precision. `slerp` rows sum, for one bank, the slerp of consecutive keys of each track at several factors;
`root` rows sum, for one bank, the root motion of several (lo, hi) windows of the translation track, for several yaws.
The C++ side compares with a single-precision tolerance; a branch flip (x87 rounding) would show as an error of about
one unit. No game asset is written.

Banks: the first of each class of each `.ANI`, plus the `.3DA` files.

Usage:
    python3 tools/gen_anim_math_golden.py --game-dir <install>
"""

import argparse
import os
import sys

FACTORS = (0, 37, 64, 128, 200, 255, 256)
WINDOWS = ((0.0, 0.0), (0.0, 1.0), (0.0, 0.5), (0.25, 0.75), (1.0, 2.0), (1.5, 4.25), (2.0, 7.0), (3.3, 3.3), (0.7, 9.4))
YAWS = (None, 0.0, 37.0, 90.0, 200.0)
NO_ID = 0xFFFFFFFF


def banks_of(A, anims_dir):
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


def slerp_sum(A, bank):
    total = 0.0
    n = 0
    for ti, t in enumerate(bank.tracks):
        if t.track_id == NO_ID:
            continue
        for i in range(0, len(t.rot) - 1, 3):
            for f in FACTORS:
                q = A.slerp_engine(t.rot[i], t.rot[i + 1], f)
                total += (ti + 1) * (i + 1) * (f + 1) % 97 * (q[0] + 2 * q[1] + 3 * q[2] + 5 * q[3])
                n += 1
    return n, total


def root_sums(A, bank):
    root = next((t for t in bank.tracks if t.pos), None)
    if root is None:
        return []
    rows = []
    for yaw in YAWS:
        s = [0.0, 0.0, 0.0]
        for w, (lo, hi) in enumerate(WINDOWS):
            if hi > len(root.pos):
                continue
            d = A.root_delta(root.pos, lo, hi)
            if yaw is not None:
                d = A.world_delta(d, A.perso_matrix(0.0, yaw, 0.0))
            for c in range(3):
                s[c] += (w + 1) * d[c]
        rows.append((yaw, s))
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data", "anim_math_golden.tsv"))
    args = ap.parse_args()

    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "ref"))
    import ani_ctl as A  # noqa: E402

    rows = []
    for source, bank in banks_of(A, os.path.join(args.game_dir, "ANIMS")):
        n, total = slerp_sum(A, bank)
        rows.append(f"slerp\t{source}\t{n}\t{total:.6f}\t0\t0")
        for yaw, s in root_sums(A, bank):
            rows.append(f"root\t{source}\t{'none' if yaw is None else yaw}\t{s[0]:.6f}\t{s[1]:.6f}\t{s[2]:.6f}")
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# kind\tbank\tn or yaw\tsum 1\tsum 2\tsum 3\n" + "\n".join(rows) + "\n")
    print(f"{len(rows)} rows written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
