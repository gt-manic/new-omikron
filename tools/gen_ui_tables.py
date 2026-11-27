#!/usr/bin/env python3
"""Generates src/game/ui_tables.cpp: the static tables of the UI object system (page classes, widgets, elements) of `Runtime.exe`.

The original keeps its screens in initialized data (`.data`) that the code then mutates (current index, flags): this script
reads the initial values from the executable on disk and writes equivalent C++ arrays. It starts from known root classes and
follows the links (class widgets, widget elements, element child class, parent class); each shared structure is written once
(the Sneak tab bar is a single widget for all its pages).

Layout (`UpdateObjectClassState` (0x42a430), `MoveMenuPageSelection` (0x42a5c0), `MoveMenuElementSelection` (0x42a7e0)):
  class   : +0x00 parent class (0: none), +0x04 enter, +0x08 leave, +0x10 class handler, +0x18 focused widget (short), +0x1C widget count (short),
            +0x20.. widget pointers, +0x48 / +0x4C flags, +0x50 list selection memory (options screen)
  widget  : +0x00 element count (short), +0x02 current index (short), +0x04 handler, +0x08 flags (short), +0x0C element array, +0x10 / +0x14 flags, +0x18 total
  element : +0x1C id, +0x20 text provider, +0x24 type, +0x28 activation callback, +0x2C child class, +0x30 / +0x34 / +0x38 flags, +0x3C index in the object list
  display (`DrawUiElement` (0x4764a0), `BuildUiElementRenderParams` (0x4769a0), `DrawUiChildElements` (0x476340)): element +0x00..+0x06 x, y, width, height (i16, 640 x 480 frame),
            +0x08..+0x0A color, +0x0B layer, +0x14 pre-draw hook, +0x18 static text, +0x1E text section (i16), +0x24 (low byte) font code (0xFF: none);
            class +0x0C page draw hook, +0x54 / +0x56 page position (i16)

Usage:
    python3 tools/gen_ui_tables.py --game-dir <installation>
"""

import argparse
import os
import struct

# Root classes, one group per line: Sneak pages (`InitializeSneakDeviceScreen` (0x49b400)) and the classes its handlers install
# through `SwitchObjectClass`; start menu pages (`InitializeStartMenuScreen` (0x479d10)) and the save screen 0x1E with its pages;
# pause 0x1F; the thirteen options pages 0x23; the three shop pages (0x14 to 0x20); the "main menu" family (Term 0x05, Fsim 0x0B,
# Morg 0x13, Arch 0x12, Surv 0x0F to 0x11; `HandleMenuEntryAction` (0x4af410)); combination locks (0x0E Xachen, 0x0D Den,
# 0x0C Gandhar); Multiplan 0x02 (main, examine, delete confirmation); high scores 0x24; lift 0x04 (`InitializeLiftScreen`
# (0x4b00b0)); shoot screens 0x22 "SHOOT HUMAN" (`InitializeShootHumanScreen` (0x42e4a0)) and 0x21 "SHOOT MECA"
# (`InitializeShootMecaScreen` (0x42e3a0)). New roots go last so existing indices do not move.
ROOTS = [0x004ded80, 0x004dede8, 0x004dee50, 0x004deeb8, 0x004def88, 0x004df058, 0x004df0c0, 0x004deff0, 0x004def20, 0x004df128, 0x004df190,
         0x004cf218, 0x004cf280, 0x004cf2e8, 0x004cf350, 0x004cf3b8, 0x004cf420, 0x004cf488, 0x004e2ed8, 0x004e2fb0, 0x004e3080,
         0x004e26c8, 0x004e2730,
         0x004dd438, 0x004dd3d0, 0x004dd4a0, 0x004dd508, 0x004dd570, 0x004dd5d8, 0x004dd640, 0x004dd6a8, 0x004dd710, 0x004dd778, 0x004dd7e0, 0x004dd848, 0x004dd8b0,
         0x004e3970, 0x004e3a40, 0x004e39d8,
         0x004e4108, 0x004e4170,
         0x004e4620, 0x004e4990, 0x004e4cb8,
         0x004e5930, 0x004e5998, 0x004e5a00,
         0x004e22f0,
         0x004e50e8,
         0x004c4618, 0x004c4578]


