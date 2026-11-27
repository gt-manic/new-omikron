#!/usr/bin/env python3
"""Exports one frame of the original from traces for `tests/test_cpu_pipeline.cpp`, as TSV.

The camera comes from the `Camera` region of an analysis trace (`CameraObject`: position +0x14, target +0x20, roll +0x2C, field
of view +0x30); the draws are all 3D draw calls of the captured frame from a render trace (pretransformed vertices, FVF 0x1C4 /
0x2C4):

    CAM  px py pz tx ty tz roll fov
    DRAW scene texture(ordinal) vertex-count FVF stage-1-texture(ordinal)
    V    x y rhw diffuse u v [u2 v2]  (one per vertex, 3 per triangle; u2 v2 only for FVF 0x2C4, the environment map)

Usage:
    python3 tools/export_render_frame.py --ref-tools <directory with render_decode.py> --ana <analysis trace .bin> --rend <render trace .bin> --frame 530 --out frame.tsv
then run `omikron_tests` with OMIKRON_GAME_DIR, OMIKRON_RENDER_FRAME=frame.tsv, OMIKRON_RENDER_AREA=<area> (and, for an area
with `renderByte` 1, OMIKRON_RENDER_COLOR_MIN / _MAX).
"""
import argparse
import struct
import sys


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ref-tools", required=True, help="directory with the trace decoders render_decode.py, sim_decode.py and trace_dump.py")
    ap.add_argument("--ana", required=True)
    ap.add_argument("--rend", required=True)
    ap.add_argument("--frame", type=int, required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    sys.path.insert(0, args.ref_tools)
    import render_decode as RD  # noqa: E402
    import sim_decode as SD  # noqa: E402
    import trace_dump as TD  # noqa: E402

    meta = TD.read_header(args.ana)[1]
    specs = SD.parse_regions(meta)
    idx = [i for i, r in enumerate(specs) if r["label"] == "Camera"][0]
    cam = None
    for fr, regs, _touched, _rebased in SD.frames(args.ana, meta):
        if fr == args.frame:
            cam = bytes(regs[idx].mem)
            break
        if fr > args.frame:
            break
    if cam is None:
        sys.exit("export: no Camera region in this frame")
    calls, verts = RD.frame_calls(args.rend, args.frame, args.frame)
    if args.frame not in calls:
        sys.exit("export: frame not captured in the render trace")
    f = lambda o: struct.unpack_from("<f", cam, o)[0]
    tex, ordinal, scene, n = {}, 0, -1, 0
    with open(args.out, "w") as out:
        out.write("CAM\t" + "\t".join(repr(f(o)) for o in (0x14, 0x18, 0x1C, 0x20, 0x24, 0x28, 0x2C, 0x30)) + "\n")
        for m, b, c, d, e, _f in calls[args.frame]:
            if m == 1:
                scene += 1
            elif m == 5:
                tex[b] = c
            elif m == 6:
                if (e & 0x18) == 0x18:
                    vs = RD.decode_verts(c, d, verts[args.frame].get(ordinal, b""))
                    out.write(f"DRAW\t{scene}\t{tex.get(0)}\t{len(vs)}\t{c:#x}\t{tex.get(1)}\n")
                    for v in vs:
                        second = f"\t{v['u1']!r}\t{v['v1']!r}" if "u1" in v else ""
                        out.write(f"V\t{v['x']!r}\t{v['y']!r}\t{v['rhw']!r}\t{v['diffuse']}\t{v['u0']!r}\t{v['v0']!r}{second}\n")
                    n += len(vs)
                ordinal += 1
            elif m == 7:
                ordinal += 1
    print(f"{n} vertices written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
