#!/usr/bin/env python3
"""Generates tests/data/ui_timers_golden.tsv by running the `Runtime.exe` machine code of the display timers: the
0x28-byte table at 0x4c3ea0 (initial state read from the PE), `ArmTimerSlot` (0x42b630, called by
`ActivateObjectInstance`), then, at each `UpdateObjectTimers` (0x429f40) step, the +0x20 function of each armed slot
(`TickTimerCallback`, `TickTimerPulseValue`, `TickTimerAngleValue`, which call `ToggleTimerBlinkState`). For each step
sequence (pseudo-random durations of 1 to 120 ms, re-arming midway), the file keeps a hash of the values of slots 1 to 4
after each step. `tests/test_ui_timers.cpp` replays the same sequences.

Usage:
    python3 tools/gen_ui_timers_golden.py --game-dir <install>
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
from gen_ui_text_golden import fnv1a, Lcg  # noqa: E402

TABLE, ARM = 0x4C3EA0, 0x42B630


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "ui_timers_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    rows = []
    for case in range(60):
        rng = Lcg(case * 7919 + 5)
        m = Machine(pe)
        steps = 400
        arm_at = {rng.next() % steps for _ in range(case % 4)}
        armed_first = case % 3 != 0  # otherwise slots 2 to 4 only run after arming
        if armed_first:
            for n in range(1, 5):
                if m.read(TABLE + n * 0x28 + 0xC, 4) & 2:
                    m.run(ARM, [TABLE + n * 0x28, 0xFFFFFFFF])
        stream = bytearray()
        dts = []
        for step in range(steps):
            if step in arm_at:
                for n in range(1, 5):
                    if m.read(TABLE + n * 0x28 + 0xC, 4) & 2:
                        m.run(ARM, [TABLE + n * 0x28, 0xFFFFFFFF])
            dt = 1 + rng.next() % 120
            dts.append(dt)
            for n in range(1, 5):
                slot = TABLE + n * 0x28
                if m.read(slot + 0xC, 4) & 1 and m.read(slot + 0x20, 4):
                    m.run(m.read(slot + 0x20, 4), [slot, dt])
            stream += struct.pack("<4I", *[m.read(TABLE + n * 0x28 + 0x18, 4) for n in range(1, 5)])
        rows.append("\t".join(map(str, [case, int(armed_first), ",".join(map(str, sorted(arm_at))), "%016x" % fnv1a(bytes(stream)), "%08x" % struct.unpack_from("<I", stream, len(stream) - 16)[0],
                                       "%08x" % struct.unpack_from("<I", stream, len(stream) - 4)[0]])))
        # the C++ side regenerates the durations with the same LCG
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# case\tarmed at start\tre-arm steps\tfnv1a64(values 1-4 after each step)\tvalue 1 at last step\tvalue 4 at last step\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
