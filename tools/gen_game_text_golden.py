#!/usr/bin/env python3
"""Generates tests/data/game_text_golden.tsv by RUNNING the machine code of `DrawTimerText` (0x41e480) and
`DisplayTextMessage` (0x41e040) under `x86emu.py` (fonts, `ConfigureTextRenderer` and `FormatTextString` native;
`DrawTextString`, `sprintf`, `ExecuteScenarCommand` and `GetElapsedTime` hooked).

Timer: flags, duration, reference and game time vary; records the draws, the scenario command issued (count and first
argument) and the final state. Message: text length, screen and time vary; records the expiry and y. The output holds
fingerprints only; `tests/test_game_text.cpp` replays the cases.

Usage:
    python3 tools/gen_game_text_golden.py --game-dir <game dir>
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
import gen_text_layout_golden as tl  # noqa: E402
from gen_ui_text_golden import fnv1a  # noqa: E402

G_FLAGS = 0x930768
G_DURATION = 0x930764
G_REFERENCE = 0x930760
G_GAMETIME = 0x4C2BD0
G_MESSAGE = 0x930720
G_MESSAGE_Y = 0x93073C
G_EXPIRY = 0x910684
MESSAGE_ADDR = 0x7E600000


def machine(pe, game_dir, calls, state, elapsed, scenar):
    m = tl.build(pe, game_dir, calls, state)

    def sprintf_hook(mc):
        ret = mc.pop()
        buf, fmt = mc.read(mc.reg["esp"], 4), mc.read(mc.reg["esp"] + 4, 4)
        f = bytearray()
        while mc.rd8(fmt + len(f)):
            f.append(mc.rd8(fmt + len(f)))
        assert bytes(f) == b"%2d:%02d:%02d", f
        a = tuple(Machine.sign(mc.read(mc.reg["esp"] + 8 + 4 * i, 4), 32) for i in range(3))
        out = ("%2d:%02d:%02d" % a).encode() + b"\0"
        for i, b in enumerate(out):
            mc.wr8(buf + i, b)
        mc.reg["eax"] = len(out) - 1
        mc.eip = ret

    def scenar_hook(mc):
        ret = mc.pop()
        cmd, args = mc.read(mc.reg["esp"], 4), mc.read(mc.reg["esp"] + 4, 4)
        scenar.append((cmd, mc.read(args, 4)))
        mc.eip = ret

    def elapsed_hook(mc):
        ret = mc.pop()
        mc.reg["eax"] = elapsed
        mc.eip = ret

    m.hooks[0x4115AC] = sprintf_hook
    m.hooks[0x4083F0] = scenar_hook
    m.hooks[0x412100] = elapsed_hook
    return m


def calls_stream(calls):
    s = bytearray()
    for x, y, r, g, b, font, prio, text in calls:
        if text:
            s += struct.pack("<iiBBBxiI", x, y, r, g, b, font, prio) + text + b"\0"
    return s


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "game_text_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    screens = [(1280, 720), (640, 480), (320, 240), (800, 600)]
    rows = []
    n = 0

    # --- DrawTimerText ---
    flag_sets = [0, 1, 4, 8, 0xC, 0x10, 0x18, 0x1C, 8 | 2, 0x20 | 8, 0x14, 1 | 8, 0x1D, 0x04 | 0x02]
    durations = [0, 1500, 61234, 3725000, 7200000, 0xFFFFF000]
    references = [0, 1000, 5000, 1999000, 4294960000]
    nows = [0, 2000, 6500, 2000000, 2063000, 4294967000, 3000000000]
    for fi, flags in enumerate(flag_sets):
        for di, duration in enumerate(durations):
            for ri, reference in enumerate(references):
                now = nows[(fi + di + ri) % len(nows)]
                w, h = screens[(fi + di + ri) % len(screens)]
                n += 1
                calls, scenar = [], []
                state = {"width": w, "height": h, "windowed": False}
                m = machine(pe, args.game_dir, calls, state, 0, scenar)
                m.write(tl.G_RES, w | (h << 16), 4)
                m.write(G_FLAGS, flags, 4)
                m.write(G_DURATION, duration, 4)
                m.write(G_REFERENCE, reference, 4)
                m.write(G_GAMETIME, now, 4)
                m.run(0x41E480, [])
                stream = calls_stream(calls)
                for cmd, arg in scenar:
                    stream += struct.pack("<I", arg)  # the command number is not hashed: only the first argument (zone type) counts
                stream += struct.pack("<III", len(scenar), m.read(G_FLAGS, 4), m.read(G_REFERENCE, 4))
                rows.append("\t".join(map(str, ["T", n, flags, duration, reference, now, w, h, "%016x" % fnv1a(stream), len(scenar)])))

    # --- DisplayTextMessage ---
    texts = ["Hi", "A short message", "The door is locked. You need a key to open it.", "x" * 25, "x" * 26, "word " * 60, "A message with several words that will need more than one line to be displayed on a small screen " * 3,
             "{C}centered {I255000000}red text", "Line one\nLine two\nLine three"]
    elapsed_values = [0, 1000, 2500000, 4294960000]
    for ti, text in enumerate(texts):
        for si, (w, h) in enumerate(screens):
            n += 1
            elapsed = elapsed_values[(ti + si) % len(elapsed_values)]
            calls, scenar = [], []
            state = {"width": w, "height": h, "windowed": False}
            m = machine(pe, args.game_dir, calls, state, elapsed, scenar)
            m.write(tl.G_RES, w | (h << 16), 4)
            m.load(MESSAGE_ADDR, text.encode("latin1") + b"\0")
            m.run(0x41E040, [MESSAGE_ADDR])
            stream = struct.pack("<III", 1 if m.read(G_MESSAGE, 4) else 0, m.read(G_EXPIRY, 4), m.read(G_MESSAGE_Y, 4)) + calls_stream(calls)
            rows.append("\t".join(map(str, ["M", n, ti, elapsed, w, h, "%016x" % fnv1a(stream), len(calls)])))

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# T id flags duration reference time width height fingerprint command_count | M id text time width height fingerprint call_count\n")
        f.write("\n".join(rows) + "\n")
    print(f"Wrote {len(rows)} cases to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
