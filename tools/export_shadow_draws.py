#!/usr/bin/env python3
"""Exports, for `tests/test_game_start.cpp`, the shadow draws of the captured frames of an oracle render trace: those
whose stage 0 holds the texture of rank `--rank` (3: `SHOOT` of `MESHES/MISC/shadows.3DO`), as TSV:

    FRAME frame
    DRAW  vertex count  FVF
    V     x y rhw diffuse u v   (one per vertex, 3 per triangle)

Usage:
    python3 tools/export_shadow_draws.py --ref-tools <RE oracle tools dir> --rend <render trace .bin> --frames 3806 3807 3900 3965 4100 4301 --out tests/data/shadows_session7.tsv
"""
import argparse
import sys


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ref-tools", required=True, help="oracle tools directory of the reverse-engineering repository")
    ap.add_argument("--rend", required=True)
    ap.add_argument("--frames", type=int, nargs="+", required=True)
    ap.add_argument("--rank", type=int, default=3)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    sys.path.insert(0, args.ref_tools)
    import render_decode as RD  # noqa: E402

    calls, verts = RD.frame_calls(args.rend, min(args.frames), max(args.frames))
    n = 0
    with open(args.out, "w") as out:
        out.write(f"# {args.rend.split('/')[-2]}: draws of texture rank {args.rank} (stage 0), tools/export_shadow_draws.py\n")
        for frame in args.frames:
            if frame not in calls:
                sys.exit(f"shadow draws: frame {frame} not captured in the render trace")
            out.write(f"FRAME\t{frame}\n")
            tex, ordinal = {}, 0
            for m, b, c, d, e, _f in calls[frame]:
                if m == 5:
                    tex[b] = c
                elif m == 6:
                    if (e & 0x18) == 0x18 and tex.get(0) == args.rank:
                        vs = RD.decode_verts(c, d, verts[frame].get(ordinal, b""))
                        out.write(f"DRAW\t{len(vs)}\t{c:#x}\n")
                        for v in vs:
                            out.write(f"V\t{v['x']!r}\t{v['y']!r}\t{v['rhw']!r}\t{v['diffuse']}\t{v['u0']!r}\t{v['v0']!r}\n")
                        n += len(vs)
                    ordinal += 1
                elif m == 7:
                    ordinal += 1
    print(f"{n} vertices written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
