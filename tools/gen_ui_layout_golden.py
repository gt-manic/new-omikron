#!/usr/bin/env python3
"""Generates tests/data/ui_layout_golden.tsv by RUNNING the machine code of the open and page-switch functions of the
I2D screens of `Runtime.exe` (other than the start menu), recording what the original writes into the elements: box
(x, y, width, height), color, layer, lit / unlit copy origins, text index and section (`+0x1C`), font (`+0x24`), child
page (`+0x2C`), object index (`+0x3C`) and the three flag words. The static tables (`.data`) hold the INITIAL values;
these functions rewrite them.

Scenarios (a fresh machine each, successive steps): `ConfigureOptionsScreenSlide` (0x490d50) in modes 0 and 1, then each
options page (`SwitchObjectClass` (0x42a370): leave the current page, enter the new one: the `Init*Page` functions,
`LayoutListEntryPositions` (0x4910b0)); `InitializeSneakDeviceScreen` (0x49b400) in modes 0 and 1, then each Sneak tab;
`InitializeShopScreen` (0x4ae540) in its ten variants; `InitializeMultiplanScreen` (0x4b01f0) then
`HandleMultiplanMenuListInput` (0x4b09a0); the six `Initialize*Screen` of the "main menu" family (terminal, fight
simulator, morgue, archives, Surv) then `MoveMenuListSelection` (0x4af300) and the detail page; the three locks
(`InitializeXachenScreen`, `InitializeDenScreen`, `InitializeGandharDoorScreen` and their handlers); the pause
`InitializePauseMenuScreen` (0x4addb0) (alone in the pool, then over another screen: `CountActiveObjects` decides flag
0x40000800 of both classes) then its two pages. Instance activation (`ActivateObjectInstance` (0x42a050)) is reimplemented
as a hook that calls the enter function of the instance class. Outside functions (scene loads, timers, sounds,
`ApplyObjectListSelectionRender`) are inert hooks: the file keeps only layout fields, not object lists.

For each scenario and step, the file lists the fields that DIFFER from the initial `.data` state:
`step \\t element address \\t field \\t value`. `tests/test_ui_layout.cpp` replays the same steps and compares every field
(those not listed must keep their initial value).

Usage:
    python3 tools/gen_ui_layout_golden.py --game-dir <installation> --ui-tables <ui_tables.cpp>
"""

import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402

INST = 0x7E100000
TRAMPOLINE = 0xDEAD1000
SWITCH_CLASS, ACTIVATE = 0x42A370, 0x42A050
FIND_POOL_SLOT, START_SLIDE, APPLY_LIST_SELECTION = 0x4293D0, 0x478BC0, 0x42ADD0
INERT_PAUSE = [0x45BFF0, 0x412120, 0x46C290, 0x42BA70, 0x42BB10, 0x45A9A0, 0x45A870]  # `ApplyInputBindings`, `StartTimer`, `PauseAllVoices`, `StopStreamSound`, `StopMusicSound`, `ResetPersoControlSlot`, `SetPersoControlHidden`
PAUSE_CLASSES = [0x4E26C8, 0x4E2730]  # the two pages; their flags +0x48 / +0x4C
PAUSE_WIDGETS = [0x4E2530, 0x4E2638]  # their focus index (+2)
INERT = [0x43A3F0, 0x43A900, 0x43ABD0, 0x43AE50, 0x41E200, 0x41E230, 0x4778E0, 0x429BB0, 0x429340, 0x429450, 0x429B40, 0x42B560, 0x42B820, 0x482D90, START_SLIDE, APPLY_LIST_SELECTION]  # hardware enumeration (Direct3D, display modes: empty lists), loads, timers, sounds, slide
INERT_ZERO = [0x41E200, 0x429BB0]  # `LoadObjectSceneFile`, `LoadI2DBitmap`: return 0

# Recorded fields: (name, offset, size). `id` (32 bits) covers the section (`+0x1E`); `type` is only the font (low byte).
FIELDS = [("x", 0, 2), ("y", 2, 2), ("w", 4, 2), ("h", 6, 2), ("r", 8, 1), ("g", 9, 1), ("b", 10, 1), ("layer", 11, 1), ("litx", 12, 2), ("lity", 14, 2), ("dimx", 16, 2), ("dimy", 18, 2),
          ("id", 0x1C, 4), ("type", 0x24, 1), ("child", 0x2C, 4), ("f30", 0x30, 4), ("f34", 0x34, 4), ("f38", 0x38, 4), ("index", 0x3C, 4)]


