#!/usr/bin/env python3
"""Reader for Omikron: The Nomad Soul's `IAM\\SCENE` scenes.

A scene is one `IAM\\SCENE` record (directory of 256 x {offset, size} at offset 0): a 0x44-byte header,
8 fixed-field tables, texts, tag bytecode. All coordinates are **signed integers in meters x 256**
(8-bit fixed point); the engine converts them to inches (`LoadSceneResource` (0x40c120)):
`inches = int(v * 0.15378937 - 1)`. Angles are u16 with 4096 for 360 degrees: `degrees = int(a * 360 / 4096)`.

This module:
- decodes each table into typed objects (`Spawn`, `Placement`, `Zone`, `ObjectDef`, `Perso`, `Camera`,
  `Address`);
- checks that the record is **fully consumed** (tables + texts + scripts, no gaps);
- splits the script block into individual scripts (linear disassembly with the operand sizes of
  `tag_disasm.py`) and checks that every entry point (zones, addresses, entry script) falls on an
  instruction boundary and that each script ends with `End`.

`IAM\\AREA` records have the same 8 tables shifted by 0x20 behind a 0xB4-byte header
(`parse_scene(i, d, shift=0x20, header_size=0xB4)`, `verify_scene(sc, allow_pad=True)`): see `iam_state.py`.

Usage:
    python3 tools/ref/iam_scene.py verify [IAM/SCENE]          # the 71 scenes
    python3 tools/ref/iam_scene.py show N [IAM/SCENE]          # readable dump of scene N
"""
from __future__ import annotations

import argparse
import os
import struct
import sys
from dataclasses import dataclass, field

DEFAULT_GAME_DIR = os.environ.get("OMIKRON_GAME_DIR", "")

HEADER_SIZE = 0x44
# name, pointer offset, count offset (i16), stride
TABLES = (("spawns", 0x08, 0x28, 0x14), ("placements", 0x0C, 0x2A, 0x18), ("zones", 0x10, 0x2C, 0x44),
          ("objects", 0x14, 0x2E, 0x18), ("persos", 0x18, 0x30, 0x114), ("shortkeys", 0x1C, 0x32, 0x10),
          ("cameras", 0x20, 0x34, 0x2C), ("addresses", 0x24, 0x36, 8))

_M256_TO_INCH = 100.0 / 256.0 * 0.3937007874015748          # 0.15378937...


def fx(v):
    """Disk coordinate (m x 256, i32) -> meters."""
    return v / 256.0


def to_engine(v):
    """Disk coordinate -> engine unit (inches), LoadSceneResource formula."""
    return int(v * _M256_TO_INCH - 1.0)


def angle_deg(a):
    """Disk angle (0..4095 = 360 deg) -> degrees."""
    return a * 360.0 / 4096.0


def cstr(b):
    return bytes(b).split(b"\0")[0].decode("latin1")


def u32(d, o):
    return struct.unpack_from("<I", d, o)[0]


def i16(d, o):
    return struct.unpack_from("<h", d, o)[0]


def u16(d, o):
    return struct.unpack_from("<H", d, o)[0]


def i32(d, o):
    return struct.unpack_from("<i", d, o)[0]


# --------------------------------------------------------------------------------------
# Records
# --------------------------------------------------------------------------------------
@dataclass
class Spawn:                 # 0x14: InstantiateScenePersoModels (0x40bb70)
    slot: int                # +0x00 i16: runtime slot (written by the engine; -1 on disk)
    perso_id: int            # +0x02 i16: character id (== Perso.id)
    x: int; y: int; z: int   # +0x04/08/0C: position (m x 256)
    angle: int               # +0x10 u16: heading (0..4095)
    flag_bit: int            # +0x12 i16: scenario bit index; if set -> AttachPersoToAreaScene


@dataclass
class Placement:             # 0x18: LoadSceneObjects (0x409fc0)
    slot: int                # +0x00 i16: runtime slot (-1 on disk)
    object_id: int           # +0x02 i16: object id (== ObjectDef.id); FindSceneRecordByTag key
    x: int; y: int; z: int   # +0x04/08/0C
    rx: int; ry: int; rz: int  # +0x10/12/14 u16: angles (0..4095)
    flags_index: int         # +0x16 i16: 2-bit flag index (bit0 load, bit1 attach to parent)


