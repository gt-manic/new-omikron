#!/usr/bin/env python3
"""Generates tests/data/ui_list_golden.tsv by running the `Runtime.exe` machine code of `InsertRenderCommand` (0x4284b0),
the priority-sorted 2D command list of `Flush2DRenderList`, on pseudo-random insertion sequences, then walking the node
list from the head (0x4e97ac) as `Flush2DRenderList` does. The file gives the execution order of each sequence;
`tests/test_ui_command_list.cpp` replays the same sequences with `render::Ui2dList`.

Usage:
    python3 tools/gen_ui_list_golden.py --game-dir <install>
"""

import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402

POOL = 0x7E000000
G_POOL = 0x4E97A8
G_HEAD = 0x4E97AC
G_COUNT = 0x4E97B4
G_HEADS = 0x4E97B8


class Lcg:
    def __init__(self, seed):
        self.s = seed & 0xFFFFFFFF

    def next(self):
        self.s = (self.s * 1103515245 + 12345) & 0xFFFFFFFF
        return (self.s >> 16) & 0x7FFF


def run_sequence(pe, priorities):
    m = Machine(pe)
    m.write(G_POOL, POOL, 4)
    m.write(G_HEAD, 0, 4)
    m.write(G_COUNT, 0, 4)
    for i in range(16):
        m.write(G_HEADS + 4 * i, 0, 4)
    for tag, p in enumerate(priorities):
        m.run(0x4284B0, [tag, tag, p])
    order = []
    node = m.read(G_HEAD, 4)
    while node:
        order.append(m.read(node, 4))
        node = m.read(node + 8, 4)
    return order


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "ui_list_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    rows = []
    rng = Lcg(2026)
    for n in range(60):
        length = 1 + rng.next() % 40
        spread = [2, 3, 5, 16][n % 4]  # number of distinct priorities: many ties for small values
        base = rng.next() % (17 - spread)
        priorities = [base + rng.next() % spread for _ in range(length)]
        order = run_sequence(pe, priorities)
        assert sorted(order) == list(range(length))
        rows.append("\t".join([str(n), ",".join(map(str, priorities)), ",".join(map(str, order))]))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# id\tpriorities of successive insertions\texecution order (insertion numbers)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} sequences written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
