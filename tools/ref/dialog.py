#!/usr/bin/env python3
"""Reader for Omikron: The Nomad Soul's `IAM\\DIALOG` (choice dialogues, `LoadDialogFile` (0x401800)).

Record (420 in the file, same page directory as IAM\\SCENE):

    +0x00 i16 ownerTagId          +0x02 i16 nEntries          +0x04 i16 nCameras         +0x06 i16 (= nCameras)
    +0x08 nEntries x 0x40         dialogue entries
          nCameras x 0x2C         cameras (same record as the SCENE cameras)
          blocks: tag scripts (bytecode, ending with 0x03) and texts (6 NUL strings), tiled without gaps

Dialogue entry (0x40):

    +0x00..+0x0C  u32 x4  visibility conditions of the 4 choices (tag script, 0 = always visible);
                          `ExecuteDialogCommand(entry, i)` reads `entry + 4 i` and returns the stack top (1 if null)
    +0x10..+0x1C  u32 x4  scripts run when choice i is selected (`RunDialogEntryScript`, `+0x10 + 4 i`)
    +0x20         u32     text: 6 NUL strings: main line, the 4 choice labels, then an extra line
                          (shown after the main line, color 0x8080C0; empty in 1,352 of 1,382 entries)
    +0x24         i16 x4  id of the next entry for each choice (-1 = end of dialogue)
    +0x2C         i16     entry id (lookup key)
    +0x2E         char[10] hex name of the voice / morph (`<name>.3dm`), empty = none
    +0x38 i16 / +0x3A i16: ids of the 2 cameras of the "choice menu" shot (-1 = none); +0x3C / +0x3E: same for the "line" shot

Usage:
    python3 tools/ref/dialog.py verify            # structural check of the 420 records
    python3 tools/ref/dialog.py show N            # readable dump of record N
"""
import argparse
import os
import struct
import sys
from dataclasses import dataclass, field

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import iam_scene as S                                            # noqa: E402
import iam_state as T                                            # noqa: E402
import tag_disasm as D                                           # noqa: E402

ENTRY, CAMERA, HEADER = 0x40, 0x2C, 8
NAME_OFF, NAME_LEN = 0x2E, 10


@dataclass
class Entry:
    index: int
    cond: list                   # 4 offsets (0 = none)
    script: list                 # 4 offsets
    text: int                    # text offset
    next_ids: tuple              # 4 x i16
    id: int
    voice: str
    cams_menu: tuple             # (+0x38, +0x3A)
    cams_line: tuple             # (+0x3C, +0x3E)
    strings: list = field(default_factory=list)   # [line, label0..3, extra line]


@dataclass
class Record:
    index: int
    data: bytes
    owner: int
    entries: list
    cameras: list                # S.Camera (same fields as SCENE)


def script_end(d, p):
    """End (exclusive) of the tag script starting at `p`, None if decoding fails."""
    pc = p
    while pc < len(d):
        op = d[pc]
        if op not in D.OPERAND_SIZE:
            return None
        pc += 1 + D.OPERAND_SIZE[op]
        if op == 0x03:
            return pc
    return None


def parse_record(index, d):
    owner, n, k, k2 = struct.unpack_from("<4h", d, 0)
    if k2 != k:
        raise ValueError(f"+0x06 ({k2}) != nCameras ({k})")
    rec = Record(index, d, owner, [], [])
    for e in range(n):
        b = HEADER + e * ENTRY
        u = struct.unpack_from("<9I", d, b)
        text = u[8]
        strings, q = [], text
        for _ in range(6):
            z = d.index(b"\0", q)
            strings.append(d[q:z].decode("latin1"))
            q = z + 1
        raw = d[b + NAME_OFF:b + NAME_OFF + NAME_LEN]
        rec.entries.append(Entry(
            e, list(u[0:4]), list(u[4:8]), text, struct.unpack_from("<4h", d, b + 0x24),
            struct.unpack_from("<h", d, b + 0x2C)[0], S.cstr(raw),
            struct.unpack_from("<2h", d, b + 0x38), struct.unpack_from("<2h", d, b + 0x3C), strings))
    for t in range(k):
        o = HEADER + n * ENTRY + t * CAMERA
        rec.cameras.append(S.Camera(struct.unpack_from("<3i", d, o), struct.unpack_from("<3i", d, o + 12),
                                    *struct.unpack_from("<hHHHhhhhhh", d, o + 0x18)))
    return rec


