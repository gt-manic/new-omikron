#!/usr/bin/env python3
"""Reader for Omikron: The Nomad Soul's `IAM\\GLOBAL`, `IAM\\START` (0x2000-byte scenario state buffer,
also stored in the `IAM\\GAMES` saves) and `IAM\\AREA` headers.

- `IAM\\GLOBAL` (6,760 B): 4 tables (event scripts, object combination pairs, 39 "address"
  destinations, 4 cameras) + engine object/variable ids; tiled without gaps.
- `IAM\\START` (0x1636 B) and saved state (`IAM\\GAMES` slot, 0x2000 B): 6 bit fields/arrays indexed
  by the ids of the `SCENE`/`AREA` records (variables, area -> scene link, 2-bit placements,
  character attach bits, address bits, zone bits) + active character + 3 object lists. Each
  section size **equals the total record count** of the matching `SCENE` + `AREA` tables
  (checked by `verify`).
- `IAM\\AREA` (259 records): the same 8 tables as a scene (shifted by 0x20) behind a 0xB4-byte
  header (file names, music, render parameters).

Usage:
    python3 tools/ref/iam_state.py verify                 # GLOBAL, START, AREA, saves + cross checks
    python3 tools/ref/iam_state.py show global            # readable dump of GLOBAL
    python3 tools/ref/iam_state.py show start             # initial state (names from the debug *.TAG files)
    python3 tools/ref/iam_state.py show area N            # header of area N
    python3 tools/ref/iam_state.py save [SLOT]            # state of an IAM/GAMES slot and differences with START
"""
from __future__ import annotations

import argparse
import os
import re
import struct
import sys
from dataclasses import dataclass, field

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import iam_scene as S                                            # noqa: E402

GAME = S.DEFAULT_GAME_DIR
IAM = os.path.join(GAME, "IAM")

MAGIC = (0x67, 0x013109DC)          # +0x00 / +0x04 of GLOBAL, START and saves (meaning unknown)
u16, i16, u32, i32 = S.u16, S.i16, S.u32, S.i32


def align4(n):
    return (n + 3) & ~3


def tags(name):
    """`IAM\\<NAME>.TAG`: debug INI (key = id, value = the studio's label)."""
    out = {}
    path = os.path.join(IAM, name + ".TAG")
    if os.path.exists(path):
        for line in open(path, "rb").read().decode("latin1").splitlines():
            m = re.match(r"(\d+)=(.*)", line)
            if m:
                out[int(m.group(1))] = m.group(2)
    return out


# ======================================================================================
# IAM\GLOBAL
# ======================================================================================
GLOBAL_HEADER = 0x50
WEAPON_SLOT_FIRST, WEAPON_SLOT_LAST = 5, 14          # LocateTagObjectSlotById: indices 5..14 of +0x20


@dataclass
class Destination:               # 0x24: SwitchSceneArea (0x40e630), GetVisibleObjectName (0x40e540)
    address_id: int              # +0x00 i16: bit index in ctx+0x18 == shortkey.+0x0E of an area
    area_id: int                 # +0x02 i16: AREA record id (compared with g_dwSceneSlotRecordId)
    name: str                    # +0x04 char[0x20]: displayed label (English)


@dataclass
class GlobalData:
    data: bytes
    magic: tuple
    ptrs: dict
    counts: dict
    scripts: list = field(default_factory=list)       # (script offset, event type)
    pairs: list = field(default_factory=list)         # (idA, idB, result id, state)
    destinations: list = field(default_factory=list)
    cameras: list = field(default_factory=list)
    object_ids: list = field(default_factory=list)    # i16[16] at +0x20 (index 0..4 ammo, 5..14 weapons)
    special_object: int = -1                          # +0x40
    message_objects: tuple = ()                       # +0x42: 3 message objects (DisplayTextMessage)
    advice_variable: int = -1                         # +0x48: variable read by AddZoneAndGetVariable


