#!/usr/bin/env python3
"""Generates tests/data/ui_menu_slide_golden.tsv by RUNNING the machine code of the page enter / leave functions of the
start menu and save screen of `Runtime.exe`, recording the calls to `StartDirectionalSlide` (0x478bc0) (page, direction,
duration, flags): `InitializeStartMenuScreen` (0x479d10) (with instance activation: the main page entry),
`EnterStartMenuMainPage` / `LeaveStartMenuMainPage`, `UpdateSaveSlotAvailability`, `LeaveNewGamePage`, `UpdateSaveGameScreen`,
`DispatchSlidingObjectSlide`, `Enter/LeaveDeleteConfirmPage`, `Enter/LeaveOverwriteConfirmPage`, `Enter/LeaveStartMenuOptionsPage`,
`Enter/LeaveQuitConfirmPage`, each on screens 0x1D, 0x1E and another, and with every next page (`instance + 0x24`).
Outside functions (disk, keyboard, save table, sound, loads) are inert hooks. `tests/test_ui_menu_slide.cpp` replays the cases.

Usage:
    python3 tools/gen_ui_menu_slide_golden.py --game-dir <installation> --ui-tables <ui_tables.cpp>
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import gen_ui_layout_golden as lg  # noqa: E402

INST = lg.INST
START_SLIDE = lg.START_SLIDE
INERT_EXTRA = [0x439790, 0x4397E0, 0x408A10, 0x408B50, 0x408BF0, 0x408CE0, 0x42B5C0, 0x412250, 0x4778E0, 0x4B19C0]  # keyboard, save table, input button, CD, animation, clouds
PAGES = {"main": 0x4CF218, "newgame": 0x4CF280, "saves": 0x4CF2E8, "delete": 0x4CF350, "overwrite": 0x4CF3B8, "options": 0x4CF420, "quit": 0x4CF488}
# (function, page the enter / leave handler belongs to)
HANDLERS = [(0x479F60, "main"), (0x479FB0, "main"), (0x47A050, "newgame"), (0x47A1E0, "newgame"), (0x47A6D0, "saves"), (0x47AB30, "saves"), (0x47B710, "delete"), (0x47B790, "delete"),
            (0x47B850, "overwrite"), (0x47B900, "overwrite"), (0x47BB40, "options"), (0x47BB90, "options"), (0x47BBB0, "quit"), (0x47BBF0, "quit")]
SCREENS = [0x1D, 0x1E, 0x23]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--ui-tables", required=True, help="generated ui_tables.cpp (tools/generate.py tables)")
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "ui_menu_slide_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    elements = lg.element_addresses(args.ui_tables)
    rows = []

    def scenario():
        s = lg.Scenario(pe, elements, "menu")
        log = []

        def record(mc):
            base = mc.reg["esp"]
            mc.eip = mc.pop()
            log.append("%x:%d:%08x:%08x" % (mc.read(base + 8, 4), Machine.sign(mc.read(base + 12, 4), 32), mc.read(base + 16, 4), mc.read(base + 20, 4)))  # (object, page, direction, duration, flags) above the return address

        def inert_one(mc):
            mc.eip = mc.pop()
            mc.reg["eax"] = 1

        s.m.hooks[START_SLIDE] = record
        for a in INERT_EXTRA:
            s.m.hooks[a] = lg_inert
        s.m.hooks[0x412760] = inert_one  # DetectCDROMDrives: a drive is present
        return s, log

    from x86emu import Machine  # noqa: E402

    def lg_inert(mc):
        mc.eip = mc.pop()
        mc.reg["eax"] = 0

    # InitializeStartMenuScreen then activation (the main page entry).
    s, log = scenario()
    s.slots = {0x1D}
    s.set_instance(0)
    s.m.write(INST, 0x1D, 4)
    s.run(0x479D10, [INST])
    rows.append("\t".join(["init", "1d", "0", ";".join(log)]))
    for function, page in HANDLERS:
        nexts = [None] + ([PAGES[k] for k in PAGES if PAGES[k] != PAGES[page]] if function in (0x47A1E0, 0x47AB30) else [])
        for screen in SCREENS:
            for nxt in nexts:
                s, log = scenario()
                s.slots = {screen}
                s.set_instance(0)
                s.m.write(INST, screen, 4)
                s.m.write(INST + 0x1C, PAGES[page], 4)
                s.m.write(INST + 0x24, nxt or 0, 4)
                s.run(function, [INST, PAGES[page]])
                rows.append("\t".join(["%x" % function, "%x" % screen, "%x" % (nxt or 0), ";".join(log)]))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# function\tscreen\tnext page (+0x24)\tslides (page:direction:duration bits:flags)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} lines written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
