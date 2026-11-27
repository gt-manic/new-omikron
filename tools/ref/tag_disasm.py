#!/usr/bin/env python3
"""Tag bytecode disassembler for Omikron: The Nomad Soul (153 opcodes: name + operand size in bytes).

Instruction encoding:

    instruction := opcode:u8  operand[dwOperandSize]        (little-endian)

- indirect reference: on a 16-bit operand, bit ``0x4000`` means the effective value
  is ``pVarTable[(operand & 0x3FFF)]`` (local variable);
- sentinel ``0xFFFF``;
- relative jumps (0x04 JumpTagRelative, 0x05/0x06 conditional): target =
  address of the **first byte after the operand** + ``int16(operand)``.

Where the bytecode lives in the game data:
- ``SCPTDATA\\*.SCX`` containers (object scripts, ``Script_*`` VM);
- the ``IAM\\SCENE`` resource: for each scene, the "tags/zones" table
  (``0x44``-byte entries, header pointer at ``+0x10``, ``int16`` count at
  ``+0x2C``) holds **three script pointers** (``reloc`` offsets from the start of the
  scene record): ``pEntryMode1``, ``pEntryMode2``, ``pEntryMode3`` of the
  ``TagContext``. This is the bytecode the tag VM runs.

Usage:
    python3 tools/ref/tag_disasm.py ops                          # list the opcodes
    python3 tools/ref/tag_disasm.py screens                      # I2D screen table
    python3 tools/ref/tag_disasm.py disasm RAW --offset 0x10 --length 0x40
    python3 tools/ref/tag_disasm.py scene IAM/SCENE --index 0     # scripts of one scene
    python3 tools/ref/tag_disasm.py scan  IAM/SCENE               # look for screen opcodes
    python3 tools/ref/tag_disasm.py scan  IAM/SCENE --opcode 0x46
"""
from __future__ import annotations

import argparse
import os
import struct
import sys
from dataclasses import dataclass, field
from typing import Iterator, Optional

