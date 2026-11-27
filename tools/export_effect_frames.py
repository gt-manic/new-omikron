#!/usr/bin/env python3
"""Exports what the original does with scene effects (`SCPTDATA\\Grid.sfx`, the save-load vortex) over a frame window:

    RAND  frame  caller  value       one `rand()` of the effect functions (`SpawnObjectEffect`, `Update3DSoundEmitters`), in trace order
    DRAW  frame  texture  vertices   one 3D draw of an `EFFECTS1` / `EFFECTS2` / `EFFECTS3` texture (sprites), followed by its vertices:
    V     x y rhw diffuse u v

Usage:
    python3 tools/export_effect_frames.py --ref-tools <oracle tools dir> --rend <render trace .bin> --game <game dir> --first 1 --last 345 --draw-frames 217 230 250 --out vortex_effects.tsv
`--game` is used to identify textures.
"""
import argparse
import struct
import sys


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ref-tools", required=True)
    ap.add_argument("--rend", required=True)
    ap.add_argument("--game", required=True)
    ap.add_argument("--first", type=int, default=1)
    ap.add_argument("--last", type=int, default=345)
    ap.add_argument("--draw-frames", type=int, nargs="*", default=[])
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    sys.path.insert(0, args.ref_tools)
    import render_decode as RD  # noqa: E402
    import trace_dump as TD  # noqa: E402

    lo, hi = 0x46DB80, 0x46E520  # Update3DSoundEmitters and SpawnObjectEffect (plus 0x44FA80: BuildSceneSoundEmitters)
    out = open(args.out, "w")
    out.write("# frame caller value (rand() of the effect functions), then the EFFECTS* texture draws of the captured frames\n")
    for _s, frame, kind, _t, a, b, _c, _d, _e, _f in TD.records(args.rend):
        if kind == 3 and args.first <= frame <= args.last and (lo <= b < hi or b == 0x44FA80):
            out.write(f"RAND\t{frame}\t{b:#x}\t{a}\n")
    names = RD.rank_labels(args.rend, args.game)
    for frame in args.draw_frames:
        calls, verts = RD.frame_calls(args.rend, frame, frame)
        if frame not in calls:
            sys.exit(f"frame {frame} not captured")
        tex, ordinal = {}, 0
        for m, b, c, d, e, _f in calls[frame]:
            if m == 5:
                tex[b] = c
            elif m in (6, 7):
                if m == 6 and (e & 0x18) == 0x18:
                    label = names.get(tex.get(0), "?")
                    if label.upper().startswith("EFFECTS"):
                        vs = RD.decode_verts(c, d, verts.get(frame, {}).get(ordinal, b""))
                        out.write(f"DRAW\t{frame}\t{label.upper()}\t{len(vs)}\n")
                        for v in vs:
                            out.write("V\t%r\t%r\t%r\t%#x\t%r\t%r\n" % (v["x"], v["y"], v["rhw"], v["diffuse"], v["u0"], v["v0"]))
                ordinal += 1
    out.close()


if __name__ == "__main__":
    main()