class Pe:
    def __init__(self, data):
        self.data = data
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        count = struct.unpack_from("<H", data, pe + 6)[0]
        opt = struct.unpack_from("<H", data, pe + 20)[0]
        self.base = struct.unpack_from("<I", data, pe + 24 + 28)[0]
        table = pe + 24 + opt
        self.sections = []
        for i in range(count):
            _, vsize, vaddr, rsize, raw = struct.unpack_from("<8sIIII", data, table + 40 * i)
            self.sections.append((self.base + vaddr, max(vsize, rsize), raw))

    def read(self, va, size):
        for start, length, raw in self.sections:
            if start <= va and va + size <= start + length:
                return self.data[raw + va - start: raw + va - start + size]
        raise SystemExit("address 0x%08x outside the sections" % va)

    def u32(self, va):
        return struct.unpack("<I", self.read(va, 4))[0]

    def i16(self, va):
        return struct.unpack("<h", self.read(va, 2))[0]

    def u16(self, va):
        return struct.unpack("<H", self.read(va, 2))[0]


def load_symbols(path):
    names = {}
    if path:
        with open(path, encoding="utf-8") as f:
            for line in f:
                if line.startswith("#"):
                    continue
                cols = line.rstrip("\n").split("\t")
                if len(cols) >= 3:
                    names[int(cols[0], 16)] = cols[2]
    return names


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--symbols", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "table_names.tsv"))
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "src", "game", "ui_tables.cpp"))
    args = ap.parse_args()
    with open(os.path.join(args.game_dir, "Runtime.exe"), "rb") as f:
        pe = Pe(f.read())
    names = load_symbols(args.symbols)

    classes, widgets, elements = [], [], []  # addresses, in discovery order
    cls_index, wid_index, el_index = {}, {}, {}

    def add_element(a):
        if a not in el_index:
            el_index[a] = len(elements)
            elements.append(a)
        return el_index[a]

    def add_widget(a):
        if a in wid_index:
            return wid_index[a]
        wid_index[a] = len(widgets)
        widgets.append(a)
        count = pe.i16(a)
        items = pe.u32(a + 0x0C)
        for i in range(count):
            e = pe.u32(items + 4 * i)
            add_element(e)
            child = pe.u32(e + 0x2C)
            if child:
                add_class(child)
        return wid_index[a]

    def add_class(a):
        if a in cls_index:
            return cls_index[a]
        cls_index[a] = len(classes)
        classes.append(a)
        parent = pe.u32(a)
        if parent:
            add_class(parent)
        for i in range(pe.i16(a + 0x1C)):
            add_widget(pe.u32(a + 0x20 + 4 * i))
        return cls_index[a]

    for r in ROOTS:
        add_class(r)

    def sym(va):
        if va == 0:
            return "0"
        return "0x%08x" % va

    def comment(va):
        return "  // " + names[va] if va in names else ""

    out = []
    w = out.append
    w("// Generated by tools/gen_ui_tables.py from Runtime.exe: do not edit by hand.")
    w("// Static tables of the UI object system (Sneak, start menu, save screen and other pages): initial values read from the `.data` section; see game/ui_objects.h.")
    w("#include \"game/ui_objects.h\"")
    w("")
    w("namespace omikron::game::ui {")
    w("")
    w("// Elements: address, id (+0x1C), text provider (+0x20), type (+0x24), activation callback (+0x28), child class (index, -1: none), flags +0x30 / +0x34 / +0x38.")
    w("const ElementDef kElementDefs[] = {")
    for a in elements:
        child = pe.u32(a + 0x2C)
        w("    {0x%08x, 0x%08x, %s, 0x%x, %s, %d, 0x%08x, 0x%08x, 0x%08x},%s" % (
            a, pe.u32(a + 0x1C), sym(pe.u32(a + 0x20)), pe.u32(a + 0x24), sym(pe.u32(a + 0x28)),
            cls_index[child] if child else -1, pe.u32(a + 0x30), pe.u32(a + 0x34), pe.u32(a + 0x38),
            comment(pe.u32(a + 0x28)) or comment(pe.u32(a + 0x20))))
    w("};")
    w("const int kElementDefCount = %d;" % len(elements))
    w("")
    w("// Elements of each widget, back to back (indices into kElementDefs).")
    w("const int kWidgetElements[] = {")
    firsts = []
    pos = 0
    for a in widgets:
        count = pe.i16(a)
        items = pe.u32(a + 0x0C)
        firsts.append(pos)
        w("    " + ", ".join(str(el_index[pe.u32(items + 4 * i)]) for i in range(count)) + ",  // widget 0x%08x" % a)
        pos += count
    w("};")
    w("")
    w("// Widgets: address, element count, current index, handler (+0x04), flags +0x08 (short), first element in kWidgetElements, flags +0x10 / +0x14, total (+0x18).")
    w("const WidgetDef kWidgetDefs[] = {")
    for a, first in zip(widgets, firsts):
        w("    {0x%08x, %d, %d, %s, 0x%x, %d, 0x%08x, 0x%08x, %d},%s" % (
            a, pe.i16(a), pe.i16(a + 2), sym(pe.u32(a + 4)), pe.u16(a + 8), first, pe.u32(a + 0x10), pe.u32(a + 0x14), pe.u32(a + 0x18),
            comment(pe.u32(a + 4))))
    w("};")
    w("const int kWidgetDefCount = %d;" % len(widgets))
    w("")
    w("// Widgets of each class, back to back (indices into kWidgetDefs).")
    w("const int kClassWidgets[] = {")
    cfirsts = []
    pos = 0
    for a in classes:
        n = pe.i16(a + 0x1C)
        cfirsts.append(pos)
        w("    " + ", ".join(str(wid_index[pe.u32(a + 0x20 + 4 * i)]) for i in range(n)) + ",  // class 0x%08x" % a)
        pos += n
    w("};")
    w("")
    w("// Classes: address, parent class (index, -1: none), enter (+0x04), leave (+0x08), handler (+0x10), focused widget (+0x18), widget count (+0x1C), first widget in kClassWidgets, flags +0x48 / +0x4C, selection memory +0x50.")
    w("const ClassDef kClassDefs[] = {")
    for a, first in zip(classes, cfirsts):
        parent = pe.u32(a)
        w("    {0x%08x, %d, %s, %s, %s, %d, %d, %d, 0x%08x, 0x%08x, 0x%08x},%s" % (
            a, cls_index[parent] if parent else -1, sym(pe.u32(a + 4)), sym(pe.u32(a + 8)), sym(pe.u32(a + 0x10)), pe.i16(a + 0x18), pe.i16(a + 0x1C), first,
            pe.u32(a + 0x48), pe.u32(a + 0x4C), pe.u32(a + 0x50),
            "  // enter " + names.get(pe.u32(a + 4), "") + (" / handler " + names.get(pe.u32(a + 0x10), "") if pe.u32(a + 0x10) else "")))
    w("};")
    w("const int kClassDefCount = %d;" % len(classes))
    w("")

    def cstring(va):
        """The static text (up to the null byte) as a C++ literal, non-ASCII bytes in octal."""
        raw = bytearray()
        while True:
            b = pe.read(va + len(raw), 1)[0]
            if b == 0:
                break
            raw.append(b)
        lit = ""
        for b in raw:
            if b in (0x22, 0x5C):
                lit += "\\" + chr(b)
            elif 0x20 <= b < 0x7F:
                lit += chr(b)
            else:
                lit += "\\%03o" % b
        return '"%s"' % lit

    w("// Element display (same order as kElementDefs): x, y, width, height, color R / G / B (+0x08..+0x0A), layer (+0x0B), pre-draw hook (+0x14), static text (+0x18, null: none), text section (+0x1E), font code (+0x24, low byte; 0xFF: none), `DrawClippedQuad` image copy origins (+0x0C / +0x0E lit, +0x10 / +0x12 unlit).")
    w("const ElementDisplay kElementDisplay[] = {")
    for a in elements:
        text = pe.u32(a + 0x18)
        w("    {%d, %d, %d, %d, %d, %d, %d, %d, %s, %s, %d, %d, %d, %d, %d, %d},%s" % (
            pe.i16(a), pe.i16(a + 2), pe.i16(a + 4), pe.i16(a + 6), pe.read(a + 8, 1)[0], pe.read(a + 9, 1)[0], pe.read(a + 0xA, 1)[0], pe.read(a + 0xB, 1)[0],
            sym(pe.u32(a + 0x14)), cstring(text) if text else "nullptr", pe.i16(a + 0x1E), pe.read(a + 0x24, 1)[0],
            pe.i16(a + 0xC), pe.i16(a + 0xE), pe.i16(a + 0x10), pe.i16(a + 0x12), comment(pe.u32(a + 0x14))))
    w("};")
    w("")
    # Page tile maps (`*(class + 0x14)`: 80 bytes, one 64 x 64 tile per cell of a 10 x 8 grid over 640 x 480, read by `DrawUiNumber` (0x476040)).
    tile_sets, tile_of = [], {}
    for a in classes:
        ptr = pe.u32(a + 0x14)
        if ptr and ptr not in tile_of:
            tile_of[ptr] = len(tile_sets)
            tile_sets.append(ptr)
    w("// Page tile maps (`class + 0x14`): 80 cells (10 columns, 8 rows), each the index of the 64 x 64 tile of the screen image to copy there (row x 10 + column in the image).")
    w("const int8_t kClassTiles[][80] = {")
    for ptr in tile_sets:
        w("    {%s}," % ", ".join(str(Pe.sign8(pe.read(ptr + i, 1)[0])) if hasattr(Pe, "sign8") else str((pe.read(ptr + i, 1)[0] ^ 0x80) - 0x80) for i in range(80)))
    w("};")
    w("")
    w("// Class display (same order as kClassDefs): page position (+0x54, +0x56), draw hook (+0x0C) and tile map (+0x14, index into kClassTiles, -1: none).")
    w("const ClassDisplay kClassDisplay[] = {")
    for a in classes:
        w("    {%d, %d, %s, %d},%s" % (pe.i16(a + 0x54), pe.i16(a + 0x56), sym(pe.u32(a + 0x0C)), tile_of.get(pe.u32(a + 0x14), -1), comment(pe.u32(a + 0x0C))))
    w("};")
    w("")

    # I2D screen table (`0x004cb640`, stride 0x5C, 37 entries): id, image (`I2D\\bitmaps`), IAM category, render function (0x00475a50 `RenderUiElementSubtree`, 0x00475ce0 `RenderUiElementWithStateCheck`).
    def cstr(va):
        if va == 0:
            return None
        raw = bytearray()
        while pe.read(va + len(raw), 1)[0]:
            raw.append(pe.read(va + len(raw), 1)[0])
        return raw.decode("latin1")

    w("// I2D screens (table `0x004cb640`, 0x5C-byte entries: id +0x04, image +0x0C, IAM category +0x10, render function +0x20, instance flag words +0x54 / +0x58 (become instance +0x70 / +0x74), sounds +0x24..+0x53: `CopySceneSoundData`), `LoadI2DBitmap` (0x429bb0).")
    w("const ScreenAsset kScreenAssets[] = {")
    for i in range(37):
        e = 0x4CB640 + 0x5C * i
        bmp, cat = cstr(pe.u32(e + 0x0C)), cstr(pe.u32(e + 0x10))
        sounds = ", ".join(str(struct.unpack("<i", struct.pack("<I", pe.u32(e + 0x24 + 4 * k)))[0]) for k in range(12))
        w("    {%d, %s, %s, 0x%08x, 0x%08x, 0x%08x, {%s}}," % (pe.u32(e + 4), '"%s"' % bmp if bmp else "nullptr", '"%s"' % cat if cat else "nullptr", pe.u32(e + 0x20), pe.u32(e + 0x54), pe.u32(e + 0x58), sounds))
    w("};")
    w("const int kScreenAssetCount = 37;")
    # UI sounds (`g_dwSceneSoundDescriptorTable` @ 0x004d0990, 0x14-byte entries up to 0x004d0d14: id, 16-byte name; `I2D\\sounds\\<name>.wav`).
    w("// UI sounds (`g_dwSceneSoundDescriptorTable` @ 0x004d0990, 0x14-byte entries: id, name), played from `I2D\\\\sounds\\\\<name>.wav` (`LoadSceneSoundBuffers` (0x482f30)).")
    w("const UiSoundName kUiSoundNames[] = {")
    count = (0x4D0D14 - 0x4D0990) // 0x14
    for i in range(count):
        e = 0x4D0990 + 0x14 * i
        raw = bytes(pe.read(e + 4, 16)).split(b"\0")[0].decode("latin1")
        w('    {%d, "%s"},' % (struct.unpack("<i", struct.pack("<I", pe.u32(e)))[0], raw))
    w("};")
    w("const int kUiSoundNameCount = %d;" % count)
    w("const ScreenAsset* screenAsset(int id) {")
    w("  for (int i = 0; i < kScreenAssetCount; ++i)")
    w("    if (kScreenAssets[i].id == id) return &kScreenAssets[i];")
    w("  return nullptr;")
    w("}")
    w("")
    w("}  // namespace omikron::game::ui")
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out) + "\n")
    print("%d classes, %d widgets, %d elements written to %s" % (len(classes), len(widgets), len(elements), os.path.normpath(args.out)))
    print("classes (address -> index):", ", ".join("0x%08x=%d" % (a, i) for a, i in cls_index.items()))
    print("widgets (address -> index):", ", ".join("0x%08x=%d" % (a, i) for a, i in wid_index.items()))


if __name__ == "__main__":
    main()