# ---------------------------------------------------------------------------
# Opcode table
# ---------------------------------------------------------------------------
# (opcode, mnemonic, operand_bytes).
_OPS_ROWS = [
    (0x00, "DebugDumpTagBytecode", 0), (0x01, "TraceTagBytecodeDump", 0),
    (0x02, "TagOpcodeNop", 0), (0x03, "EndTagScriptBlock", 0),
    (0x04, "JumpTagRelative", 2), (0x05, "JumpTagIfTrue", 2),
    (0x06, "JumpTagIfFalse", 2), (0x07, "PushTagConstantByte", 1),
    (0x08, "PushTagConstantShort", 2), (0x09, "PushTagConstantInt", 4),
    (0x0A, "PushTagScenarioVariable", 2), (0x0B, "DropTagValue", 0),
    (0x0C, "ClearTagVariable", 2), (0x0D, "SetTagVariableOne", 2),
    (0x0E, "SetTagVariableByte", 3), (0x0F, "SetTagVariableShort", 4),
    (0x10, "SetTagVariableInt32", 6), (0x11, "AssignTagVariableFromVar", 4),
    (0x12, "StoreTagValueToVariable", 2), (0x13, "AddTagVariable", 2),
    (0x14, "SubTagVariable", 2), (0x15, "MulTagVariable", 2),
    (0x16, "DivTagVariable", 2), (0x17, "AndTagVariable", 2),
    (0x18, "OrTagVariable", 2), (0x19, "CompareTagEqualValues", 0),
    (0x1A, "CompareTagLessThan", 0), (0x1B, "CompareTagGreaterThan", 0),
    (0x1C, "CompareTagLessOrEqual", 0), (0x1D, "CompareTagGreaterOrEqual", 0),
    (0x1E, "CompareTagDifferentValues", 0), (0x1F, "AddTagOperands", 0),
    (0x20, "SubTagOperands", 0), (0x21, "MulTagOperands", 0),
    (0x22, "DivTagOperands", 0), (0x23, "BitwiseAndTagOperands", 0),
    (0x24, "BitwiseOrTagOperands", 0), (0x25, "LogicalAndTagOperands", 0),
    (0x26, "LogicalOrTagOperands", 0), (0x27, "NegateTagOperand", 0),
    (0x28, "LogicalNotTagOperand", 0), (0x29, "ComplementTagOperand", 0),
    (0x2A, "SwitchTagCaseByte", 3), (0x2B, "SwitchTagCaseShort", 4),
    (0x2C, "SwitchTagCaseInt", 6), (0x2D, "SwitchTagArea", 2),
    (0x2E, "SwapTagCameraObject", 4), (0x2F, "HandleAreasTag", 6),
    (0x30, "StartTagAreaTransition", 2), (0x31, "HandleObjectCheckTag", 6),
    (0x32, "AddTaggedObject", 4), (0x33, "HandleObjectRemoveTag", 4),
    (0x34, "RemoveTaggedObjectsByFlag", 4), (0x35, "DebugPrintTagCameraName", 2),
    (0x36, "InitTagCamera", 0), (0x37, "LoadTagAnimBank", 2),
    (0x38, "SwapTagActiveCharacter", 2), (0x39, "ActivateTagAreaScene", 6),
    (0x3A, "LoadTagAreaScene", 6), (0x3B, "BindSceneObjectToCharacter", 6),
    (0x3C, "HandleCharacterPlacementTag", 6), (0x3D, "LoadTagDialog", 2),
    (0x3E, "StartTagDuel", 6), (0x3F, "TriggerTagSceneEvent", 2),
    (0x40, "EnableTagZone", 2), (0x41, "DisableTagZone", 2),
    (0x42, "HandleObjectSelectTag", 2), (0x43, "HandleObjectActivateTag", 4),
    (0x44, "ClearTagActiveObject", 0), (0x45, "DetachTagCharacterItem", 2),
    (0x46, "ShowTagI2DBitmap", 6), (0x47, "LoadTagLinkedScene", 4),
    (0x48, "UnloadTagLinkedScene", 2), (0x49, "GotoTagSceneAddress", 2),
    (0x4A, "ReservedTagOpcode74", 0), (0x4B, "ReadTagSelectedObjectId", 2),
    (0x4C, "AttachTagSceneChild", 2), (0x4D, "UnlinkTagSceneObject", 2),
    (0x4E, "PlaceTagCharacterInScene", 4), (0x4F, "RemoveTagCharacterFromScene", 2),
    (0x50, "StartTagSpawnSearch", 2), (0x51, "EndTagFight", 2),
    (0x52, "TriggerTagCharacterAction", 2), (0x53, "StopTagCharacterShoot", 2),
    (0x54, "HandleCharactersCombatTag", 6), (0x55, "SetTagShootTarget", 4),
    (0x56, "ReadTagCharacterStatIntoVar", 6), (0x57, "EnableTagAddress", 2),
    (0x58, "DisableTagAddress", 2), (0x59, "StartTagSceneEvent", 2),
    (0x5A, "ReplaceTagSceneObject", 4), (0x5B, "GetTagActiveCharacterId", 2),
    (0x5C, "DisplayTagMessage", 2), (0x5D, "AssignTagCharacterStatFromVar", 6),
    (0x5E, "LoadTagBitmap", 2), (0x5F, "SetTagCameraEntity", 6),
    (0x60, "WaitTagCameraEntity", 6), (0x61, "PositionTagSceneObject", 2),
    (0x62, "PositionTagObjectAtCharacter", 4), (0x63, "MoveTagCharacterToObject", 2),
    (0x64, "SkipTagOperandDword", 4), (0x65, "ReservedTagOpcode101", 0),
    (0x66, "ReservedTagOpcode102", 0), (0x67, "PlayTagMusic", 6),
    (0x68, "ShowActivePerso", 0), (0x69, "HideActivePerso", 0),
    (0x6A, "SetTagCombatFlag", 0), (0x6B, "ClearTagCombatFlag", 0),
    (0x6C, "ReservedTagOpcode108", 0), (0x6D, "ReservedTagOpcode109", 0),
    (0x6E, "ResetTagGameTimer", 0), (0x6F, "SuspendTagGameTimer", 0),
    (0x70, "ReactivateTagGameTimer", 0), (0x71, "SetTagTimerLimitSeconds", 2),
    (0x72, "SetTagGameTimerFlags", 2), (0x73, "QueryTagGameTimerElapsed", 2),
    (0x74, "ResetTagInventory", 0), (0x75, "ResetTagSpawn", 0),
    (0x76, "BeginTagScreenColorFade", 8), (0x77, "BeginTagScreenFlash", 8),
    (0x78, "SetTagVariableRandom", 6), (0x79, "SkipTagOperandWord", 2),
    (0x7A, "EnableTagPath", 2), (0x7B, "DisableTagPath", 2),
    (0x7C, "ReservedTagOpcode124", 0), (0x7D, "ReservedTagOpcode125", 0),
    (0x7E, "SetTagCameraSceneWait", 6), (0x7F, "ResetTagPlayerMovement", 0),
    (0x80, "MoveTagObjectsBetweenLists", 8), (0x81, "DisableTagCharacterFallReaction", 0),
    (0x82, "EnableTagCharacterFallReaction", 0), (0x83, "StartTagMusicVolumeFade", 4),
    (0x84, "EnableTagScreenFade", 0), (0x85, "DisableTagScreenFade", 0),
    (0x86, "RestoreTagMirrorNode", 0), (0x87, "SuspendTagMirrorNode", 0),
    (0x88, "StartTagCameraShake", 4), (0x89, "StopTagCutscene", 0),
    (0x8A, "EnableTagCharacterLookAt", 2), (0x8B, "DisableTagCharacterLookAt", 2),
    (0x8C, "ReservedTagOpcode140", 0), (0x8D, "ReservedTagOpcode141", 0),
    (0x8E, "InsertTagBestTimeAndShowScores", 6), (0x8F, "StoreTagUnreadObjectId", 2),
    (0x90, "StartTagSpeechMorph", 6), (0x91, "StopTagSecondaryAudio", 0),
    (0x92, "EnableTagRadar", 0), (0x93, "DisableTagRadar", 0),
    (0x94, "SaveTagObjectSnapshot", 0), (0x95, "RestoreTagObjectSnapshot", 0),
    (0x96, "EnableTagRenderBackend1", 0), (0x97, "EnableTagRenderBackend0", 0),
    (0x98, "StartTagCinematicScene", 0),
]
OPERAND_SIZE = {op: size for op, _name, size in _OPS_ROWS}
OPCODE_NAME = {op: name for op, name, _size in _OPS_ROWS}
MAX_OPCODE = max(OPERAND_SIZE)