def parse_global(d):
    ptrs = {n: u32(d, o) for n, o in (("scripts", 0x08), ("pairs", 0x0C), ("destinations", 0x10), ("cameras", 0x14))}
    counts = {n: i16(d, o) for n, o in (("scripts", 0x18), ("pairs", 0x1A), ("destinations", 0x1C), ("cameras", 0x1E))}
    g = GlobalData(d, (u32(d, 0), u32(d, 4)), ptrs, counts)
    for k in range(counts["scripts"]):
        o = ptrs["scripts"] + 8 * k
        g.scripts.append((u32(d, o), i16(d, o + 4)))
    for k in range(counts["pairs"]):
        o = ptrs["pairs"] + 8 * k
        g.pairs.append(struct.unpack_from("<4h", d, o))
    for k in range(counts["destinations"]):
        o = ptrs["destinations"] + 0x24 * k
        g.destinations.append(Destination(i16(d, o), i16(d, o + 2), S.cstr(d[o + 4:o + 0x24])))
    for k in range(counts["cameras"]):
        o = ptrs["cameras"] + 0x2C * k
        g.cameras.append(S.Camera(struct.unpack_from("<3i", d, o), struct.unpack_from("<3i", d, o + 12),
                                  i16(d, o + 0x18), u16(d, o + 0x1A), u16(d, o + 0x1C), u16(d, o + 0x1E),
                                  i16(d, o + 0x20), i16(d, o + 0x22), i16(d, o + 0x24), i16(d, o + 0x26),
                                  i16(d, o + 0x28), i16(d, o + 0x2A)))
    g.object_ids = list(struct.unpack_from("<16h", d, 0x20))
    g.special_object = i16(d, 0x40)
    g.message_objects = struct.unpack_from("<3h", d, 0x42)
    g.advice_variable = i16(d, 0x48)
    return g


def verify_global(g):
    d = g.data
    out = []
    if g.magic != MAGIC:
        out.append(f"signature {g.magic[0]:#x}/{g.magic[1]:#x} != {MAGIC[0]:#x}/{MAGIC[1]:#x}")
    if any(d[0x4A:0x50]):
        out.append("octets reserves +0x4A..+0x4F non nuls")
    segs = [(0, GLOBAL_HEADER, "en-tete"),
            (g.ptrs["scripts"], g.ptrs["scripts"] + 8 * g.counts["scripts"], "table des scripts"),
            (g.ptrs["pairs"], g.ptrs["pairs"] + 8 * g.counts["pairs"], "paires"),
            (g.ptrs["destinations"], g.ptrs["destinations"] + 0x24 * g.counts["destinations"], "destinations"),
            (g.ptrs["cameras"], g.ptrs["cameras"] + 0x2C * g.counts["cameras"], "cameras")]
    sc_start = segs[1][1]
    segs.append((sc_start, g.ptrs["pairs"], "scripts"))
    pos = 0
    for a, b, name in sorted(segs):
        if a != pos:
            out.append(f"{'trou' if a > pos else 'chevauchement'} {pos:#x}..{a:#x} avant {name}")
        pos = max(pos, b)
    if pos != len(d):
        out.append(f"queue non couverte {pos:#x} != {len(d):#x}")
    ops = S._tag_ops()
    known = [o for o, _ in g.scripts if o]
    starts, endpc, err = S.decode_scripts(d, sc_start, g.ptrs["pairs"], ops, known)
    if err:
        out.append(err)
    else:
        if d[starts[-1]] != 0x03 or not 0 <= g.ptrs["pairs"] - endpc <= 3 or g.ptrs["pairs"] % 4:
            out.append("le bloc de scripts ne finit pas sur un End (0x03) suivi de 0..3 octets d'alignement")
        bset = set(starts)
        for o, t in g.scripts:
            if o and o not in bset:
                out.append(f"script de type {t:#x} en {o:#x} hors frontiere d'instruction")
    if len({t for _, t in g.scripts}) != len(g.scripts):
        out.append("types d'evenement dupliques dans la table des scripts")
    return out