@dataclass
class Zone:                  # 0x44: AddSceneZonesToCollision (0x40d0b0), FindSceneZoneByTag (0x406760)
    scripts: tuple           # +0x00/04/08: script offsets (modes 1, 2, 3); 0 = none
    corners: tuple           # +0x0C..: 4 x (x, y, z) -> zone quadrilateral
    angle_a: int             # +0x3C u16: center of the activation sector (0..4095 -> 360 deg)
    angle_b: int             # +0x3E u16: total sector width (0 = any direction)
    tag: int                 # +0x40 i16: tag id (== scenario flag index)
    reserved: int            # +0x42 i16 (always -1)


@dataclass
class ObjectDef:             # 0x18 = ObjectEntryHeader
    id: int; type: int; flags: int; stat_id: int; effect: int; value: int; quantity: int
    name: str                # +0x0E char[10]


@dataclass
class Perso:                 # 0x114: GetCharacterStat (0x40b360)
    raw: bytes
    text_a_off: int          # +0x00: file offset of the text (stat 0xF)
    text_b_off: int          # +0x04: file offset of the text (stat 0xE)
    name: str                # +0x08 (stat 6)
    occupation: str          # +0x28 (stat 0xB)
    banks: tuple             # +0x48/+0x51/+0x5A: .CTL banks (exploration, shooting, fight); BuildPersoControlFilename
    sex: str                 # +0x6C (stat 0)
    eyes: str                # +0x74 (stat 0xC)
    code: str                # +0x7C (stat 0xD)
    height: str              # +0x80 (stat 9)
    weight: str              # +0x88 (stat 0xA)
    model: str               # +0x90: model MESHES\PERSOS\<model>.3DO
    id: int                  # +0x110 i16
    slot: int                # +0x10E i16 (runtime; -1 on disk)
    text_a: str = ""
    text_b: str = ""

    def stat(self, off, size=2, signed=True):
        fmt = {2: "h", 4: "i"}[size] if signed else {2: "H", 4: "I"}[size]
        return struct.unpack_from("<" + fmt, self.raw, off)[0]


@dataclass
class Camera:                # 0x2C: FindEntityInSceneSlot (0x40b220), SetTagCameraEntity (0x404940)
    pos: tuple               # +0x00: position (m x 256)
    target: tuple            # +0x0C: target (m x 256); (0,0,0) = no target
    tag: int                 # +0x18 i16: tag id
    mode: int                # +0x1A u16: CameraMode (12 CustomState, 13 PlacedSceneCamera, ...)
    roll: int                # +0x1C u16: angle (0..4095)
    fov: int                 # +0x1E u16: field of view (853 = 75 deg)
    w20: int; w22: int; w24: int; w26: int; w28: int; w2a: int   # i16, meaning unknown


@dataclass
class Address:               # 8: script addresses (GotoTagSceneAddress... opcodes)
    script: int              # +0x00: file offset of the script (0 = none)
    group: int               # +0x04


@dataclass
class Scene:
    index: int
    data: bytes
    entry_script: int        # +0x04: offset of the scene entry script (0 = none)
    header_size: int = HEADER_SIZE   # 0x44 for a scene; 0xB4 for an IAM\AREA record
    spawns: list = field(default_factory=list)
    placements: list = field(default_factory=list)
    zones: list = field(default_factory=list)
    objects: list = field(default_factory=list)
    persos: list = field(default_factory=list)
    shortkeys: list = field(default_factory=list)
    cameras: list = field(default_factory=list)
    addresses: list = field(default_factory=list)
    ptrs: dict = field(default_factory=dict)
    counts: dict = field(default_factory=dict)


# --------------------------------------------------------------------------------------
# Reading
# --------------------------------------------------------------------------------------
def load_index(path):
    """Directory of 0x800-byte pages (256 x {offset, size}); the page count follows from the
    first data offset (IAM\\SCENE: 1 page, IAM\\AREA: 2 pages)."""
    d = open(path, "rb").read()
    n = 256
    while True:
        ent = [struct.unpack_from("<II", d, i * 8) for i in range(n)]
        first = min((o for o, s in ent if s), default=n * 8)
        if first <= n * 8:
            break
        n += 256
    return d, {i: (o, s) for i, (o, s) in enumerate(ent) if s}