# Opcodes whose 16-bit operand is a relative jump.
RELATIVE_JUMPS = {0x04, 0x05, 0x06}

# ---------------------------------------------------------------------------
# I2D screen table (id -> (bitmap, IAM category, task))
# Dump of the table at 0x4cb640 in Runtime.exe (stride 0x5C), see LoadI2DBitmap.
# ---------------------------------------------------------------------------
SCREENS = {
    0:  ("sneak.bmp", "Sneak", None),
    2:  ("Multipla.bmp", "Multip", None),
    4:  ("Ascen.bmp", "Lift", None),
    5:  ("Ecran36.bmp", "Term", "InitializeTerminalScreen"),
    7:  ("sneak.bmp", "Sneak", None),
    9:  ("sneak.bmp", "Sneak", None),
    11: ("Ecran36.bmp", "Fsim", "InitializeFightSimScreen"),
    12: ("Gandhar.bmp", "Gand", None),
    13: ("Den00.bmp", "Den", None),
    14: ("Xanoir1.bmp", None, None),
    15: ("Ecran36.bmp", "Surv", None),
    16: ("Ecran36.bmp", "Surv", None),
    17: ("Ecran36.bmp", "Surv", None),
    18: ("ecran36.bmp", "Arch", None),
    19: ("Ecran36.bmp", "Morg", None),
    20: ("boutiq.bmp", "Buy", "InitializeShopScreen"),
    21: ("boutiq.bmp", "Buy", "InitializeShopScreen"),
    22: ("boutiq.bmp", "Buy", "InitializeShopScreen"),
    23: ("boutiq.bmp", "Buy", "InitializeShopScreen"),
    24: ("boutiq.bmp", "Buy", "InitializeShopScreen"),
    25: ("boutiq.bmp", "Buy", "InitializeShopScreen"),
    26: ("boutiq.bmp", "Buy", "InitializeShopScreen"),
    27: ("boutiq.bmp", "Buy", "InitializeShopScreen"),
    28: ("boutiq.bmp", "Buy", "InitializeShopScreen"),
    29: ("gfxint.bmp", "Menu", "InitializeStartMenuScreen"),
    30: ("gfxint.bmp", "Save", "InitializeSaveGameScreen"),
    31: ("gfxint.bmp", "Pause", "InitializePauseMenuScreen"),
    32: ("boutiq.bmp", "Buy", "InitializeShopScreen"),
    33: ("meca.BMP", "Meca", "InitializeShootMecaScreen"),
    34: (None, "Shoot", None),
    35: (None, "Options", "ConfigureOptionsScreenSlide"),
    36: ("shooting.bmp", "HScore", "InitializeHighScoreScreen"),
}


# ---------------------------------------------------------------------------
# Decoding
# ---------------------------------------------------------------------------
@dataclass
class Instr:
    offset: int           # offset from the start of the buffer
    opcode: int
    name: str
    operands: bytes
    target: Optional[int] = None     # absolute target (buffer offset) of relative jumps
    indirect: Optional[int] = None   # local variable index if indirect