# ======================================================================================
# Scenario state buffer (IAM\START, saves)
# ======================================================================================
STATE_SIZE = 0x2000
START_SIZE = 0x1636
PERSO_OFF, TEXT_A_OFF, TEXT_B_OFF = 0x3C, 0x150, 0x250
LIST_OFFS = (("liste 0 (inventaire)", 0x350, 0x12), ("liste 1 (reserve)", 0x374, 0x100), ("liste 2", 0x574, 9))
AREA_ID_OFF, LINKED_OFF = 0x586, 0x588
# name, pointer offset (u32), count offset (u16), bits per element
SECTIONS = (("vars", 0x08, 0x20, 32), ("area_scene", 0x0C, 0x22, 16), ("placements", 0x10, 0x24, 2),
            ("spawns", 0x14, 0x26, 1), ("addresses", 0x18, 0x28, 1), ("zones", 0x1C, 0x2A, 1))
FIRST_SECTION = 0x58C


@dataclass
class State:
    data: bytes
    magic: tuple
    ptrs: dict
    counts: dict
    pos: tuple                   # +0x2C/+0x30/+0x34: x, y, z (quantized units), +0x38: 12-bit angle
    angle: int
    area_id: int                 # +0x586: id of the current AREA record
    linked_scene: int            # +0x588: id of the linked scene (-1 = none)
    lists: list = field(default_factory=list)          # (name, [non-empty object ids])
    perso: object = None

    def section_size(self, name):
        for n, _p, _c, bits in SECTIONS:
            if n == name:
                return (self.counts[n] * bits + 7) // 8

    def var(self, i):
        return i32(self.data, self.ptrs["vars"] + 4 * i)

    def area_scene(self, i):
        return i16(self.data, self.ptrs["area_scene"] + 2 * i)

    def two_bit(self, i):
        return (self.data[self.ptrs["placements"] + (i >> 2)] >> ((i & 3) * 2)) & 3

    def bit(self, section, i):
        return (self.data[self.ptrs[section] + (i >> 3)] >> (i & 7)) & 1


def parse_state(d):
    ptrs = {n: u32(d, po) for n, po, _co, _b in SECTIONS}
    counts = {n: u16(d, co) for n, _po, co, _b in SECTIONS}
    st = State(d, (u32(d, 0), u32(d, 4)), ptrs, counts, struct.unpack_from("<3i", d, 0x2C), i32(d, 0x38),
               i16(d, AREA_ID_OFF), i16(d, LINKED_OFF))
    for name, off, n in LIST_OFFS:
        st.lists.append((name, [v for v in struct.unpack_from(f"<{n}h", d, off) if v != -1]))
    st.perso = S.perso_from_record(bytes(d[PERSO_OFF:PERSO_OFF + 0x114]))
    return st


def verify_state(st, size, start=False):
    """`start=True`: IAM\\START template (exact size, character/text areas blank 0xFF)."""
    d = st.data
    out = []
    if st.magic != MAGIC:
        out.append(f"signature {st.magic[0]:#x}/{st.magic[1]:#x}")
    pos = FIRST_SECTION
    for n, _po, _co, bits in SECTIONS:
        if st.ptrs[n] != pos:
            out.append(f"section {n} en {st.ptrs[n]:#x}, attendu {pos:#x}")
        pos = st.ptrs[n] + align4(st.section_size(n))
    end = st.ptrs["zones"] + st.section_size("zones")           # last section: not aligned
    if start:
        if len(d) != START_SIZE or end != START_SIZE:
            out.append(f"taille {len(d):#x} / fin de section {end:#x} != {START_SIZE:#x}")
        if any(b != 0xFF for b in d[0x2C:0x350]):
            out.append("zone personnage/textes [0x2C, 0x350) non vierge (0xFF)")
        if d[0x58A:0x58C] != b"\xff\xff":
            out.append("+0x58A n'est pas 0xFFFF")
    else:
        if end > len(d):
            out.append(f"sections au-dela du tampon ({end:#x} > {len(d):#x})")
    if st.counts["area_scene"] != 259 or st.counts["placements"] != 670:
        out.append("comptes inattendus " + str(st.counts))
    if not 0 <= st.area_id < st.counts["area_scene"]:
        out.append(f"aire courante {st.area_id} hors table")
    return out


