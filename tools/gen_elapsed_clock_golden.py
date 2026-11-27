#!/usr/bin/env python3
"""Generates tests/data/elapsed_clock_golden.tsv by running `GetElapsedTime` 0x412100, `StartTimer` 0x412120 and `StopTimer` 0x412140 of `Runtime.exe` (`tools/x86emu.py`).

`timeGetTime` (import table entry 0x931724) is a hook returning the step's system time. A sequence of steps (get, freeze,
resume) runs on one machine, including back-to-back pauses (`StartTimer` overwrites the start, so the first pause's duration
is lost on the second). Per step: operation, system time, returned value (get) or 0, then the two globals after the call
(`g_dwTimerStartTime` 0x4e77f4, `g_dwTimerRunning` 0x4e76d4). `tests/test_pause_screen.cpp` replays the sequence on
`ElapsedClock`.

Usage:
    python3 tools/gen_elapsed_clock_golden.py --game-dir <installation>
"""

import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402

GET_ELAPSED, START_TIMER, STOP_TIMER = 0x412100, 0x412120, 0x412140
IAT_TIMEGETTIME, FAKE_API = 0x931724, 0xDEAD2000
START_TIME, RUNNING = 0x4E77F4, 0x4E76D4

# (operation, system time): gets, a pause, a resume, gets, a second pause (start overwritten), a 32-bit wraparound.
STEPS = [("get", 5000), ("get", 5033), ("start", 5066), ("get", 5100), ("get", 9000), ("stop", 9100), ("get", 9133), ("get", 9166), ("start", 12000), ("get", 12033), ("stop", 12600), ("get", 12633),
         ("get", 20000), ("start", 0xFFFFFF00), ("get", 0x00000010), ("stop", 0x00000100), ("get", 0x00000200), ("get", 0), ("start", 100), ("start", 200), ("stop", 300), ("stop", 400), ("get", 500)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "elapsed_clock_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    m = Machine(Pe(os.path.join(args.game_dir, "Runtime.exe")))
    now = [0]
    m.write(IAT_TIMEGETTIME, FAKE_API, 4)

    def time_get_time(mc):  # `timeGetTime`: returns the step's time (indirect call, no argument)
        mc.eip = mc.pop()
        mc.reg["eax"] = now[0] & 0xFFFFFFFF

    m.hooks[FAKE_API] = time_get_time
    rows = []
    for op, t in STEPS:
        now[0] = t
        address = {"get": GET_ELAPSED, "start": START_TIMER, "stop": STOP_TIMER}[op]
        result = m.run(address, []) if op == "get" else (m.run(address, []) and 0)
        rows.append("\t".join([op, "%d" % (t & 0xFFFFFFFF), "%d" % (result if op == "get" else 0), "%d" % m.read(START_TIME, 4), "%d" % m.read(RUNNING, 4)]))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# operation \\t system time (`timeGetTime`) \\t returned value (get) \\t g_dwTimerStartTime after the call \\t g_dwTimerRunning after the call\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} lines written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