def _u16(b: bytes) -> int:
    return struct.unpack_from("<H", b)[0]


def decode(data: bytes, offset: int = 0, limit: Optional[int] = None) -> Iterator[Instr]:
    """Decodes the bytecode linearly from ``offset`` up to the first ``0x03``.

    A branching script can have code after that first ``0x03`` (the "else" branch of a 0x06). Jump
    following is in ``tools/gen_tag_golden.py`` (``disassemble``) and ``src/vm/tag_disasm.cpp``."""
    n = len(data) if limit is None else min(len(data), offset + limit)
    pc = offset
    while pc < n:
        op = data[pc]
        size = OPERAND_SIZE.get(op)
        if size is None or pc + 1 + size > len(data):
            # unknown (out of table) or truncated opcode: stop
            yield Instr(pc, op, f"<invalid:{op:#04x}>", b"")
            return
        operands = data[pc + 1: pc + 1 + size]
        instr = Instr(pc, op, OPCODE_NAME[op], operands)
        if op in RELATIVE_JUMPS and len(operands) >= 2:
            rel = struct.unpack_from("<h", operands, 0)[0]
            instr.target = pc + 1 + size + rel          # base = end of the instruction
        if size >= 2:
            v = _u16(operands)
            if v != 0xFFFF and (v & 0x4000):
                instr.indirect = v & 0x3FFF
        yield instr
        pc += 1 + size
        if op == 0x03:            # EndTagScriptBlock
            return


def _fmt_operands(ins: Instr) -> str:
    parts = []
    b = ins.operands
    if b:
        parts.append(b.hex(" "))
    extra = []
    if ins.target is not None:
        extra.append(f"-> {ins.target:#x}")
    if ins.indirect is not None:
        extra.append(f"var[{ins.indirect}]")
    # show the shorts (common case), indirect reference aside
    if len(b) == 1:
        extra.append(f"byte={b[0]:#04x}")
    if len(b) >= 2:
        shorts = [struct.unpack_from("<H", b, i)[0] for i in range(0, len(b) - 1, 2)]
        extra.append("shorts=" + ",".join(f"{s:#06x}" for s in shorts))
    return ("  " + "  ".join(extra)) if extra else ""


def format_instr(ins: Instr, base: int = 0) -> str:
    return f"{base + ins.offset:08x}: {ins.name}{_fmt_operands(ins)}"


# ---------------------------------------------------------------------------
# IAM\SCENE container
# ---------------------------------------------------------------------------
@dataclass
class TagEntry:
    index: int
    file_offset: int                 # file offset of the 0x44 entry
    tag_id: int                      # int16 at +0x40
    scripts: list[int] = field(default_factory=list)   # file offsets of the 3 scripts


@dataclass
class Scene:
    index: int
    offset: int                      # file offset of the record
    size: int
    entry_table: int                 # file offset of the tag table
    entry_count: int
    entries: list[TagEntry] = field(default_factory=list)


def _u32(data: bytes, off: int) -> int:
    return struct.unpack_from("<I", data, off)[0]


def _i16(data: bytes, off: int) -> int:
    return struct.unpack_from("<h", data, off)[0]


