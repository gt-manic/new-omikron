#!/usr/bin/env python3
"""Generates tests/data/meca_text_golden.tsv by RUNNING the machine code of `FormatColorCommandString` (0x42e6c0)
(the two "coordinates" of the mech shoot screen 0x21) on synthetic player positions (small, large, negative,
non-integer), for both elements (0x004C4220 and 0x004C4268).

Hooks: `_ftol` (thunk 0x004115a0 jumps into MSVCRT) and `sprintf` (0x004115ac, `%d` only). `tests/test_radar.cpp`
replays the cases with `Hud::mecaCoordinateText`.

Usage:
    python3 tools/gen_meca_text_golden.py --game-dir <installation>
"""

import argparse
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
from gen_ui_text_golden import Lcg  # noqa: E402

FORMAT, FTOL, SPRINTF = 0x42E6C0, 0x4115A0, 0x4115AC
G_PLAYER, PLAYER, BUFFER = 0x930724, 0x7E000000, 0x7E100000
ELEMENTS = [0x4C4220, 0x4C4268]


def f32_bits(v):
    return struct.unpack("<I", struct.pack("<f", v))[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "meca_text_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    rng = Lcg(20102027)
    rows = []
    for n in range(400):
        scale = [1.0, 100.0, 10000.0, 1e6, 1e9][rng.next() % 5]
        x = struct.unpack("<f", struct.pack("<f", (rng.next() - 16384) / 16384.0 * scale))[0]
        z = struct.unpack("<f", struct.pack("<f", (rng.next() - 16384) / 16384.0 * scale))[0]
        element = ELEMENTS[n % 2]
        m = Machine(pe)
        out = {}

        def ftol(mc):
            v = mc.st.pop()
            mc.reg["eax"] = (int(v) & 0xFFFFFFFF) if math.isfinite(v) and abs(v) < 2.0 ** 63 else 0
            mc.eip = mc.pop()

        def sprintf(mc):
            mc.eip = mc.pop()
            buf, fmt, value = (mc.read(mc.reg["esp"] + 4 * i, 4) for i in range(3))
            text = bytearray()
            while mc.rd8(fmt + len(text)):
                text.append(mc.rd8(fmt + len(text)))
            out["text"] = text.decode("latin1").replace("%d", str(Machine.sign(value, 32)))
            for i, b in enumerate(out["text"].encode("latin1") + b"\0"):
                mc.wr8(buf + i, b)

        m.hooks[FTOL], m.hooks[SPRINTF] = ftol, sprintf
        m.write(G_PLAYER, PLAYER, 4)
        m.write(PLAYER + 0xF4, f32_bits(x), 4)
        m.write(PLAYER + 0xFC, f32_bits(z), 4)
        m.run(FORMAT, [0, element, BUFFER])
        rows.append("\t".join(map(str, [n, 1 if element == ELEMENTS[0] else 0, f32_bits(x), f32_bits(z), out["text"]])))
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# case, first element (0x004C4220), player X and Z bits, produced text\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
