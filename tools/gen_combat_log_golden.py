#!/usr/bin/env python3
"""Generates tests/data/combat_log_golden.tsv by running the `Runtime.exe` machine code of `BuildCombatActionLogText`
(0x42e730), the log of the mech shoot screen (I2D 0x21).

Hooks: `StartScreenFadeNoise` (0x432f20) counts its calls (the real code is checked by `gen_fade_noise_golden.py`);
`GetTextLineByIndex` (0x4767e0) writes a fake line whose length depends on the index (`L<index>` then 0 to 4 letters) and
records the index and section asked. The history (`DAT_004eb808`, 11 bytes) and its head (`DAT_004eb8c0`) start from a
given state; `g_bCombatActionState` (0x90e0b0) receives the step's event. After each call: remaining event, history,
head, noise arm count, lines asked and text written. `tests/test_combat_log.cpp` replays the scenarios.

Usage:
    python3 tools/gen_combat_log_golden.py --game-dir <install>
"""

import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
from gen_ui_text_golden import fnv1a  # noqa: E402

BUILD, START_NOISE, GET_LINE = 0x42E730, 0x432F20, 0x4767E0
STATE, RING, HEAD = 0x90E0B0, 0x4EB808, 0x4EB8C0
OUT = 0x7E300000


class Lcg:
    def __init__(self, seed):
        self.s = seed & 0xFFFFFFFF

    def next(self):
        self.s = (self.s * 214013 + 2531011) & 0xFFFFFFFF
        return (self.s >> 16) & 0x7FFF


def fake_line(index):
    """The line the hook writes for the index asked (the test builds the same)."""
    return "L%d" % index + "abcde"[: index % 5]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "combat_log_golden.tsv"))
    ap.add_argument("--cases", type=int, default=40)
    ap.add_argument("--steps", type=int, default=30)
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    m = Machine(pe)
    noise_calls = [0]
    asked = []

    def ret(mc):
        mc.eip = mc.pop()

    def start_noise(mc):
        noise_calls[0] += 1
        ret(mc)

    def get_line(mc):
        ret(mc)
        a = [mc.read(mc.reg["esp"] + 4 * i, 4) for i in range(4)]
        asked.append((a[2], Machine.sign(a[3], 32)))
        text = fake_line(a[2]).encode("ascii") + b"\0"
        mc.load(a[1], text)

    m.hooks[START_NOISE], m.hooks[GET_LINE] = start_noise, get_line

    rng = Lcg(2026)
    rows = []
    for n in range(1, args.cases + 1):
        head = rng.next() % 11 if n > 2 else 0
        ring = [0] * 11 if n <= 2 else [rng.next() % 6 if rng.next() % 3 else 0 for _ in range(11)]
        for i, v in enumerate(ring):
            m.write(RING + i, v, 1)
        m.write(HEAD, head, 1)
        rows.append("S\t%d\t%d\t%s" % (n, head, ",".join(map(str, ring))))
        for step in range(args.steps):
            event = [0, 0, 1, 2, 3, 3, 4, 5, 7][rng.next() % 9]
            m.write(STATE, event, 1)
            for i in range(0x100):
                m.write(OUT + i, 0xCC, 1)
            noise_calls[0] = 0
            asked.clear()
            m.run(BUILD, [0x1234, 0x5678, OUT], max_steps=1_000_000)
            text = bytearray()
            i = 0
            while m.rd8(OUT + i) != 0:
                text.append(m.rd8(OUT + i))
                i += 1
            ring_after = [m.rd8(RING + i) for i in range(11)]
            rows.append("F\t%d\t%d\t%d\t%s\t%d\t%s\t%s" % (step, event, m.rd8(STATE), ",".join(map(str, ring_after)) + "/" + str(m.rd8(HEAD)), noise_calls[0],
                                                           ";".join("%d:%d" % a for a in asked), "%016x:%d" % (fnv1a(bytes(text)), len(text))))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as f:
        f.write(("# S: scenario, head, initial history; F: step, event, remaining event, history/head after, noise arm count, lines asked (index:section), fnv1a64(text):length\n").encode("utf-8"))
        f.write(("\n".join(rows) + "\n").encode("utf-8"))
    print(f"{len(rows)} rows written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