def parse_iam_scene(data: bytes) -> list[Scene]:
    """Parses ``IAM\\SCENE`` (directory page of 256 x {offset,size}, see
    ``LoadResourceEntry`` mode 0)."""
    scenes: list[Scene] = []
    for i in range(min(256, len(data) // 8)):
        off = _u32(data, i * 8)
        size = _u32(data, i * 8 + 4)
        if off == 0 and size == 0:
            break
        if off + 0x36 > len(data):
            break
        # scene header: reloc of the tag table pointer at +0x10,
        # int16 count at +0x2c; 0x44-byte entries, 3 script pointers (reloc) at +0/+4/+8.
        entry_reloc = _u32(data, off + 0x10)
        count = _i16(data, off + 0x2C)
        entry_table = off + entry_reloc if entry_reloc else 0
        scene = Scene(i, off, size, entry_table, count)
        if entry_table and 0 <= count <= 4096:
            for j in range(count):
                eo = entry_table + j * 0x44
                if eo + 0x44 > len(data):
                    break
                tag_id = _i16(data, eo + 0x40)
                scripts = []
                for k in range(3):
                    p = _u32(data, eo + 4 * k)
                    scripts.append(off + p if p else 0)
                scene.entries.append(TagEntry(j, eo, tag_id, scripts))
        scenes.append(scene)
    return scenes


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------
def _read(path: str) -> bytes:
    with open(path, "rb") as f:
        return f.read()


def cmd_ops(_a) -> int:
    for op, name, size in _OPS_ROWS:
        print(f"{op:3d}  {op:#04x}  {name:<32} {size}")
    return 0


def cmd_screens(_a) -> int:
    print(f"{'id':>3}  {'bitmap':<14} {'IAM category':<16} task")
    for sid in sorted(SCREENS):
        bmp, cat, task = SCREENS[sid]
        print(f"{sid:>3}  {bmp or '-':<14} {cat or '-':<16} {task or ''}")
    return 0


def cmd_disasm(a) -> int:
    data = _read(a.raw)
    for ins in decode(data, a.offset, a.length):
        print(format_instr(ins, a.base))
    return 0


def _print_scene(data: bytes, scene: Scene, show_ops: bool) -> None:
    print(f"== scene #{scene.index} (file {scene.offset:#x}, size {scene.size:#x}, "
          f"tag table {scene.entry_table:#x}, {scene.entry_count} entries)")
    for e in scene.entries:
        print(f"  tag #{e.index} id={e.tag_id} @{e.file_offset:#x} "
              f"scripts=[{', '.join(hex(s) for s in e.scripts if s)}]")
        for k, s in enumerate(e.scripts):
            if not s:
                continue
            print(f"    mode{k + 1} @{s:#x}:")
            for ins in decode(data, s, 0x200):
                line = "      " + format_instr(ins)
                if ins.name == "ShowTagI2DBitmap":
                    sid = struct.unpack_from("<H", ins.operands, 0)[0]
                    info = SCREENS.get(sid)
                    line += f"   ; screen {sid}" + (
                        f" = {info[1]} ({info[0]})" if info else "")
                print(line)
                if ins.opcode == 0x03:
                    break


def cmd_scene(a) -> int:
    data = _read(a.iam_scene)
    scenes = parse_iam_scene(data)
    sel = [s for s in scenes if s.index == a.index] if a.index is not None else scenes
    if not sel:
        print("scene not found", file=sys.stderr)
        return 1
    for s in sel:
        _print_scene(data, s, a.ops)
    return 0


def cmd_scan(a) -> int:
    data = _read(a.iam_scene)
    scenes = parse_iam_scene(data)
    opcode = a.opcode if a.opcode is not None else 0x46
    hits = 0
    for s in scenes:
        for e in s.entries:
            for k, off in enumerate(e.scripts):
                if not off:
                    continue
                instrs = list(decode(data, off, 0x400))
                if not any(i.opcode == opcode for i in instrs):
                    continue
                hits += 1
                hdr = f"scene {s.index:>2} tag {e.tag_id:>5} mode{k + 1} @{off:#06x}"
                print(f"\n### {hdr}")
                for ins in instrs:
                    line = "    " + format_instr(ins)
                    if ins.opcode == 0x46:
                        sid = struct.unpack_from("<H", ins.operands, 0)[0]
                        info = SCREENS.get(sid)
                        line += f"   ; SCREEN {sid}" + (
                            f" = {info[1]} ({info[0]})" if info else "")
                    print(line)
                    if ins.opcode == 0x03:
                        break
    print(f"\n{hits} script(s) containing opcode {opcode:#04x} ({OPCODE_NAME.get(opcode, '?')})")
    return 0


def main(argv: Optional[list[str]] = None) -> int:
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    sub.add_parser("ops", help="list the opcodes").set_defaults(fn=cmd_ops)
    sub.add_parser("screens", help="I2D screen table").set_defaults(fn=cmd_screens)

    d = sub.add_parser("disasm", help="disassemble a raw bytecode blob")
    d.add_argument("raw")
    d.add_argument("--offset", type=lambda x: int(x, 0), default=0)
    d.add_argument("--length", type=lambda x: int(x, 0), default=None)
    d.add_argument("--base", type=lambda x: int(x, 0), default=0)
    d.set_defaults(fn=cmd_disasm)

    sc = sub.add_parser("scene", help="tag scripts of one (or every) scene")
    sc.add_argument("iam_scene")
    sc.add_argument("--index", type=lambda x: int(x, 0), default=None)
    sc.add_argument("--ops", action="store_true", help="(reserved)")
    sc.set_defaults(fn=cmd_scene)

    sn = sub.add_parser("scan", help="look for an opcode in every tag script")
    sn.add_argument("iam_scene")
    sn.add_argument("--opcode", type=lambda x: int(x, 0), default=None)
    sn.set_defaults(fn=cmd_scan)

    a = p.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    raise SystemExit(main())