def load_start():
    return open(os.path.join(IAM, "START"), "rb").read()


def save_slot(slot, path=None):
    """Scenario state (0x2000 B) of an `IAM\\GAMES` slot (base 0xDA8 + slot * 0x8028, +0x28)."""
    g = open(path or os.path.join(IAM, "GAMES"), "rb").read()
    base = 0xDA8 + slot * 0x8028
    name = S.cstr(g[base:base + 0x20])
    return name, g[base + 0x28:base + 0x28 + STATE_SIZE], (u32(g, base + 0x20), u32(g, base + 0x24))


def used_slots(path=None):
    g = open(path or os.path.join(IAM, "GAMES"), "rb").read()
    return [s for s in range((len(g) - 0xDA8) // 0x8028)
            if any(g[0xDA8 + s * 0x8028:0xDA8 + s * 0x8028 + 0x20])]


# ======================================================================================
# IAM\AREA: 0xB4-byte header
# ======================================================================================
AREA_HEADER = 0xB4
AREA_SHIFT = 0x20
# field name, offset, loader (LoadSceneSlotAsync (0x40c7e0)), directory (inferred from existing files)
AREA_NAMES = (("decor", 0x58, "LoadDecorMesh", "MESHES/DECORS", ".3DO"),
              ("effects", 0x61, "LoadSceneEffects", "SCPTDATA", ".SCX"),
              ("map2d", 0x6A, "LoadMap2D", "MAP2D", ".MPT"),
              ("paths", 0x73, "LoadScenePaths", "TRAJECTOIRES", ".OPT"),
              ("animbank", 0x7C, "LoadAnimationBank", "ANIMS", ".ANI"),
              ("sky", 0x85, "LoadSkyMesh", "MESHES/MISC", ".3DO"))


@dataclass
class AreaHeader:
    index: int
    entry_script: int            # +0x04
    objects: list                # +0x08: i16[16], object list (list context 3), -1 = empty
    names: dict                  # 6 names of 9 bytes (see AREA_NAMES)
    music: int                   # +0x8E: music track (0 = none)
    params: tuple                # +0x90: 4 dwords copied into the scene entry (+0x70/+0x74/+0x78/+0x7C)
    clip: int                    # +0xA0: clip distance (m), clamped to g_nDefaultClipDistance
    psh_bank: int                # +0xA4: GetScenePshBankId
    fsh_bank: int                # +0xA8: GetSceneFshBankId
    slide_bank: int              # +0xAC i16: GetSceneSlideBankId
    motor_bank: int              # +0xAE i16: GetSceneMotorBankId
    render_mode: int             # +0xB0 u16: 1/2/3 -> render flag 0x10000/0x20000/0x40000
    render_byte: int             # +0xB2 u16: byte stored at scene entry +0x6D
    scene: S.Scene = None


def parse_area(index, d):
    names = {n: S.cstr(d[o:o + 9]) for n, o, *_ in AREA_NAMES}
    return AreaHeader(index, u32(d, 4), list(struct.unpack_from("<16h", d, 8)), names, i16(d, 0x8E),
                      struct.unpack_from("<4I", d, 0x90), u32(d, 0xA0), u32(d, 0xA4), u32(d, 0xA8),
                      i16(d, 0xAC), i16(d, 0xAE), u16(d, 0xB0), u16(d, 0xB2),
                      S.parse_scene(index, d, AREA_SHIFT, AREA_HEADER))


def load_areas():
    d, idx = S.load_index(os.path.join(IAM, "AREA"))
    return {i: parse_area(i, d[o:o + s]) for i, (o, s) in sorted(idx.items())}


def verify_area(a):
    d = a.scene.data
    out = S.verify_scene(a.scene, allow_pad=True)
    if u32(d, 0):
        out.append("+0x00 non nul")
    for n, o, *_ in AREA_NAMES:
        raw = d[o:o + 9]
        if b"\0" not in raw:
            out.append(f"nom {n} non termine")
        elif any(raw[raw.index(b"\0"):]):
            out.append(f"nom {n} suivi d'octets non nuls")
    if not all(v == -1 or 0 <= v < 0x400 for v in a.objects):
        out.append("liste d'objets hors bornes")
    return out


def load_scenes():
    d, idx = S.load_index(os.path.join(IAM, "SCENE"))
    return {i: S.parse_scene(i, d[o:o + s]) for i, (o, s) in sorted(idx.items())}


def shortkeys(sc):
    """"shortkey" table (0x10): 3 x i32 position, u16 angle (+0x0C), i16 address id (+0x0E)."""
    out = []
    for k in range(sc.counts["shortkeys"]):
        o = sc.ptrs["shortkeys"] + k * 0x10
        x, y, z, ang, ident = struct.unpack_from("<iiiHh", sc.data, o)
        out.append((x, y, z, ang, ident))
    return out


# ======================================================================================
# Cross checks
# ======================================================================================
def cross_checks(g, st, areas, scenes):
    out, info = [], []
    both = list(scenes.values()) + [a.scene for a in areas.values()]

    def bijection(label, values, total, mask=None):
        v = [(x & mask) if mask else x for x in values]
        if sorted(v) != list(range(total)):
            out.append(f"{label}: {len(v)} valeurs, pas une permutation de 0..{total - 1}")
        else:
            info.append(f"{label}: permutation exacte de 0..{total - 1}")

    bijection("spawn.nFlagBit (SCENE+AREA) <-> bits d'attache", [s.flag_bit for sc in both for s in sc.spawns],
              st.counts["spawns"])
    bijection("placement.nFlagsIndex (SCENE+AREA) <-> champs a 2 bits", [p.flags_index for sc in both for p in sc.placements],
              st.counts["placements"])
    bijection("zone.nTag & 0x7FFF (SCENE+AREA) <-> bits de zones", [z.tag & 0xFFFF for sc in both for z in sc.zones],
              st.counts["zones"], 0x7FFF)
    sk = {}
    for a in areas.values():
        for x, y, z, ang, ident in shortkeys(a.scene):
            sk[ident] = a.index
    bijection("shortkey.+0x0E (AREA) <-> bits d'adresses", list(sk), st.counts["addresses"])
    if len(areas) != st.counts["area_scene"] or sorted(areas) != list(range(len(areas))):
        out.append("ids d'aires non contigus / compte != table de liaison")
    else:
        info.append(f"{len(areas)} aires = taille de la table de liaison aire -> scene")
    for dst in g.destinations:
        if sk.get(dst.address_id) != dst.area_id:
            out.append(f"destination {dst.address_id} ({dst.name!r}) : aire {dst.area_id}, shortkey dans l'aire {sk.get(dst.address_id)}")
    info.append(f"{len(g.destinations)} destinations GLOBAL <-> shortkeys de la bonne aire")
    if not 0 <= g.advice_variable < st.counts["vars"]:
        out.append("variable de conseil hors table")
    if st.area_id not in areas:
        out.append("aire de depart inconnue")
    return out, info


# ======================================================================================
# CLI
# ======================================================================================
def _objname(names, i):
    return f"{i} ({names.get(i, '?')})"


def cmd_verify(args):
    bad = 0
    g = parse_global(open(os.path.join(IAM, "GLOBAL"), "rb").read())
    pr = verify_global(g)
    print(f"GLOBAL : {len(g.data)} B, {g.counts['scripts']} scripts, {g.counts['pairs']} pairs, "
          f"{g.counts['destinations']} destinations, {g.counts['cameras']} cameras -> {'OK' if not pr else 'KO'}")
    for p in pr:
        print("   -", p)
    bad += bool(pr)
    start = load_start()
    st = parse_state(start)
    pr = verify_state(st, START_SIZE, start=True)
    print(f"START  : {len(start):#x} B, counts {st.counts} -> {'OK' if not pr else 'KO'}")
    for p in pr:
        print("   -", p)
    bad += bool(pr)
    slots = used_slots()
    for s in slots:
        name, data, _clock = save_slot(s)
        ss = parse_state(data)
        pr = verify_state(ss, STATE_SIZE)
        if ss.ptrs != st.ptrs or ss.counts != st.counts:
            pr.append("pointers/counts differ from START")
        print(f"SAVE   : slot {s} {name!r} area {ss.area_id} -> {'OK' if not pr else 'KO'}")
        for p in pr:
            print("   -", p)
        bad += bool(pr)
    areas = load_areas()
    nbad = 0
    for i, a in areas.items():
        pr = verify_area(a)
        if pr:
            nbad += 1
            print(f"KO area {i:3d}")
            for p in pr[:5]:
                print("     -", p)
    print(f"AREA   : {len(areas)} records, {nbad} anomaly(ies)")
    bad += nbad
    scenes = load_scenes()
    pr, info = cross_checks(g, st, areas, scenes)
    for line in info:
        print("  ok :", line)
    for p in pr:
        print("  KO :", p)
    bad += len(pr)
    missing = 0
    for a in areas.values():
        for n, _o, _loader, sub, ext in AREA_NAMES:
            nm = a.names[n]
            if nm and not os.path.exists(os.path.join(GAME, sub, nm + ext)):
                missing += 1
    print(f"  info : {missing} area file references without a matching file (informational)")
    return 1 if bad else 0


def cmd_show_global(_args):
    g = parse_global(open(os.path.join(IAM, "GLOBAL"), "rb").read())
    on, at, var = tags("OBJECTS"), tags("ADDRESSES"), tags("VARIABLES")
    print(f"signature {g.magic[0]:#x}/{g.magic[1]:#x}, {len(g.data)} bytes")
    print("event scripts (type -> offset):", ", ".join(f"{t:#x}->{o:#x}" for o, t in g.scripts))
    print("weapon/ammo objects (+0x20):")
    for i, v in enumerate(g.object_ids):
        role = "ammo" if i < 5 else "weapon" if i <= WEAPON_SLOT_LAST else "-"
        print(f"  [{i:2d}] {role:9s} {_objname(on, v) if v != -1 else '-'}")
    print("special object (+0x40):", _objname(on, g.special_object))
    print("message objects (+0x42):", ", ".join(_objname(on, v) for v in g.message_objects))
    print("advice variable (+0x48):", g.advice_variable, var.get(g.advice_variable))
    for a, b, r, s in g.pairs:
        print(f"  pair {on.get(a)} + {on.get(b)} -> {on.get(r)}  (required state {s})")
    for dst in g.destinations:
        print(f"  destination address {dst.address_id:3d} area {dst.area_id:3d} {dst.name!r}  [{at.get(dst.address_id)}]")
    for c in g.cameras:
        print(f"  camera tag {c.tag} mode {c.mode} pos=({S.fx(c.pos[0]):.1f},{S.fx(c.pos[1]):.1f},{S.fx(c.pos[2]):.1f}) "
              f"fov={S.angle_deg(c.fov):.0f} deg")
    return 0


def describe_state(st, start=None):
    var, area, on, at = tags("VARIABLES"), tags("AREAS"), tags("OBJECTS"), tags("ADDRESSES")
    print(f"current area {st.area_id} ({area.get(st.area_id)}), linked scene {st.linked_scene}, "
          f"position {st.pos} angle {st.angle}")
    if st.perso.id != -1:
        print(f"active character: id {st.perso.id} {st.perso.name!r} ({st.perso.occupation!r}) model {st.perso.model}")
    for name, ids in st.lists:
        print(f"{name}: " + (", ".join(_objname(on, v) for v in ids) or "empty"))
    nz = [(i, st.var(i)) for i in range(st.counts["vars"]) if st.var(i)]
    print(f"variables: {len(nz)}/{st.counts['vars']} non-zero")
    for i, v in nz[:60]:
        print(f"  var {i:3d} = {v:<8d} {var.get(i, '')}")
    tw = [st.two_bit(i) for i in range(st.counts["placements"])]
    print("placements (2 bits): " + ", ".join(f"{v}={tw.count(v)}" for v in sorted(set(tw))))
    for sec, label in (("spawns", "character attach bits"), ("addresses", "discovered addresses"),
                       ("zones", "active zones")):
        n = sum(st.bit(sec, i) for i in range(st.counts[sec]))
        print(f"{label}: {n}/{st.counts[sec]}")
    known = [i for i in range(st.counts["addresses"]) if st.bit("addresses", i)]
    for i in known[:12]:
        print(f"  address {i:3d} {at.get(i, '')}")
    if start is not None:
        print("differences with START:")
        for i in range(st.counts["vars"]):
            if st.var(i) != start.var(i):
                print(f"  var {i:3d} {var.get(i, ''):30s} {start.var(i)} -> {st.var(i)}")
        for sec in ("spawns", "addresses", "zones"):
            diff = [i for i in range(st.counts[sec]) if st.bit(sec, i) != start.bit(sec, i)]
            print(f"  {sec}: {len(diff)} bit(s) differ")
        diff = [i for i in range(st.counts["placements"]) if st.two_bit(i) != start.two_bit(i)]
        print(f"  placements: {len(diff)} field(s) differ")
        link = [(i, start.area_scene(i), st.area_scene(i)) for i in range(st.counts["area_scene"])
                if start.area_scene(i) != st.area_scene(i)]
        print(f"  area -> scene links that differ: {link[:8]}")


def cmd_show_start(_args):
    describe_state(parse_state(load_start()))
    return 0


def cmd_save(args):
    name, data, clock = save_slot(args.slot)
    print(f"slot {args.slot} {name!r} clock {clock[0]} sub-hour {clock[1]}")
    describe_state(parse_state(data), parse_state(load_start()))
    return 0


def cmd_show_area(args):
    areas = load_areas()
    a = areas[args.n]
    name = tags("AREAS").get(a.index)
    print(f"area {a.index} ({name}): {len(a.scene.data):#x} bytes, entry script {a.entry_script:#x}, music {a.music}")
    for n, _o, loader, sub, ext in AREA_NAMES:
        nm = a.names[n]
        ok = "" if not nm else "" if os.path.exists(os.path.join(GAME, sub, nm + ext)) else "  (file missing)"
        print(f"  {n:8s} {nm or '-':10s} {loader} -> {sub.replace('/', chr(92))}\\{nm}{ext}{ok}" if nm else f"  {n:8s} -")
    print(f"  objects: {[v for v in a.objects if v != -1]}")
    print(f"  parameters +0x90: {[hex(v) for v in a.params]}, clipping {a.clip} m, "
          f"banks psh {a.psh_bank:#x} fsh {a.fsh_bank:#x} slide {a.slide_bank} motor {a.motor_bank}, "
          f"render mode {a.render_mode} byte {a.render_byte}")
    print("  tables: " + ", ".join(f"{k}={v}" for k, v in a.scene.counts.items()))
    for x, y, z, ang, ident in shortkeys(a.scene):
        print(f"  shortkey address {ident} ({S.fx(x):.1f},{S.fx(y):.1f},{S.fx(z):.1f}) m angle {ang}")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("verify"); p.set_defaults(fn=cmd_verify)
    p = sub.add_parser("show")
    ss = p.add_subparsers(dest="what", required=True)
    q = ss.add_parser("global"); q.set_defaults(fn=cmd_show_global)
    q = ss.add_parser("start"); q.set_defaults(fn=cmd_show_start)
    q = ss.add_parser("area"); q.add_argument("n", type=int); q.set_defaults(fn=cmd_show_area)
    p = sub.add_parser("save"); p.add_argument("slot", type=int, nargs="?", default=0); p.set_defaults(fn=cmd_save)
    args = ap.parse_args(argv)
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