def perso_from_record(r):
    """Decodes a 0x114-byte character record (`persos` table of a scene or an area, and the copy of
    the active character in the state buffer `ctx+0x3C`). Texts are not resolved."""
    pa, pb = struct.unpack_from("<II", r, 0)
    return Perso(r, pa, pb, cstr(r[0x08:0x28]), cstr(r[0x28:0x48]),
                 (cstr(r[0x48:0x51]), cstr(r[0x51:0x5A]), cstr(r[0x5A:0x63])),
                 cstr(r[0x6C:0x74]), cstr(r[0x74:0x7C]), cstr(r[0x7C:0x80]), cstr(r[0x80:0x88]),
                 cstr(r[0x88:0x90]), cstr(r[0x90:0x98]), i16(r, 0x110), i16(r, 0x10E))


def parse_scene(index, d, shift=0, header_size=HEADER_SIZE):
    """`shift` = 0 for an IAM\\SCENE record, 0x20 for IAM\\AREA: same 8 tables, with the header
    shifted by 0x20 (pointers +0x28..+0x44, counts +0x48..+0x56); +0x04 stays the entry script."""
    sc = Scene(index=index, data=d, entry_script=u32(d, 4), header_size=header_size)
    for name, po, co, st in TABLES:
        p, n = u32(d, po + shift), i16(d, co + shift)
        sc.ptrs[name], sc.counts[name] = p, max(n, 0)
    D = d
    for k in range(sc.counts["spawns"]):
        o = sc.ptrs["spawns"] + k * 0x14
        sc.spawns.append(Spawn(i16(D, o), i16(D, o + 2), i32(D, o + 4), i32(D, o + 8), i32(D, o + 12),
                               u16(D, o + 0x10), i16(D, o + 0x12)))
    for k in range(sc.counts["placements"]):
        o = sc.ptrs["placements"] + k * 0x18
        sc.placements.append(Placement(i16(D, o), i16(D, o + 2), i32(D, o + 4), i32(D, o + 8), i32(D, o + 12),
                                       u16(D, o + 0x10), u16(D, o + 0x12), u16(D, o + 0x14), i16(D, o + 0x16)))
    for k in range(sc.counts["zones"]):
        o = sc.ptrs["zones"] + k * 0x44
        corners = tuple((i32(D, o + 0x0C + 12 * c), i32(D, o + 0x10 + 12 * c), i32(D, o + 0x14 + 12 * c))
                        for c in range(4))
        sc.zones.append(Zone((u32(D, o), u32(D, o + 4), u32(D, o + 8)), corners,
                             u16(D, o + 0x3C), u16(D, o + 0x3E), i16(D, o + 0x40), i16(D, o + 0x42)))
    for k in range(sc.counts["objects"]):
        o = sc.ptrs["objects"] + k * 0x18
        sc.objects.append(ObjectDef(u16(D, o), u16(D, o + 2), u16(D, o + 4), u16(D, o + 6), u16(D, o + 8),
                                    u16(D, o + 10), u16(D, o + 12), cstr(D[o + 0x0E:o + 0x18])))
    for k in range(sc.counts["persos"]):
        o = sc.ptrs["persos"] + k * 0x114
        p = perso_from_record(bytes(D[o:o + 0x114]))
        p.text_a = cstr(D[p.text_a_off:p.text_a_off + 1024]) if p.text_a_off else ""
        p.text_b = cstr(D[p.text_b_off:p.text_b_off + 1024]) if p.text_b_off else ""
        sc.persos.append(p)
    for k in range(sc.counts["cameras"]):
        o = sc.ptrs["cameras"] + k * 0x2C
        sc.cameras.append(Camera(struct.unpack_from("<3i", D, o), struct.unpack_from("<3i", D, o + 12),
                                 i16(D, o + 0x18), u16(D, o + 0x1A), u16(D, o + 0x1C), u16(D, o + 0x1E),
                                 i16(D, o + 0x20), i16(D, o + 0x22), i16(D, o + 0x24), i16(D, o + 0x26),
                                 i16(D, o + 0x28), i16(D, o + 0x2A)))
    for k in range(sc.counts["addresses"]):
        o = sc.ptrs["addresses"] + k * 8
        sc.addresses.append(Address(u32(D, o), u32(D, o + 4)))
    return sc