def element_addresses(path):
    src = open(path, encoding="utf-8").read()
    body = src[src.index("kElementDefs[]"):src.index("kElementDefCount")]
    return [int(a, 16) for a in re.findall(r"^    \{0x([0-9a-f]{8}),", body, re.M)]


class Scenario:
    def __init__(self, pe, elements, name):
        self.pe = pe
        self.elements = elements
        self.name = name
        self.m = Machine(pe)
        self.rows = []
        self.slots = set()  # screens present in the pool (`FindPoolSlotById`)
        self.classes = []  # classes whose flags are recorded at each step
        self.widgets = []  # widgets whose focus index is recorded too
        self.pristine = {a: self.read_element(self.m, a) for a in elements}
        self.install_hooks()

    def read_element(self, m, a):
        return {n: m.read(a + off, size) for n, off, size in FIELDS}

    def install_hooks(self):
        m = self.m
        saved = []

        def inert(mc):
            mc.eip = mc.pop()
            mc.reg["eax"] = 0

        for a in INERT + INERT_PAUSE:
            m.hooks[a] = inert

        def find_pool_slot(mc):
            mc.eip = mc.pop()
            mc.reg["eax"] = 1 if mc.read(mc.reg["esp"], 4) in self.slots else 0
            mc.reg["edx"] = 0

        m.hooks[FIND_POOL_SLOT] = find_pool_slot

        def activate(mc):  # `ActivateObjectInstance(instance)`: the enter function of the instance class
            ret = mc.pop()
            inst = mc.read(mc.reg["esp"], 4)
            cls = mc.read(inst + 0x1C, 4)
            if cls == 0:
                mc.eip = ret
                return
            enter = mc.read(cls + 4, 4)
            mc.write(inst + 0x20, 0, 4)
            mc.write(inst + 0x24, 0, 4)
            mc.write(inst + 8, 2, 4)
            if enter == 0:
                mc.eip = ret
                return
            saved.append(ret)
            mc.push(cls)
            mc.push(inst)
            mc.push(TRAMPOLINE)
            mc.eip = enter

        m.hooks[ACTIVATE] = activate

        def trampoline(mc):  # on return from enter: pop both arguments and return to the caller of `ActivateObjectInstance`
            mc.eip = saved.pop()
            mc.reg["esp"] = (mc.reg["esp"] + 8) & 0xFFFFFFFF

        m.hooks[TRAMPOLINE] = trampoline
        heap = [0x7D000000]

        def allocate(mc):  # `AllocateMemoryBlock(size)`: a fresh zeroed block
            mc.eip = mc.pop()
            size = mc.read(mc.reg["esp"], 4)
            mc.reg["eax"] = heap[0]
            heap[0] += (size + 15) & ~15

        m.hooks[0x411EF0] = allocate

        def callocate(mc):  # `CallocTrackedMemory(count, size)`
            mc.eip = mc.pop()
            size = mc.read(mc.reg["esp"], 4) * mc.read(mc.reg["esp"] + 4, 4)
            mc.reg["eax"] = heap[0]
            heap[0] += (size + 15) & ~15

        m.hooks[0x411FA0] = callocate

        def ftol(mc):  # `__ftol`: ST(0) truncated toward zero into EAX
            mc.eip = mc.pop()
            value = mc.st.pop()
            mc.reg["eax"] = int(value) & 0xFFFFFFFF
            mc.reg["edx"] = 0

        m.hooks[0x4115A0] = ftol
        for a in (0x4115C0,):  # `CheckStackSpace`
            def probe(mc):
                ret = mc.read(mc.reg["esp"], 4)
                entry = (mc.reg["esp"] + 4) & 0xFFFFFFFF
                mc.reg["esp"] = (entry - mc.reg["eax"]) & 0xFFFFFFFF
                mc.eip = ret

            m.hooks[a] = probe

    def run(self, address, args):
        try:
            return self.m.run(address, args)
        except RuntimeError as e:
            raise RuntimeError("%s: function %#x, eip %#x: %s" % (self.name, address, self.m.eip, e))

    def snapshot(self, label):
        """Fields that differ from the initial state, for every element."""
        for a in self.elements:
            now = self.read_element(self.m, a)
            for n, _off, _size in FIELDS:
                if now[n] != self.pristine[a][n]:
                    self.rows.append("\t".join([self.name + ":" + label, "%08x" % a, n, "%d" % now[n]]))
        for c in self.classes:  # class flags (+0x48, +0x4C), listed under the class address
            for n, off in (("f48", 0x48), ("f4c", 0x4C)):
                self.rows.append("\t".join([self.name + ":" + label, "%08x" % c, n, "%d" % self.m.read(c + off, 4)]))
        for w in self.widgets:  # focus index (+2) of each widget of the page
            self.rows.append("\t".join([self.name + ":" + label, "%08x" % w, "windex", "%d" % self.m.read(w + 2, 2)]))
        self.rows.append("\t".join([self.name + ":" + label, "-", "-", "0"]))  # step marker (a step with no change still exists)

    def switch(self, cls):
        self.run(SWITCH_CLASS, [INST, cls])

    def set_instance(self, mode):
        self.m.write(INST + 4, mode, 4)
        self.m.write(INST + 8, 1, 4)
        self.m.write(INST + 0x1C, 0, 4)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--ui-tables", required=True, help="generated ui_tables.cpp (tools/generate.py tables)")
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "ui_layout_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    elements = element_addresses(args.ui_tables)
    rows = []

    def scenario(name):
        return Scenario(pe, elements, name)

    # --- options ---
    pages = [("display", 0x4DD4A0), ("audio", 0x4DD508), ("game", 0x4DD570), ("controls", 0x4DD5D8), ("redefine", 0x4DD640), ("adventure", 0x4DD6A8), ("swim", 0x4DD710), ("shoot", 0x4DD778),
             ("fight", 0x4DD7E0), ("controller", 0x4DD848), ("device", 0x4DD8B0), ("confirm", 0x4DD3D0), ("main", 0x4DD438)]
    for mode in (0, 1):
        s = scenario("options%d" % mode)
        s.slots = {9} if mode == 0 else {0x1D}
        s.set_instance(0)
        s.run(0x490D50, [INST])  # ConfigureOptionsScreenSlide
        s.snapshot("init")
        for label, cls in pages:
            s.switch(cls)
            s.snapshot(label)
        rows += s.rows

    # --- Sneak ---
    tabs = [("identity", 0x4DED80), ("slider", 0x4DEDE8), ("inventory", 0x4DEE50), ("memory", 0x4DEF88), ("options", 0x4DF058), ("quit", 0x4DF0C0), ("useon", 0x4DEEB8), ("memorydetail", 0x4DEFF0),
            ("preview", 0x4DEF20), ("identity2", 0x4DED80)]
    for mode in (0, 1):
        s = scenario("sneak%d" % mode)
        s.set_instance(mode)
        s.run(0x49B400, [INST])  # InitializeSneakDeviceScreen
        s.snapshot("init")
        for label, cls in tabs:
            s.switch(cls)
            s.snapshot(label)
        rows += s.rows

    s = scenario("sneak2")  # the videophone (screen 0)
    s.set_instance(2)
    s.run(0x49B400, [INST])
    s.snapshot("init")
    rows += s.rows

    # --- shops ---
    for variant in range(10):
        s = scenario("shop%d" % variant)
        s.set_instance(variant)
        s.run(0x4AE540, [INST])  # InitializeShopScreen
        s.snapshot("init")
        rows += s.rows

    # --- Multiplan ---
    s = scenario("multiplan")
    s.set_instance(-1 & 0xFFFFFFFF)
    s.run(0x4B01F0, [INST])
    s.snapshot("init")
    for step, key in enumerate((8, 8, 8, 4, 8, 8), 1):  # down, down, down, up, down, down: the four buttons both ways
        s.m.write(INST + 0x6C, key, 4)
        s.run(0x4B09A0, [INST, 0x4E53A0])  # HandleMultiplanMenuListInput
        s.snapshot("key%d" % step)
    rows += s.rows

    # --- "main menu" family ---
    inits = [("term", 0x4AF030), ("fsim", 0x4AF130), ("morgue", 0x4AF190), ("archives", 0x4AF200), ("surverror", 0x4AF280), ("survkit", 0x4AF000)]
    for label, address in inits:  # each screen on a fresh state
        s = scenario("terminal-" + label)
        s.set_instance(0)
        s.run(address, [INST])
        s.snapshot("init")
        for step, key in enumerate((8, 8, 2, 4, 1), 1):  # `MoveMenuListSelection`: down, down, right, up, left
            s.m.write(INST + 0x6C, key, 4)
            s.run(0x4AF300, [INST, 0x4E3FE0])
            s.snapshot("key%d" % step)
        s.switch(0x4E4170)  # the detail page: `EnterMenuSubScreen`
        s.snapshot("detail")
        rows += s.rows
    s = scenario("terminal-chain")  # the same screens one after another: writes add up on the state left by the previous one
    s.set_instance(0)
    for label, address in inits:
        s.run(address, [INST])
        s.snapshot(label)
    rows += s.rows

    # --- pause ---
    for label, pool in (("alone", 1), ("over", 2)):  # `CountActiveObjects`: pause alone (1 pool entry), then over another screen (2)
        s = scenario("pause-" + label)
        s.classes, s.widgets = PAUSE_CLASSES, PAUSE_WIDGETS
        s.set_instance(0xFFFFFFFF)
        for i in range(pool):
            s.m.write(0x4E9820 + 0x7C * i, 1, 4)
        s.run(0x4ADDB0, [INST])  # InitializePauseMenuScreen
        s.snapshot("init")
        s.switch(0x4E2730)  # `OpenPauseQuitConfirmPage`
        s.snapshot("confirm")
        s.switch(0x4E26C8)  # `CancelPauseQuitConfirm`
        s.snapshot("main")
        rows += s.rows

    # --- locks ---
    s = scenario("xachen")
    s.set_instance(0)
    s.run(0x4AF750, [INST])
    s.snapshot("init")
    cycle = [s.m.read(0x4E42E8 + 4 * i, 4) for i in range(14)]
    target = [s.m.read(0x4E4320 + 4 * i, 4) for i in range(4)]
    selectors = [0x4E4380, 0x4E43C8, 0x4E4410, 0x4E4458]
    dials = [0x4E44D0, 0x4E4518, 0x4E4560, 0x4E45A8]
    s.run(0x4AF9D0, [INST, selectors[0]])
    s.snapshot("rotate0")
    for k in range(4):  # each dial up to its target
        guard = 0
        while s.m.read(dials[k] + 0x3C, 4) != target[k] and guard < 20:
            s.run(0x4AF9D0, [INST, selectors[k]])
            guard += 1
        s.snapshot("dial%d" % k)
    rows += s.rows

    s = scenario("den")
    s.set_instance(0)
    s.run(0x4AFB10, [INST])
    s.snapshot("init")
    plan = [(8, 7), (2, 1), (8, 2), (2, 1), (8, 1), (2, 1), (8, 3)]  # (key, repeats): 7, 2, 1, 3
    step = 0
    for key, times in plan:
        for _ in range(times):
            step += 1
            s.m.write(INST + 0x6C, key, 4)
            s.run(0x4AFBE0, [INST, 0x4E4970])
            s.snapshot("key%d" % step)
    s.m.write(INST + 0x6C, 4, 4)  # up: the digit goes back one notch (the combination is wrong again, the colors stay)
    s.run(0x4AFBE0, [INST, 0x4E4970])
    s.snapshot("up")
    rows += s.rows

    s = scenario("gandhar")
    s.set_instance(0)
    s.run(0x4AFDF0, [INST])
    s.snapshot("init")
    cells = [(0, 5), (1, 3), (4, 2), (5, 4)]  # (row, column)
    row, col = 0, 0
    step = 0
    for r, c in cells:
        while col < c:
            col += 1
            step += 1
            s.m.write(INST + 0x6C, 2, 4)
            s.run(0x4AFE90, [INST, 0x4E4C98])
            s.snapshot("move%d" % step)
        while col > c:
            col -= 1
            step += 1
            s.m.write(INST + 0x6C, 1, 4)
            s.run(0x4AFE90, [INST, 0x4E4C98])
            s.snapshot("move%d" % step)
        while row < r:
            row += 1
            step += 1
            s.m.write(INST + 0x6C, 8, 4)
            s.run(0x4AFE90, [INST, 0x4E4C98])
            s.snapshot("move%d" % step)
        s.run(0x4AFF90, [INST, 0x4E4B18])  # PlaceCombinationSymbol on the cursor element
        step += 1
        s.snapshot("place%d" % step)
    rows += s.rows

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# step (scenario:step) \\t element address (\"-\": step marker) \\t field \\t value (different from the initial `.data` state)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} lines written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