def load_all():
    d, idx = S.load_index(os.path.join(T.IAM, "DIALOG"))
    return {i: parse_record(i, d[o:o + s]) for i, (o, s) in sorted(idx.items())}


def verify_record(rec):
    d, out = rec.data, []
    n, k = len(rec.entries), len(rec.cameras)
    cam_ids = [struct.unpack_from("<h", d, HEADER + n * ENTRY + t * CAMERA + 0x18)[0] for t in range(k)]
    if len(set(cam_ids)) != len(cam_ids):
        out.append("ids de cameras dupliques")
    ids = [e.id for e in rec.entries]
    if len(set(ids)) != len(ids):
        out.append("ids d'entrees dupliques")
    segs = [(0, HEADER), (HEADER, HEADER + n * ENTRY), (HEADER + n * ENTRY, HEADER + n * ENTRY + k * CAMERA)]
    for e in rec.entries:
        for kind, offs in (("condition", e.cond), ("script", e.script)):
            for j, p in enumerate(offs):
                if not p:
                    continue
                q = script_end(d, p) if p < len(d) else None
                if q is None:
                    out.append(f"entree {e.id}: {kind} {j} non decodable")
                else:
                    segs.append((p, q))
        q = e.text
        for _ in range(6):
            q = d.index(b"\0", q) + 1
        segs.append((e.text, q))
        for v in e.next_ids:
            if v != -1 and v not in ids:
                out.append(f"entree {e.id}: suivante {v} inconnue")
        for c in (*e.cams_menu, *e.cams_line):
            if c != -1 and c not in cam_ids:
                out.append(f"entree {e.id}: camera {c} inconnue")
    segs.sort()
    pos = 0
    for a, b in segs:
        if a < pos:
            out.append(f"chevauchement en {a:#x}")
        elif a > pos:
            out.append(f"trou {pos:#x}..{a:#x}")
        pos = max(pos, b)
    if pos != len(d):
        out.append(f"queue non couverte {pos:#x}..{len(d):#x}")
    return out


def cmd_verify(_a):
    recs = load_all()
    bad, n_entries, n_cam, n_cond, n_scr = 0, 0, 0, 0, 0
    for i, r in recs.items():
        try:
            pr = verify_record(r)
        except (ValueError, struct.error) as ex:
            pr = [f"ERROR {ex}"]
        if pr:
            bad += 1
            print(f"KO  record {i}: {pr[:3]}")
        n_entries += len(r.entries)
        n_cam += len(r.cameras)
        n_cond += sum(1 for e in r.entries for p in e.cond if p)
        n_scr += sum(1 for e in r.entries for p in e.script if p)
    print(f"{len(recs)} records, {n_entries} entries, {n_cam} cameras, {n_cond} conditions, "
          f"{n_scr} choice scripts, {bad} anomaly(ies)")
    return 1 if bad else 0


def cmd_show(a):
    r = load_all()[a.index]
    print(f"record {r.index}: owner (tag) {r.owner}, {len(r.entries)} entries, {len(r.cameras)} cameras")
    for e in r.entries:
        print(f"\n entry id={e.id} voice={e.voice or '-'} cameras menu={e.cams_menu} line={e.cams_line}")
        print(f"   \"{e.strings[0]}\"" + (f"  (+ line: \"{e.strings[5]}\")" if e.strings[5] else ""))
        for j in range(4):
            if e.strings[j + 1] or e.cond[j] or e.script[j] or e.next_ids[j] != -1:
                print(f"   [{j}] \"{e.strings[j + 1]}\" -> entry {e.next_ids[j]}"
                      + (f"  cond@{e.cond[j]:#x}" if e.cond[j] else "")
                      + (f"  script@{e.script[j]:#x}" if e.script[j] else ""))
                for kind, p in (("cond", e.cond[j]), ("script", e.script[j])):
                    if p:
                        for ins in D.decode(r.data, p):
                            print(f"        {kind}: {D.format_instr(ins)}")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("verify").set_defaults(fn=cmd_verify)
    p = sub.add_parser("show")
    p.add_argument("index", type=int)
    p.set_defaults(fn=cmd_show)
    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