# --------------------------------------------------------------------------------------
# Layout check
# --------------------------------------------------------------------------------------
def _tag_ops():
    here = os.path.dirname(os.path.abspath(__file__))
    sys.path.insert(0, here)
    import tag_disasm
    return tag_disasm.OPERAND_SIZE


PAD_BYTES = (0x00, 0xFF)
MAX_PAD = 7


# Section order of a record (SCENE and AREA), the same in all 330 records:
# texts < shortkeys < addresses < scripts < cameras.
SECTION_ORDER = ["en-tete", "spawns", "placements", "zones", "objects", "persos", "textes",
                 "shortkeys", "addresses", "scripts", "cameras"]


def layout(sc):
    """Expected split of the record: (segments, scripts start, script region end).
    Order: header, spawns, placements, zones, objects, persos, [texts], [addresses],
    [padding], scripts, [padding], cameras."""
    d = sc.data
    size = len(d)
    segs = [(0, sc.header_size, "en-tete")]
    for name, _po, _co, st in TABLES:
        n = sc.counts[name]
        if n:
            segs.append((sc.ptrs[name], sc.ptrs[name] + n * st, name))
    texts = []
    for p in sc.persos:
        for off in (p.text_a_off, p.text_b_off):
            if off:
                texts.append((off, d.index(b"\0", off) + 1))
    if texts:
        segs.append((min(a for a, b in texts), max(b for a, b in texts), "textes"))
    segs.sort()
    cam = sc.ptrs["cameras"] if sc.counts["cameras"] else size
    last = max((b for a, b, n in segs if n != "cameras"), default=sc.header_size)
    start = sc.entry_script if sc.entry_script else None
    if start is None:
        start = last                       # no entry script: the scripts follow the padding
        while start < cam and d[start] in PAD_BYTES and start - last < MAX_PAD and \
                not any(z.scripts[k] == start for z in sc.zones for k in range(3)) and \
                not any(a.script == start for a in sc.addresses):
            start += 1
    if start > last:
        segs.append((last, start, "bourrage"))
    return segs, start, cam


def decode_scripts(d, start, end, ops, known=()):
    """Linear disassembly of the script block. Returns (boundaries, used end, error).
    `known` = known entry points: an `End` followed by 0..3 bytes is padding only if no known entry
    point falls after it (otherwise a very short last script would be cut wrong)."""
    pc = start
    starts = []
    while pc < end:
        starts.append(pc)
        op = d[pc]
        if op not in ops:
            return starts, pc, f"opcode inconnu {op:#x} en {pc:#x}"
        if op == 0x03 and end - (pc + 1) <= 3 and not any(pc < k < end for k in known):
            # last End: 0 to 3 bytes of padding (any content)
            return starts, pc + 1, None
        pc += 1 + ops[op]
    return starts, pc, None


def verify_scene(sc, allow_pad=False):
    """Returns the list of anomalies (empty = record exactly consumed).
    `allow_pad`: accepts 1 to 3 bytes of padding (any content: leftovers of the build tool's buffer)
    aligning a table start on 4 (IAM\\AREA records, "shortkey" table)."""
    d = sc.data
    out = []
    ops = _tag_ops()
    segs, start, cam = layout(sc)
    segs = segs + [(start, cam, "scripts")]
    segs.sort(key=lambda s: (s[0], s[2] == "scripts"))
    # order found in all 330 records (71 scenes + 259 areas)
    rank = {n: k for k, n in enumerate(SECTION_ORDER)}
    names = [n for a, b, n in segs if b > a and n in rank]
    if [rank[n] for n in names] != sorted(rank[n] for n in names):
        out.append("ordre des sections inattendu : " + ", ".join(names))
    pos = 0
    for a, b, name in segs:
        if b <= a:
            continue
        if a != pos and not (allow_pad and 0 < a - pos <= 3 and a % 4 == 0):
            out.append(f"{'trou' if a > pos else 'chevauchement'} {pos:#x}..{a:#x} avant {name}")
        pos = max(pos, b)
    if pos != len(d):
        out.append(f"queue non couverte {pos:#x} != {len(d):#x}")
    if sc.counts["cameras"] and cam % 4:
        out.append(f"table de cameras non alignee ({cam:#x})")
    if cam > start:
        known = [v for z in sc.zones for v in z.scripts if v] + [a.script for a in sc.addresses if a.script]
        starts, endpc, err = decode_scripts(d, start, cam, ops, known)
        if err:
            out.append(err)
        else:
            if d[starts[-1]] != 0x03:
                out.append("le bloc ne finit pas sur End (0x03)")
            bset = set(starts)
            for z in sc.zones:
                for k, v in enumerate(z.scripts):
                    if v and v not in bset:
                        out.append(f"zone tag {z.tag}: script mode {k + 1} en {v:#x} hors frontiere d'instruction")
            for a in sc.addresses:
                if a.script and a.script not in bset:
                    out.append(f"adresse {a.script:#x} hors frontiere d'instruction")
            if sc.entry_script and sc.entry_script not in bset:
                out.append("script d'entree hors frontiere d'instruction")
    return out


# --------------------------------------------------------------------------------------
# CLI
# --------------------------------------------------------------------------------------
def _scene_file(path):
    return path or os.path.join(DEFAULT_GAME_DIR, "IAM", "SCENE")


def cmd_verify(args):
    d, idx = load_index(_scene_file(args.file))
    bad = 0
    tot = {n: 0 for n, *_ in TABLES}
    for i, (o, s) in sorted(idx.items()):
        sc = parse_scene(i, d[o:o + s])
        for n in tot:
            tot[n] += sc.counts[n]
        pr = verify_scene(sc)
        if pr:
            bad += 1
            print(f"KO scene {i:3d} ({s:#x} B)")
            for p in pr[:6]:
                print("     -", p)
    print(f"{len(idx)} scenes, {bad} anomaly(ies); records: " +
          ", ".join(f"{n}={v}" for n, v in tot.items()))
    return 1 if bad else 0


def cmd_show(args):
    d, idx = load_index(_scene_file(args.file))
    o, s = idx[args.n]
    sc = parse_scene(args.n, d[o:o + s])
    print(f"scene {sc.index}: {s:#x} bytes, entry script {sc.entry_script:#x}")
    for name, *_ in TABLES:
        print(f"  {name}: {sc.counts[name]} @ {sc.ptrs[name]:#x}")
    for sp in sc.spawns:
        print(f"  spawn perso {sp.perso_id} ({fx(sp.x):.1f},{fx(sp.y):.1f},{fx(sp.z):.1f}) m "
              f"angle {angle_deg(sp.angle):.0f} deg bit={sp.flag_bit}")
    for pl in sc.placements:
        print(f"  placement object {pl.object_id} ({fx(pl.x):.1f},{fx(pl.y):.1f},{fx(pl.z):.1f}) m "
              f"rot=({angle_deg(pl.rx):.0f},{angle_deg(pl.ry):.0f},{angle_deg(pl.rz):.0f}) flags#{pl.flags_index}")
    for z in sc.zones:
        c = ", ".join(f"({fx(x):.1f},{fx(y):.1f},{fx(zz):.1f})" for x, y, zz in z.corners)
        print(f"  zone tag {z.tag} scripts={[hex(v) for v in z.scripts]} corners={c}")
    for ob in sc.objects:
        print(f"  object {ob.id} type={ob.type} {ob.name!r} value={ob.value}")
    for p in sc.persos:
        print(f"  perso {p.id} {p.name!r} {p.occupation!r} model={p.model} banks={p.banks}")
    for c in sc.cameras:
        print(f"  camera tag {c.tag} mode {c.mode} pos=({fx(c.pos[0]):.1f},{fx(c.pos[1]):.1f},{fx(c.pos[2]):.1f}) "
              f"fov={angle_deg(c.fov):.0f} deg")
    for a in sc.addresses:
        print(f"  address script {a.script:#x} group {a.group}")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("verify"); p.add_argument("file", nargs="?"); p.set_defaults(fn=cmd_verify)
    p = sub.add_parser("show"); p.add_argument("n", type=int); p.add_argument("file", nargs="?"); p.set_defaults(fn=cmd_show)
    args = ap.parse_args(argv)
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
