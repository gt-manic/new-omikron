#!/usr/bin/env python3
"""Decoder for Omikron: The Nomad Soul's animation banks (.ANI, .CTL, .3DA).

Three containers, one building block: the **track bank** (`{nFrames, nNodes, 0x28 entries}`,
the same in a `.3DA`, in each `.ANI` record and in each `.CTL` move). This module:

- parses the three formats by replaying the loaders' logic (`LoadAnimationBank`,
  `RegisterEffectBankPointerTable`, `InitControlFile`);
- **checks** that every byte of the file is consumed exactly once (no gap, no
  overlap, final cursor == file size);
- poses a skeleton (forward kinematics, engine math) and exports an animation to glTF
  from a humanoid `.3DO`.

Usage:
    python3 tools/ref/ani_ctl.py verify [FILE...]                # default: all of the game's ANIMS\\
    python3 tools/ref/ani_ctl.py ani  policier.ani                  # classes / records / tracks
    python3 tools/ref/ani_ctl.py ctl  H1Avnt.CTL [--entries A_Moves] [--decode]
    python3 tools/ref/ani_ctl.py gltf MESHES/PERSOS/KAI_FN.3DO --ctl H1Avnt.CTL --move Mc_Walk -o walk.gltf
    python3 tools/ref/ani_ctl.py gltf MESHES/PERSOS/KAI_FN.3DO --ani policier.ani --rec 0 -o ramb.gltf
    python3 tools/ref/ani_ctl.py selftest                           # engine FK == FK of the exported glTF
    python3 tools/ref/ani_ctl.py hitside braqueur.ani               # sector of a received hit vs falls 5..8 (CalculateHitDirection)
    python3 tools/ref/ani_ctl.py rootmotion H1Avnt.CTL --yaw 90 --list   # root motion anim -> world
    python3 tools/ref/ani_ctl.py rootselftest                       # self-test of the orientation matrix / root motion
    python3 tools/ref/ani_ctl.py blend H1Avnt.CTL                   # engine slerp vs standard slerp on the real keys
    python3 tools/ref/ani_ctl.py blendselftest                      # self-test of blending / aim grid / 3x3 blocks

Environment variable `OMIKRON_GAME_DIR` = game install folder (for `verify` and short names).
"""
from __future__ import annotations

import argparse
import collections
import glob
import importlib.util
import json
import math
import os
import struct
import sys

DEFAULT_GAME_DIR = os.environ.get("OMIKRON_GAME_DIR", "")

NO_ID = 0xFFFFFFFF          # track id of the "col0000000..3" nodes (collision spheres)


class FormatError(Exception):
    pass


def u32(d, o):
    return struct.unpack_from("<I", d, o)[0]


def cstr(b):
    return bytes(b).split(b"\0")[0].decode("latin1")


# --------------------------------------------------------------------------------------
# Track bank (RegisterEffectBankPointerTable (0x46e5f0))
# --------------------------------------------------------------------------------------
class Track:
    """One track = one bone. `rot`: quaternions (w,x,y,z); `pos`: translation keys or []."""
    __slots__ = ("track_id", "name", "n_pos", "rot", "pos")

    def __init__(self, track_id, name, n_pos, rot, pos):
        self.track_id, self.name, self.n_pos, self.rot, self.pos = track_id, name, n_pos, rot, pos


class Bank:
    """`{u32 nFrames; u32 nNodes; 0x28-byte entries[nNodes]}` + keys. Pointers are relative to the START
    of the bank (not of the file)."""

    def __init__(self, nframes, tracks, size, spans):
        self.nframes, self.tracks, self.size, self.spans = nframes, tracks, size, spans

    @property
    def nkeys(self):
        return self.nframes + 1

    def by_id(self):
        return {t.track_id: t for t in self.tracks if t.track_id != NO_ID}

    def problems(self):
        """List of structural anomalies (empty = bank exactly filled)."""
        out = []
        cov = sorted(self.spans)
        pos = 0
        for a, b in cov:
            if a > pos:
                out.append(f"trou {pos:#x}..{a:#x}")
            elif a < pos:
                out.append(f"chevauchement en {a:#x}")
            pos = max(pos, b)
        if self.size is not None and pos != self.size:
            out.append(f"queue non couverte : {pos:#x} != taille {self.size:#x}")
        for t in self.tracks:
            # usually nFrames+1 keys; a few leg tracks have only nFrames
            # (the engine tests `index < key count` before reading: ApplyObjectAnimationFrame)
            if t.track_id != NO_ID and len(t.rot) not in (self.nframes, self.nkeys):
                out.append(f"{t.name}: {len(t.rot)} cles rotation (nFrames={self.nframes})")
            for q in t.rot:
                if abs(math.sqrt(sum(x * x for x in q)) - 1.0) > 1e-3:
                    out.append(f"{t.name}: quaternion non unitaire")
                    break
        return out


def parse_bank(d, o, size=None):
    if o + 8 > len(d):
        raise FormatError("banque hors fichier")
    nf, nn = u32(d, o), u32(d, o + 4)
    spans = [(0, 8 + nn * 0x28)]
    tracks = []
    for i in range(nn):
        e = o + 8 + i * 0x28
        tid = u32(d, e)
        name = cstr(d[e + 4:e + 0x18])
        n_pos, p_pos, n_rot, p_rot = struct.unpack_from("<4I", d, e + 0x18)
        # `n_pos` only means something if `p_pos != 0` (otherwise an uninitialized leftover count)
        pos = []
        if p_pos:
            pos = [struct.unpack_from("<3f", d, o + p_pos + k * 12) for k in range(n_pos)]
            spans.append((p_pos, p_pos + n_pos * 12))
        rot = []
        if p_rot:
            rot = [struct.unpack_from("<4f", d, o + p_rot + k * 16) for k in range(n_rot)]
            spans.append((p_rot, p_rot + n_rot * 16))
        tracks.append(Track(tid, name, n_pos, rot, pos))
    return Bank(nf, tracks, size, spans)


# --------------------------------------------------------------------------------------
# .3DA: a single bank (ReadAnimationBank (0x46e880))
# --------------------------------------------------------------------------------------
def parse_3da(d):
    return parse_bank(d, 0, len(d))


# --------------------------------------------------------------------------------------
# .ANI ("3.0V") (LoadAnimationBank (0x434010))
# --------------------------------------------------------------------------------------
class AniRecord:
    def __init__(self, off, kind, aid, f3, f4, f5, name, bank):
        self.off, self.kind, self.id, self.f3, self.f4, self.f5 = off, kind, aid, f3, f4, f5
        self.name, self.bank = name, bank


# Animation types (`AniRecord.kind`): role taken from the calling code (`GetRandomEntryByType`) and
# cross-checked with the attached sounds. None = no reader found.
ANI_TYPES = {
    0x00: None, 0x01: "impact", 0x02: "impact", 0x03: "impact", 0x04: "impact (touche par un tir)",
    0x05: "chute vers l'arriere (coup de face)", 0x06: "chute diagonale arriere (lateral, miroir A)",
    0x07: "chute diagonale arriere (lateral, miroir B)", 0x08: "chute vers l'avant (coup par derriere)",
    0x09: "marche", 0x0A: "course", 0x0B: "attente", 0x0C: "tir", 0x0D: "attente et recule",
    0x0E: "activite : entree (par nom)", 0x0F: "activite : boucle (par id)", 0x10: "activite : sortie (par nom)",
    0x11: "repos de visee", 0x12: "visee (grille)", 0x13: "etat d'action 0x17 (48 images)",
    0x14: "attaque proche", 0x15: "attaque proche", 0x16: "attaque proche",
    0x17: "attente (variante, absent des donnees)", 0x18: "attente/etat 0x18 (absent des donnees)",
    0x19: "attente (variante armee)", 0x1A: None, 0x1B: None, 0x1C: None, 0x1D: None,
    0x1E: "rotation -90", 0x1F: "rotation +90", 0x20: "rotation 180",
    0x21: "pas de cote (sonde A)", 0x22: "pas de cote (sonde B)", 0x23: "animation a compteur (stat 0x12)",
}


def ani_footsteps(r):
    """Fields `+0x0C..+0x17` of a record: two (frame, short sound id) pairs.
    `PlayFootstepSounds` (0x4348e0): sound `id` plays when the animation crosses frame `|frame|`
    (`frame < 0`: wider range); id -1 = none."""
    fa = struct.unpack("<f", struct.pack("<I", r.f3))[0]
    fb = struct.unpack("<f", struct.pack("<I", r.f4))[0]
    ia, ib = struct.unpack("<2h", struct.pack("<I", r.f5))
    return (fa, ia), (fb, ib)


def parse_ani(d):
    """Returns (classes, spans); classes = [(class_id, [AniRecord])]."""
    if d[:4] != b"3.0V":
        raise FormatError("magic '3.0V' absent")
    n = u32(d, 4)
    spans = [(0, 8 + n * 0x18)]
    classes = []
    for i in range(n):
        o = 8 + i * 0x18
        cid, head = u32(d, o), u32(d, o + 4)
        recs = []
        p = head
        seen = set()
        while p:
            if p in seen or p + 0x24 > len(d):
                raise FormatError("liste chainee invalide")
            seen.add(p)
            kind, aid, tab = struct.unpack_from("<3I", d, p)
            f3b, f4b, f5b = struct.unpack_from("<3I", d, p + 0x0C)   # raw (float, float, 2 x i16)
            nxt = u32(d, p + 0x18)
            name = cstr(d[p + 0x1C:p + 0x24])
            spans.append((p, p + 0x24))
            bank = parse_bank(d, tab) if tab else None
            if bank:
                spans.append((tab, tab + max(s[1] for s in bank.spans)))
            recs.append(AniRecord(p, kind, aid, f3b, f4b, f5b, name, bank))
            p = nxt
        classes.append((cid, recs))
    return classes, spans


def ani_problems(d, classes, spans):
    out = []
    pos = 0
    for a, b in sorted(spans):
        if a > pos:
            out.append(f"trou {pos:#x}..{a:#x}")
        elif a < pos:
            out.append(f"chevauchement en {a:#x}")
        pos = max(pos, b)
    if pos != len(d):
        out.append(f"queue non couverte : {pos:#x} != taille {len(d):#x}")
    for cid, recs in classes:
        for r in recs:
            if r.bank:
                out += [f"classe {cid} rec {r.id}: {p}" for p in r.bank.problems()]
    return out


# --------------------------------------------------------------------------------------
# .CTL ("CE70") (InitControlFile (0x45d270))
# --------------------------------------------------------------------------------------
class CtlEntry:
    """Move: 0x58 bytes + tail blocks."""

    def __init__(self):
        self.table = self.index = self.off = 0
        self.id = self.flags = 0
        self.name = None            # 12 bytes; None if flags & 0x8002 (shared name)
        self.parents = []           # entry ids (u32)
        self.children = []
        self.link = 0               # +0x28: id of another entry (0 = none)
        self.raw = ()               # the 22 raw dwords
        self.bank = None            # Bank or None
        self.bank_shared_with = None  # offset of the entry whose bank is reused


class CtlTable:
    def __init__(self, off, raw, n, ent_off):
        self.off, self.raw, self.n, self.ent_off = off, raw, n, ent_off
        self.name = cstr(struct.pack("<8I", *raw)[0x14:0x20])
        self.entries = []


class Ctl:
    def __init__(self):
        self.header = ()
        self.tables = []
        self.profiles = []          # 0x9C records (fight profiles)
        self.end = 0                # final cursor (must equal the file size)
        self.sections = {}

    def entries(self):
        for t in self.tables:
            yield from t.entries


def parse_ctl(d):
    if d[:4] != b"CE70":
        raise FormatError("magic 'CE70' absent")
    ctl = Ctl()
    ctl.header = struct.unpack_from("<22I", d, 0)
    n_tab = u32(d, 0x0C)
    pos = 0x58 + n_tab * 0x20
    # tables (0x20) then their entry arrays (0x58), in order
    for t in range(n_tab):
        b = 0x58 + t * 0x20
        raw = struct.unpack_from("<8I", d, b)
        tab = CtlTable(b, raw, raw[1], pos)
        for k in range(tab.n):
            e = CtlEntry()
            e.table, e.index, e.off = t, k, pos + k * 0x58
            e.raw = struct.unpack_from("<22I", d, e.off)
            e.id, e.flags, e.link = e.raw[0], e.raw[2], e.raw[10]
            tab.entries.append(e)
        pos += tab.n * 0x58
        ctl.tables.append(tab)
    E = list(ctl.entries())

    def mark(n):
        ctl.sections[n] = pos

    # A. names (12 B) for entries without bits 0x8002
    for e in E:
        if e.flags & 0x8002 == 0:
            e.name = bytes(d[pos:pos + 12]); pos += 12
    mark("noms")
    # B/C. id lists: children (count = byte +0x57) then parents (byte +0x56)
    for e in E:
        n = d[e.off + 0x57]
        if n:
            e.children = list(struct.unpack_from("<%dI" % n, d, pos)); pos += n * 4
    mark("enfants")
    for e in E:
        n = d[e.off + 0x56]
        if n:
            e.parents = list(struct.unpack_from("<%dI" % n, d, pos)); pos += n * 4
    mark("parents")
    # D..G. optional blocks depending on flag bits (content not decoded)
    e_blocks = collections.OrderedDict()
    for tag, mask, size in (("x2C", 0x140, 0x18), ("x30", 0x280, 0x14),
                            ("x40", 0x10, 0x0C), ("x34", 0x2000000, 0x28)):
        for e in E:
            if e.flags & mask:
                e_blocks.setdefault(e.off, {})[tag] = bytes(d[pos:pos + size]); pos += size
        mark(tag)
    ctl.blocks = e_blocks
    # H. fight profiles: n x 0x9C, 12 sub-arrays {count, ptr, ?} of 0x10 items;
    #    each item has a u32 list (count at +4)
    n_prof = u32(d, 0x4C)
    prof_off = pos
    pos += n_prof * 0x9C
    subs = []
    for r in range(n_prof):
        for j in range(12):
            cnt = u32(d, prof_off + r * 0x9C + 0x10 + j * 12)
            subs.append((r, j, cnt, pos)); pos += cnt * 0x10
    mark("profils_sous_tableaux")
    prof_items = collections.defaultdict(list)
    for r, j, cnt, p in subs:
        for i in range(cnt):
            item = struct.unpack_from("<4I", d, p + i * 0x10)
            m = item[1]
            acts = list(struct.unpack_from("<%dI" % m, d, pos)) if m else []
            pos += m * 4
            prof_items[(r, j)].append((item, acts))
    mark("profils_listes")
    for r in range(n_prof):
        raw = struct.unpack_from("<39I", d, prof_off + r * 0x9C)
        ctl.profiles.append(dict(raw=raw, groups={j: prof_items[(r, j)] for j in range(12)}))
    # I. blocks {u32 n; u32 ?; n x 0x20} for entries whose byte +0x4C has bit 3
    for e in E:
        if d[e.off + 0x4C] & 8:
            n = u32(d, pos)
            e_blocks.setdefault(e.off, {})["h1C"] = bytes(d[pos:pos + 8 + n * 0x20])
            pos += 8 + n * 0x20
    mark("blocs_1C")
    # J. animation banks: {u32 size; bank[size]}, shared between entries with the same name
    by_name = {}
    for e in E:
        if e.flags & 0x8002:
            continue
        key = e.name.split(b"\0")[0].upper()
        if key in by_name:
            e.bank_shared_with = by_name[key].off
            e.bank = by_name[key].bank
            continue
        size = u32(d, pos)
        e.bank = parse_bank(d, pos + 4, size)
        pos += 4 + size
        by_name[key] = e
    mark("banques")
    ctl.end = pos
    return ctl



# --------------------------------------------------------------------------------------
# .CTL: named decoding of a move. Readers: UpdateCharacterControl (0x4a8160),
# FindChildByAnimFlags (0x4a8bd0), SwitchControlMove (0x4a7b80), SetPersoMoveAnimation,
# UpdateDuelCharacter (0x4452a0), UpdateChildVoices (0x45b260), UpdateRegisteredObjectVoices (0x45adf0),
# QueueScriptCommand (0x45d0e0).
# --------------------------------------------------------------------------------------
MOVE_FLAGS = collections.OrderedDict([
    (0x00000001, "POLLED"),        # "polled" mode with 0x8000: looks for a child every frame
    (0x00000002, "INSTANT"),       # instant node: no clip played, effects only (0x8002: no name)
    (0x00000004, "IN_BLEND"),      # child allowed during a blend
    (0x00000008, "PURGE_QUEUE"),   # drops queued actions that match no child
    (0x00000010, "MSG"),           # block +0x40: message name (QueueScriptCommand)
    (0x00000020, "f20"),           # no reader found
    (0x00000040, "ROT_PER_FRAME"), # block +0x2C: rotation per frame between t0 and t1
    (0x00000080, "MOVE_PER_FRAME"),# block +0x30: translation per frame between t0 and t1
    (0x00000100, "ROT_ONCE"),      # block +0x2C: rotation applied once (on leave / instant node)
    (0x00000200, "MOVE_ONCE"),     # block +0x30: translation applied once
    (0x00000400, "QUEUE_DRIVEN"),  # chains to the child matching the queue head
    (0x00000800, "SET_RETURN"),    # on enter: link (+0x28) := previous move
    (0x00001000, "DROP_UNMATCHED"),# unrecognized inputs are not queued
    (0x00002000, "USE_TABLE_GLOBALS"),  # no local child: looks for the table's 0x4000 moves
    (0x00004000, "TABLE_GLOBAL"),  # "global transition" candidate of its table
    (0x00008000, "PASS"),          # pass-through node: follows the link (+0x28)
    (0x00010000, "KEEP_PHASE"),    # start phase = +0x50 + (frame/length) * target duration
    (0x00020000, "BLEND_FROM_TAIL"),  # blend duration = +0x4E of the previous move
    (0x00040000, "SELF_CONSUME"),  # queue head == +0x04: empties the queue
    (0x00080000, "EXACT_MASK"),    # child: the input mask must be identical
    (0x00100000, "POP_ON_ENTER"),
    (0x00200000, "MSG_EVERY_FRAME"),  # with MSG
    (0x00400000, "POP_ON_LEAVE"),
    (0x00800000, "POP_AFTER_ENTER"),
    (0x01000000, "RESET_ON_ENTER"),   # file := [0x40000000]
    (0x02000000, "HIT"),           # block +0x34: hit data
    (0x04000000, "RESET_ON_LEAVE"),
    (0x08000000, "HARD_CUT"),      # no blend on leave
    (0x10000000, "CLEAR_LAST"),    # clears the last action
    (0x20000000, "QUEUE_DEPTH_1"),
    (0x40000000, "LATCH"),         # stores +0x04 in the held actions (20)
    (0x80000000, "INTERRUPTIBLE"), # child can trigger before the clip ends
])


def move_flag_names(flags):
    return [n for b, n in MOVE_FLAGS.items() if flags & b]


def describe_mask(mask):
    """`M+0x04`: input condition (CheckAnimFlagsCompatible (0x4a8ad0)).
    bits 0..14: required inputs; bit 15+k: input k FORBIDDEN; 0x40000000: "no input" marker;
    0x80000000 (exact value): accepted if the input < 0x2001."""
    if mask == 0x80000000:
        return "input<0x2001"
    req = [f"I{k}" for k in range(15) if mask >> k & 1]
    neg = [f"!I{k}" for k in range(14) if mask >> (15 + k) & 1]
    out = req + neg
    if mask & 0x40000000:
        out.append("NONE")
    return "+".join(out) or "-"


def decode_move(e, d, blocks):
    """Decodes the fields of `e` (CtlEntry) and of its optional blocks; returns a dict."""
    r = e.raw
    f = lambda v: struct.unpack("<f", struct.pack("<I", v))[0]
    o = e.off
    w = struct.unpack_from("<6H", d, o + 0x4C)
    info = dict(
        id=e.id, mask=r[1], flags=e.flags,
        combat=dict(state=r[3] & 0xFF, b1=r[3] >> 8 & 0xFF, b2=r[3] >> 16 & 0xFF, b3=r[3] >> 24),
        window=(f(r[4]), f(r[5])), start_frame=f(r[6]),
        mode=w[0], speed_div=w[0] >> 12, blend=w[1], phase=w[2], hold=w[3], prio=w[4],
        rev_children=bool(d[o + 0x4C] & 0x20), has_voices=bool(d[o + 0x4C] & 8),
    )
    b = blocks.get(o, {})
    if "x2C" in b:
        v = struct.unpack("<2f3f", b["x2C"][:20])
        info["rot"] = dict(t0=v[0], t1=v[1], xyz=v[2:5])
    if "x30" in b:
        v = struct.unpack("<2f3f", b["x30"][:20])
        info["move"] = dict(t0=v[0], t1=v[1], xyz=v[2:5])
    if "x40" in b:
        info["msg"] = cstr(b["x40"])
    if "x34" in b:
        v = struct.unpack("<3I2f5I", b["x34"])
        info["hit"] = dict(attack=v[0], code=v[1], parts=v[2], t0=v[3], t1=v[4], react_a=v[5], react_b=v[6],
                           vec=struct.unpack("<3f", struct.pack("<3I", *v[7:10])))
    if "h1C" in b:
        n = u32(b["h1C"], 0)
        vs = []
        for k in range(n):
            q = b["h1C"][8 + k * 0x20:8 + (k + 1) * 0x20]
            vs.append(dict(duration=struct.unpack_from("<f", q, 0)[0], start=struct.unpack_from("<f", q, 4)[0],
                           end=struct.unpack_from("<f", q, 8)[0], trigger=struct.unpack_from("<f", q, 0xC)[0],
                           tint=u32(q, 0x10), loop_sound=struct.unpack_from("<h", q, 0x14)[0],
                           sound=struct.unpack_from("<h", q, 0x16)[0], node=q[0x18], flags=q[0x19],
                           volume=struct.unpack_from("<f", q, 0x1C)[0]))
        info["voices"] = vs
    return info


def ctl_problems(d, ctl):
    out = []
    if ctl.end != len(d):
        out.append(f"curseur final {ctl.end:#x} != taille {len(d):#x}")
    ids = collections.Counter(e.id for e in ctl.entries())
    known = set(ids)
    for e in ctl.entries():
        for i in e.parents + e.children:
            if i not in known:
                out.append(f"{ctl.tables[e.table].name}[{e.index}]: id {i:#x} introuvable")
        if e.link and e.link not in known:
            out.append(f"{ctl.tables[e.table].name}[{e.index}]: lien {e.link:#x} introuvable")
        if e.bank:
            out += [f"{ctl.tables[e.table].name}[{e.index}]: {p}" for p in e.bank.problems()]
    return out


# --------------------------------------------------------------------------------------
# Forward kinematics: engine math (ApplyParentTransform, QuaternionToMatrix, ...)
# --------------------------------------------------------------------------------------
def qmat(q):
    """QuaternionToMatrix (0x442a00): q = (w,x,y,z) -> 3x3 row-major."""
    w, x, y, z = q
    return [[1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)],
            [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)],
            [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)]]


def mm(a, b):
    """MultiplyMatrix3x3 (0x442290): C = A.B."""
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def vm(v, m):
    """Row vector x matrix (TransformVectorByMatrix (0x442d70))."""
    return [sum(v[k] * m[k][j] for k in range(3)) for j in range(3)]


ID3 = [[1, 0, 0], [0, 1, 0], [0, 0, 1]]


# --------------------------------------------------------------------------------------
# Root motion -> world (BuildRotationMatrix (0x441eb0), InterpolateTrackPosition (0x4711d0),
# TransformVectorByMatrix (0x442d70), UpdateAllCharacters (0x4681c0))
# --------------------------------------------------------------------------------------
def euler_matrix(rx, ry, rz):
    """BuildRotationMatrix(angleX, angleY, angleZ): angles in RADIANS, 3x3 row-major matrix
    (m[i][j] = engine matrix[3*i + j]). The engine builds it for each character every frame
    into `Perso.aWorldMatrix` (+0x120) from (flRotX, flYaw, flRotZ) [+0x1A0/+0x1A4/+0x1A8, degrees]."""
    sz, sy, cz = math.sin(rz), math.sin(ry), math.cos(rz)
    sx, cx, cy = math.sin(rx), math.cos(rx), math.cos(ry)
    # engine array m[0..8] filled row by row: row 0 = m[0..2], row 1 = m[3..5], row 2 = m[6..8]
    return [[cz * cy, -(sz * cy), sy],
            [sz * cx + sy * sx * cz, cz * cx - sx * sz * sy, -(sx * cy)],
            [sz * sx - sy * cz * cx, sx * cz + cx * sz * sy, cy * cx]]


def perso_matrix(rot_x_deg, yaw_deg, rot_z_deg):
    """Orientation matrix of a character from its angles in degrees (UpdateAllCharacters)."""
    k = math.pi / 180.0
    return euler_matrix(rot_x_deg * k, yaw_deg * k, rot_z_deg * k)


def root_delta(pos_keys, lo, hi):
    """InterpolateTrackPosition without a matrix: integral of the piecewise-constant speed
    `v(t) = key[ceil(t)]` for t in ]k-1, k] (key k is the displacement from frame k-1 to k), from lo to hi
    (time in fractional frames)."""
    acc = [0.0, 0.0, 0.0]
    t = lo
    while t < hi - 1e-9:
        k = math.floor(t + 1e-9) + 1             # interval ]k-1, k] containing t
        nxt = min(float(k), hi)
        if 1 <= k < len(pos_keys):
            for i in range(3):
                acc[i] += (nxt - t) * pos_keys[k][i]
        t = nxt
    return acc


def world_delta(delta, matrix):
    """World displacement = row vector x orientation matrix (InterpolateTrackPosition with
    `obj+0x9C` = Perso.aWorldMatrix, or ApplyPersoTranslation / TransformVectorByMatrix)."""
    return vm(delta, matrix)


def forward_vector(yaw_deg):
    """"Forward" direction of the character at heading `yaw` (degrees): the animation's front is **-Z**,
    so `(0,0,-1) . M(yaw) = (sin yaw, 0, -cos yaw)`: yaw 0 -> -Z, 90 -> +X, 180 -> +Z, 270 -> -X."""
    return world_delta([0.0, 0.0, -1.0], perso_matrix(0.0, yaw_deg, 0.0))


def load_skeleton(model_path):
    """Skeleton of a .3DO: list of dicts {name,id,track_id,parent,child,sibling,off,center}
    + id of the root node (`root+0xB4`)."""
    d = open(model_path, "rb").read()
    if u32(d, 0) != 0x5833444F:
        raise FormatError("magic 3DO absent")
    root, _tex, _v, _t, _q, node_t = struct.unpack_from("<6I", d, 8)
    n_obj, top = u32(d, root + 0xE0), u32(d, root + 0xB4)
    nodes = []
    for i in range(n_obj):
        b = node_t + i * 0x8C
        nodes.append(dict(
            index=i, name=cstr(d[b + 0x10:b + 0x30]), id=u32(d, b + 8), track_id=u32(d, b + 0x0C),
            parent=u32(d, b + 0x30), child=u32(d, b + 0x34), sibling=u32(d, b + 0x38),
            center=struct.unpack_from("<3f", d, b + 0x24),
            off=struct.unpack_from("<3f", d, b + 0x80), flags=u32(d, b)))
    return nodes, top


def pose(nodes, top, bank, frame):
    """World position (engine frame, Y down) of each node, relative to the root.
    W_child = L_child . W_parent; pos_child = pos_parent + off . W_parent (row vector)."""
    byid = {n["id"]: n for n in nodes}
    tracks = bank.by_id()
    out = {}

    def local(n):
        t = tracks.get(n["track_id"])
        return qmat(t.rot[frame]) if t and t.rot else ID3

    def rec(nid, parW, parP):
        n = byid[nid]
        L = local(n)
        if parW is None:
            W, P = L, (0.0, 0.0, 0.0)
        else:
            W = mm(L, parW)
            o = vm(n["off"], parW)
            P = tuple(parP[k] + o[k] for k in range(3))
        out[n["name"]] = P
        c = n["child"]
        while c in byid:
            rec(c, W, P)
            c = byid[c]["sibling"]

    rec(top, None, None)
    return out


# --------------------------------------------------------------------------------------
# Animated glTF export
# --------------------------------------------------------------------------------------
def _load_converter():
    here = os.path.dirname(os.path.abspath(__file__))
    spec = importlib.util.spec_from_file_location("g3do", os.path.join(here, "3do2gltf.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def q_to_gltf(q):
    """File quaternion (w,x,y,z, engine row-vector convention) -> glTF [x,y,z,w]
    (column, Y up): conjugate (row->column) then axis change (x,-y,-z)."""
    w, x, y, z = q
    return [-x, y, z, w]


def build_animation(gltf, bin_buf, nodes, bank, fps=30.0, root_motion=False, name="anim"):
    """Adds a glTF animation (per-bone rotations, optional root translation)."""
    tracks = bank.by_id()
    nk = bank.nkeys
    buf = bytearray(bin_buf)

    def add(data, count, typ, mm_=None):
        while len(buf) % 4:
            buf.append(0)
        gltf["bufferViews"].append(dict(buffer=0, byteOffset=len(buf), byteLength=len(data)))
        buf.extend(data)
        acc = dict(bufferView=len(gltf["bufferViews"]) - 1, componentType=5126, count=count, type=typ)
        if mm_:
            acc.update(mm_)
        gltf["accessors"].append(acc)
        return len(gltf["accessors"]) - 1

    times = [k / fps for k in range(nk)]
    a_time = add(struct.pack("<%df" % nk, *times), nk, "SCALAR",
                 dict(min=[times[0]], max=[times[-1]]))
    samplers, channels = [], []
    for n in nodes:
        t = tracks.get(n["track_id"])
        if not t or not t.rot:
            continue
        flat = [c for q in t.rot for c in q_to_gltf(q)]
        a = add(struct.pack("<%df" % (nk * 4), *flat), nk, "VEC4")
        samplers.append(dict(input=a_time, output=a, interpolation="LINEAR"))
        channels.append(dict(sampler=len(samplers) - 1, target=dict(node=n["index"], path="rotation")))
        if root_motion and t.pos:
            base = gltf["nodes"][n["index"]].get("translation", [0.0, 0.0, 0.0])
            acc = [0.0, 0.0, 0.0]
            out = []
            for k in range(nk):
                if k:
                    dx, dy, dz = t.pos[k]           # key k = displacement from frame k-1 to k
                    acc = [acc[0] + dx, acc[1] - dy, acc[2] - dz]
                out += [base[0] + acc[0], base[1] + acc[1], base[2] + acc[2]]
            a = add(struct.pack("<%df" % (nk * 3), *out), nk, "VEC3")
            samplers.append(dict(input=a_time, output=a, interpolation="LINEAR"))
            channels.append(dict(sampler=len(samplers) - 1,
                                 target=dict(node=n["index"], path="translation")))
    gltf.setdefault("animations", []).append(dict(name=name, samplers=samplers, channels=channels))
    gltf["buffers"][0]["byteLength"] = len(buf)
    return bytes(buf)


def _qmul(a, b):  # (x,y,z,w)
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (aw * bx + ax * bw + ay * bz - az * by, aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw, aw * bw - ax * bx - ay * by - az * bz)


def _qrot(q, v):
    x, y, z, w = q
    r = _qmul(_qmul(q, (v[0], v[1], v[2], 0.0)), (-x, -y, -z, w))
    return r[:3]


def export_gltf(model, bank, out_gltf, fps=30.0, root_motion=False, name="anim", textures=True):
    conv = _load_converter()
    scene, dt_path = conv.load_3do(model)
    out_bin = os.path.splitext(out_gltf)[0] + ".bin"
    stem = os.path.splitext(out_gltf)[0]
    with_tex = textures and dt_path is not None
    images = conv.decode_textures(scene, dt_path, stem, with_tex) if with_tex else [None] * scene["n_tex"]
    gltf, bin_data = conv.build_gltf(scene, images, with_tex)
    sk, _top = load_skeleton(model)
    bin_data = build_animation(gltf, bin_data, sk, bank, fps, root_motion, name)
    gltf["buffers"][0]["uri"] = os.path.basename(out_bin)
    with open(out_gltf, "w") as f:
        json.dump(gltf, f, indent=1)
    with open(out_bin, "wb") as f:
        f.write(bin_data)
    return gltf, bin_data, sk


def selftest(model, bank, tmp_gltf, frames=None):
    """Compares the engine FK (pose) with the FK evaluated on the exported glTF. Returns the max gap."""
    gltf, bin_data, sk = export_gltf(model, bank, tmp_gltf, textures=False)
    nodes = gltf["nodes"]
    top = None
    for n in sk:
        if n["parent"] == NO_ID and n["child"] != NO_ID:
            top = n
    anim = gltf["animations"][0]

    def sample(sampler_idx, frame, ncomp):
        s = anim["samplers"][sampler_idx]
        a = gltf["accessors"][s["output"]]
        v = gltf["bufferViews"][a["bufferView"]]
        return struct.unpack_from("<%df" % ncomp, bin_data, v["byteOffset"] + frame * ncomp * 4)

    rot_by_node = {c["target"]["node"]: c["sampler"] for c in anim["channels"]
                   if c["target"]["path"] == "rotation"}
    frames = frames if frames is not None else range(0, bank.nkeys, max(1, bank.nkeys // 8))
    worst = 0.0
    _, top_id = load_skeleton(model)
    for f in frames:
        engine = pose(sk, top_id, bank, f)

        def world(i, parent_q, parent_p, out):
            q = tuple(sample(rot_by_node[i], f, 4)) if i in rot_by_node else (0, 0, 0, 1)
            if parent_q is None:
                Q, P = q, (0.0, 0.0, 0.0)
            else:
                T = nodes[i].get("translation", [0, 0, 0])
                rp = _qrot(parent_q, T)
                Q, P = _qmul(parent_q, q), tuple(parent_p[k] + rp[k] for k in range(3))
            out[nodes[i]["name"]] = P
            for c in nodes[i].get("children", []):
                world(c, Q, P, out)

        got = {}
        idx = {n["name"]: n["index"] for n in sk}
        world(idx[[n for n in sk if n["id"] == top_id][0]["name"]], None, None, got)
        for name, p in engine.items():
            g = got[name]
            e = (p[0], -p[1], -p[2])                    # engine frame -> glTF
            worst = max(worst, math.dist(e, g))
    return worst


# --------------------------------------------------------------------------------------
# CLI
# --------------------------------------------------------------------------------------
def _path(p, sub):
    if os.path.exists(p):
        return p
    q = os.path.join(DEFAULT_GAME_DIR, sub, p)
    if os.path.exists(q):
        return q
    raise SystemExit(f"not found: {p}")


def _game_files():
    base = os.path.join(DEFAULT_GAME_DIR, "ANIMS")
    return sorted(glob.glob(os.path.join(base, "*")))


def cmd_verify(args):
    files = args.files or _game_files()
    bad = 0
    for f in files:
        d = open(f, "rb").read()
        ext = os.path.splitext(f)[1].lower()
        try:
            if ext == ".ani":
                classes, spans = parse_ani(d)
                pr = ani_problems(d, classes, spans)
                nrec = sum(len(r) for _, r in classes)
                info = f"{len(classes)} classes, {nrec} animations"
            elif ext == ".ctl":
                ctl = parse_ctl(d)
                pr = ctl_problems(d, ctl)
                nb = sum(1 for e in ctl.entries() if e.bank and not e.bank_shared_with)
                info = (f"{len(ctl.tables)} tables, {sum(1 for _ in ctl.entries())} moves, "
                        f"{len(ctl.profiles)} profiles, {nb} banks")
            elif ext == ".3da":
                b = parse_3da(d)
                pr = b.problems()
                info = f"1 bank, {b.nframes} frames, {len(b.tracks)} bones"
            else:
                continue
        except (FormatError, struct.error) as ex:
            pr, info = [f"ERROR {ex}"], ""
        status = "OK " if not pr else "KO "
        bad += bool(pr)
        print(f"{status}{os.path.basename(f):16s} {len(d):8d} B  {info}")
        for p in pr[:8]:
            print("     -", p)
    return 1 if bad else 0


def cmd_ani(args):
    d = open(_path(args.file, "ANIMS"), "rb").read()
    classes, spans = parse_ani(d)
    print(f"{args.file}: {len(classes)} classes")
    for cid, recs in classes:
        print(f" class {cid}: {len(recs)} animations")
        for r in recs:
            b = r.bank
            (fa, ia), (fb, ib) = ani_footsteps(r)
            snd = "".join(f" sound{k}=#{i}@{f:g}" for k, (f, i) in enumerate(((fa, ia), (fb, ib)), 1) if i != -1)
            print(f"   type={r.kind:#04x} id={r.id:<3} name={r.name!r:8s} frames={b.nframes:<4} "
                  f"bones={len(b.tracks):<3} [{ANI_TYPES.get(r.kind) or '?'}]{snd}")
    return 0


def cmd_ctl(args):
    d = open(_path(args.file, "ANIMS"), "rb").read()
    ctl = parse_ctl(d)
    print(f"{args.file}: {len(ctl.tables)} tables, {len(ctl.profiles)} fight profiles")
    names = {e.id: (e.name.split(b'\0')[0].decode('latin1') if e.name else '') for e in ctl.entries()}
    if args.profiles:
        for pi, p in enumerate(ctl.profiles):
            r = p["raw"]
            wr = [r[6] & 0xFF, r[9] & 0xFF, r[12] & 0xFF]      # reactions: groups 1..3
            wa = [r[15] & 0xFF, r[18] & 0xFF, r[21] & 0xFF]    # attacks: groups 4..6
            print(f" profile {pi}: id={r[0]} params={[hex(x) for x in r[1:4]]} "
                  f"reaction weights={wr} (sum {sum(wr)}) attack weights={wa} (sum {sum(wa)})")
            for j in range(12):
                for it, acts in p["groups"][j]:
                    print(f"    group {j:2d} combo {it[0]}: " + " ".join(f"{a:#x}" for a in acts))
    for ti, t in enumerate(ctl.tables):
        if args.entries and t.name != args.entries:
            if not args.entries.isdigit() or int(args.entries) != ti:
                continue
        print(f" [{ti:2d}] {t.name!r:16s} {t.n} moves")
        if args.entries:
            for e in t.entries:
                nm = names[e.id] or "-"
                bk = f"frames={e.bank.nframes} bones={len(e.bank.tracks)}" if e.bank else ""
                print(f"     #{e.index:<2} id={e.id:#010x} flags={e.flags:#010x} name={nm:12s} {bk}")
                if args.decode:
                    m = decode_move(e, d, ctl.blocks)
                    print(f"          input={describe_mask(m['mask'])} [{','.join(move_flag_names(e.flags)) or '-'}]"
                          f" start={m['start_frame']:g} blend={m['blend']} phase={m['phase']} hold={m['hold']} prio={m['prio']}"
                          + (f" window=[{m['window'][0]:g},{m['window'][1]:g}]" if m['window'] != (0.0, 0.0) else "")
                          + (f" x{m['speed_div']}" if m['speed_div'] > 1 else "")
                          + (f" combat={m['combat']['state']:#x}/{m['combat']['b1']:#x}/{m['combat']['b2']:#x}/{m['combat']['b3']:#x}"
                             if e.raw[3] else ""))
                    if "hit" in m:
                        h = m["hit"]
                        h = dict(h, react_a=names.get(h["react_a"]) or f"{h['react_a']:#x}",
                                 react_b=names.get(h["react_b"]) or f"{h['react_b']:#x}")
                        m = dict(m, hit=h)
                    extra = [f"{k}={m[k]}" for k in ("rot", "move", "msg", "hit") if k in m]
                    if extra:
                        print("          " + "  ".join(extra))
                    for v in m.get("voices", []):
                        print(f"          voice {v}")
                print(f"          parents={[names.get(i) or hex(i) for i in e.parents]} "
                      f"children={[names.get(i) or hex(i) for i in e.children]}"
                      + (f" link={names.get(e.link) or hex(e.link)}" if e.link else ""))
    return 0



# --------------------------------------------------------------------------------------
# Sector of a received hit: CalculateHitDirection (0x423e20) (picks fall animation 5..8)
# --------------------------------------------------------------------------------------
HIT_SIDE_TO_FALL_TYPE = {0: 6, 1: 7, 2: 5, 3: 8}


def hit_side(victim_yaw_deg, dx, dz):
    """0 = side (rather from the front), 1 = side (rather from behind), 2 = from the front, 3 = from behind.
    `forward = ComposeEulerMatrix(0, yaw, 0) * (0,0,-1) = (sin yaw, 0, -cos yaw)`; `d` = hit direction
    (attacker -> victim, or projectile velocity); sector from `dot = forward . d`."""
    h = math.radians(victim_yaw_deg)
    fx, fz = math.sin(h), -math.cos(h)
    n = math.hypot(dx, dz)
    dot = (dz / n) * fz + (dx / n) * fx
    if abs(dot) <= 0.5:
        return 1 if dot > 0 else 0
    return 3 if dot > 0 else 2


def cmd_hitside(args):
    """Cross-checks `hit_side` against the real root motion of the falls (types 5..8): for sectors 2 and 3 the fall
    must go along the hit; sectors 0/1 must not encode left/right."""
    import random
    path = _path(args.file, "ANIMS")
    classes, _ = parse_ani(open(path, "rb").read())
    falls = collections.defaultdict(list)
    for _, rs in classes:
        for r in rs:
            if r.kind in (5, 6, 7, 8) and r.bank:
                tr = [t for t in r.bank.tracks if t.pos]
                if tr:
                    falls[r.kind].append(root_delta(tr[0].pos, 0.0, float(r.bank.nframes)))
    if not all(falls[k] for k in (5, 6, 7, 8)):
        print("this file needs falls of types 5, 6, 7 and 8 (e.g. braqueur.ani)")
        return 1
    rnd = random.Random(1)
    res = collections.defaultdict(lambda: [0, 0, 0.0])
    lat = collections.Counter()
    for _ in range(args.n):
        yaw, a = rnd.uniform(0, 360), rnd.uniform(0, 2 * math.pi)
        dx, dz = math.cos(a), math.sin(a)
        s = hit_side(yaw, dx, dz)
        m = perso_matrix(0, yaw, 0)
        for dl in falls[HIT_SIDE_TO_FALL_TYPE[s]]:
            w = world_delta(dl, m)
            c = (w[0] * dx + w[2] * dz) / math.hypot(w[0], w[2])
            res[s][0] += 1
            res[s][1] += c > 0
            res[s][2] += c
        if s in (0, 1):
            h = math.radians(yaw)
            lat[(s, (math.sin(h) * dz + math.cos(h) * dx) > 0)] += 1
    for s in sorted(res):
        n, pos, sm = res[s]
        print(f"sector {s} -> fall type {HIT_SIDE_TO_FALL_TYPE[s]}: along the hit {pos}/{n} "
              f"({100 * pos / n:.0f} %), mean cosine {sm / n:+.2f}")
    print("actual left/right (cross product) per side sector:", dict(sorted(lat.items())))
    return 0

def _pick_bank(args):
    if args.ani:
        d = open(_path(args.ani, "ANIMS"), "rb").read()
        classes, _ = parse_ani(d)
        recs = [r for _, rs in classes for r in rs]
        return recs[args.rec].bank, f"{os.path.basename(args.ani)}#{args.rec}"
    if args.ctl:
        d = open(_path(args.ctl, "ANIMS"), "rb").read()
        ctl = parse_ctl(d)
        for e in ctl.entries():
            if e.name and cstr(e.name).lower() == (args.move or "").lower() and e.bank:
                return e.bank, f"{os.path.basename(args.ctl)}:{args.move}"
        raise SystemExit(f"move {args.move!r} not found (see: ctl FILE --entries TABLE)")
    if args.da3:
        return parse_3da(open(_path(args.da3, "ANIMS"), "rb").read()), os.path.basename(args.da3)
    raise SystemExit("give --ani, --ctl or --3da")


def cmd_gltf(args):
    bank, label = _pick_bank(args)
    args.model = _path(args.model, "")          # relative to the game folder if not found as is
    out = args.out or os.path.splitext(os.path.basename(args.model))[0] + "_anim.gltf"
    export_gltf(args.model, bank, out, args.fps, args.root_motion, label, not args.no_textures)
    print(f"{out}: {label}, {bank.nframes} frames @ {args.fps:g} fps, {len(bank.tracks)} bones")
    return 0


# --------------------------------------------------------------------------------------
# Blending between animations, aiming, engine slerp
#   SlerpQuaternion (0x4721f0), ApplyTrackRotationSlerp (0x471820), BindObjectAnimationTracks
#   (0x434a90), ApplyObjectAnimationFrame (0x471950), InterpolateHierarchyAnimationFrames
#   (0x4725b0), ComputePersoAimFrame (0x4b3260)
# --------------------------------------------------------------------------------------
def _acos_c(x):
    return math.acos(x) if -1.0 < x < 1.0 else 0.0


def slerp_engine(q1, q2, factor):
    """The engine's `SlerpQuaternion` (transcribed from the x87 code). q = (w, x, y, z), integer `factor`
    0..256 (t = factor/256, may exceed 256: extrapolation). This is **not** a standard slerp but a hybrid
    angle/axis interpolator. Returns its result without touching its inputs (the engine modifies
    q1/q2 in place when it flips a sign)."""
    w1, x1, y1, z1 = q1
    w2, x2, y2, z2 = q2
    th1, th2 = _acos_c(w1), _acos_c(w2)               # half angles (w = cos)
    s2, s1 = math.sin(th2), math.sin(th1)
    t = factor * 0.00390625
    u = 1.0 - t
    prod = s2 * s1
    dot = x1 * x2 + y1 * y2 + z1 * z2                 # dot product of the vector parts
    if prod != 0.0:
        dot /= prod                                   # cosine of the angle between the two axes
    half_pi = 1.5707963267948966
    if dot >= 0.0:
        if abs(th2 - th1) > half_pi:                  # half angles too far apart: flip one quaternion
            if w1 < 0.0:
                w1, s1 = -w1, -s1
            else:
                w2, s2 = -w2, -s2
        ow = t * w2 + u * w1                          # w interpolated LINEARLY
    else:
        dot = -dot                                    # 0x472315: the engine stores -dot
        if w1 * w2 < 0.0:
            if w1 >= 0.0:
                w2, s2 = -w2, -s2
            else:
                w1, s1 = -w1, -s1
            ow = t * w2 + u * w1
        else:
            if th2 + th1 <= 1.5707964:
                th = t * th2 + u * th1                # angle interpolated linearly
            else:
                th = ((3.1415927 - th2) - th1) * t + th1
                x2, y2, z2 = -x2, -y2, -z2
            ow = math.cos(th)
    th_out = _acos_c(ow)
    if th_out == 0.0:
        return (ow, 0.0, 0.0, 0.0)
    phi = _acos_c(max(-1.0, min(1.0, dot)))           # angle between the axes
    so = math.sin(th_out)
    sp = math.sin(phi)
    if s1 == 0.0:
        c1, c2 = 0.0, ((so / s2) * math.sin(t * phi)) / sp if s2 and sp else 0.0
    elif s2 == 0.0:
        c1, c2 = ((so / s1) * math.sin(u * phi)) / sp if sp else 0.0, 0.0
    elif phi <= 0.1:                                  # nearly identical axes: linear mix
        c1, c2 = (so / s1) * u, (so / s2) * t
    else:                                             # slerp of the axes, scaled by sin(theta_out)
        c1 = math.sin(u * phi) / (s1 * (sp / so))
        c2 = math.sin(t * phi) / (s2 * (sp / so))
    return (ow, c1 * x1 + c2 * x2, c1 * y1 + c2 * y2, c1 * z1 + c2 * z2)


def qslerp_std(a, b, t):
    """Standard slerp (shortest path), to compare with `slerp_engine`."""
    d = sum(x * y for x, y in zip(a, b))
    if d < 0:
        b, d = tuple(-x for x in b), -d
    if d > 0.9995:
        r = tuple(x + (y - x) * t for x, y in zip(a, b))
        n = math.sqrt(sum(x * x for x in r))
        return tuple(x / n for x in r)
    th = math.acos(d)
    return tuple((math.sin((1 - t) * th) * x + math.sin(t * th) * y) / math.sin(th) for x, y in zip(a, b))


def qangle_deg(a, b):
    """Rotation angle (degrees) between two quaternions."""
    return 2 * math.degrees(math.acos(min(1.0, abs(sum(x * y for x, y in zip(a, b))))))


CROSSFADE_SPAN = 5.0        # BindObjectAnimationTracks: Perso+0x1E0 = 0x40A00000 (5 frames)


def crossfade_pose(from_bank, to_bank, from_frame, ratio):
    """Pose during a crossfade between two banks of the same rig (`ApplyTrackRotationSlerp`):
    for each bone, `slerp(key[from_frame] of the old animation, key 1 of the new one, ratio*255)`.
    `from_frame` = `Perso+0x1D8` (frozen frame of the old animation, clamped to [1, nFrames]), `ratio` = time/5.
    Returns {track_id: quaternion}."""
    alpha = int(ratio * 255.0)
    out = {}
    tb = to_bank.by_id()
    for tid, t_from in from_bank.by_id().items():
        t_to = tb.get(tid)
        if not t_to or not t_from.rot or not t_to.rot:
            continue
        q_old = t_from.rot[min(int(from_frame), len(t_from.rot) - 1)]
        q_new = t_to.rot[min(1, len(t_to.rot) - 1)]
        out[tid] = slerp_engine(q_old, q_new, alpha)
    return out


def crossfade_root_dy(from_track, to_track, from_frame, to_frame, t):
    """Root displacement during the crossfade (`InterpolateTrackDataDisplacement`): X and Z zero; Y = sum of the
    Y keys (offset +0x10 of key 1 = `pos[1].y` ...) of the new track up to `to_frame` minus that of the old one
    up to `from_frame`, spread over `CROSSFADE_SPAN` frames: Y speed = (Ynew - Yold) / 5 per frame."""
    ynew = sum(k[1] for k in to_track.pos[1:1 + int(to_frame)])
    yold = sum(k[1] for k in from_track.pos[1:1 + int(from_frame)])
    return (0.0, (ynew - yold) / CROSSFADE_SPAN * t, 0.0)


# --- aiming: 15-pose grid (ApplyObjectAnimationFrame, nodes flagged in table +0x54) ---------
# rotation keys 1..15 of the node's track, by (row B, column A); A = -90, -45, 0, +45, +90 (`sin`
# thresholds = +-0.7071), B = 0 (base), + (sin(B) > 0), - (sin(B) <= 0)
AIM15 = {("0", 90): 4, ("0", 45): 11, ("0", 0): 1, ("0", -45): 12, ("0", -90): 9,
         ("+", 90): 13, ("+", 45): 3, ("+", 0): 2, ("+", -45): 10, ("+", -90): 14,
         ("-", 90): 5, ("-", 45): 6, ("-", 0): 7, ("-", -45): 8, ("-", -90): 15}
AIM15_K_B = 256.0 * 6.0 / math.pi          # 0x4bc9f0 = 488.93: alpha_B = |ftol(B_rad * 488.93)|  (256 at 30 deg)
AIM15_K_A = 256.0 * 180.0 / (math.pi * 40)  # 0x4bc9f4 = 366.69: alpha_A = |ftol(A_rad * 366.69)| (256 at 40 deg)


def aim15_selection(a_rad, b_rad):
    """Picks the 4 keys (Qa, Qd, Qc, Qb) and the weights exactly like the engine. Returns
    (ka, kd, kc, kb, alpha_b, alpha_a); the result is `slerp(slerp(Qa,Qd,alpha_b), slerp(Qc,Qb,alpha_b), alpha_a)`."""
    sa, sb = math.sin(a_rad), math.sin(b_rad)
    if sa > 0.0:
        col = 45 if sa > 0.70710677 else 0
        prim, sec = (90, 45) if sa > 0.70710677 else (0, 45)
        near = (45, 90) if sa > 0.70710677 else (0, 45)
    else:
        near = (-45, -90) if sa < -0.70710677 else (0, -45)
    row = "+" if sb > 0.0 else "-"
    lo, hi = near
    ka, kd = AIM15[("0", lo)], AIM15[(row, lo)]
    kc, kb = AIM15[("0", hi)], AIM15[(row, hi)]
    ab = abs(int(b_rad * AIM15_K_B))
    aa = abs(int(a_rad * AIM15_K_A))
    if aa > 0x100:
        aa -= 0x100
    return ka, kd, kc, kb, ab, aa


def aim15_pose(rot_keys, a_rad, b_rad, weight=0.0, rest=None):
    """Quaternion of an aiming node (5 x 3 grid). `rot_keys` = the track's rotation keys (key 1..15).
    `weight` (Perso+0xB0, 0..1) then mixes with `rest` (key 1 of a type 0x11 animation) through
    `slerp(pose, rest, ftol(weight*256))` if `rest` is given."""
    ka, kd, kc, kb, ab, aa = aim15_selection(a_rad, b_rad)
    m1 = slerp_engine(rot_keys[ka], rot_keys[kd], ab)
    m2 = slerp_engine(rot_keys[kc], rot_keys[kb], ab)
    q = slerp_engine(m1, m2, aa)
    if rest is not None:
        q = slerp_engine(q, rest, int(weight * 256.0))
    return q


# --- NPC aiming: 3 x 3 blocks (ComputePersoAimFrame + InterpolateHierarchyAnimationFrames) --------------
def aim_block_offsets(nframes, h_deg, v_deg, n_blocks=9):
    """`ComputePersoAimFrame`: the aiming animation (type 0x12) is made of 9 blocks of `step = (nFrames+1)//9`
    frames (3 x 3 grid, block = 3*row + column). Vertical angle clamped to +-33 deg (>= 0: row 0, < 0: row 2),
    horizontal clamped to +-45 deg (>= 0: column 2, < 0: column 0). Returns (offsets, alpha_v, alpha_h) with
    offsets = {centre, vertical, horizontal, coin (corner)} in frames and alpha = weight 0..256."""
    v = max(-33.0, min(33.0, v_deg))
    h = max(-45.0, min(45.0, h_deg))
    vrow = 0 if v_deg >= 0 else 6
    hcol = 2 if h_deg >= 0 else 0
    step = (nframes + 1) // n_blocks
    off = {"centre": 4 * step, "horizontal": (hcol + 3) * step, "vertical": (vrow + 1) * step,
           "coin": (vrow + hcol) * step}
    av = min(256, max(0, int(abs(v * 256.0 / 33.0))))
    ah = min(256, max(0, int(abs(h * 256.0 / 45.0))))
    return off, av, ah


def aim_block_pose(rot_keys, frame, nframes, h_deg, v_deg):
    """`InterpolateHierarchyAnimationFrames`: a node's quaternion = 2 x 2 blend of the 4 neighbouring blocks."""
    off, av, ah = aim_block_offsets(nframes, h_deg, v_deg)
    f = int(frame)
    q_c, q_v = rot_keys[off["centre"] + f], rot_keys[off["vertical"] + f]
    q_h, q_x = rot_keys[off["horizontal"] + f], rot_keys[off["coin"] + f]
    return slerp_engine(slerp_engine(q_c, q_v, av), slerp_engine(q_h, q_x, av), ah)


def aim_block_delta(pos_keys, lo, hi, nframes, h_deg, v_deg):
    """`InterpolateTrackQuadBlend` (0x472820): root displacement of the "block" path (NPC aiming,
    `Perso+0x4E4` bit 2). Same structure as the pose (`aim_block_pose`), but **linear**: four displacements
    `root_delta(keys, lo + off, hi + off)` (centre, vertical, horizontal, corner), then
    `((H (256-av) + X av)/256 . ah + (C (256-av) + V av)/256 . (256-ah)) / 256`."""
    off, av, ah = aim_block_offsets(nframes, h_deg, v_deg)
    c, v, h, x = (root_delta(pos_keys, lo + off[k], hi + off[k]) for k in ("centre", "vertical", "horizontal", "coin"))
    return [(((h[i] * (256 - av) + x[i] * av) / 256.0) * ah + ((c[i] * (256 - av) + v[i] * av) / 256.0) * (256 - ah)) / 256.0
            for i in range(3)]


def cmd_quadblend(args):
    """Aiming banks (types 0x11/0x12) of a .ANI with the magnitude of their block root displacement."""
    d = open(_path(args.file, "ANIMS"), "rb").read()
    classes, _ = parse_ani(d)
    for cid, rs in classes:
        for r in rs:
            if r.kind != 0x12 or not r.bank:
                continue
            t = next((t for t in r.bank.tracks if t.pos), None)
            worst = 0.0
            for h in range(-45, 46, 15):
                for v in range(-33, 34, 11):
                    dl = aim_block_delta(t.pos, 0.0, 1.0, r.bank.nframes, h, v) if t else [0, 0, 0]
                    worst = max(worst, math.sqrt(sum(x * x for x in dl)))
            nz = sum(1 for k in (t.pos[1:] if t else []) if any(abs(x) > 1e-6 for x in k))
            print(f"class {cid} {r.name!r} frames={r.bank.nframes} step={(r.bank.nframes + 1) // 9} non-zero displacement keys={nz} "
                  f"max |delta| over the angle grid, window 0..1 = {worst:.3f}")
    return 0


def cmd_quadselftest(_args):
    """Self-test of the block root displacement: grid corners (weights 0/256), bilinearity, and a literal transcription of the engine arithmetic."""
    import random as _r
    _r.seed(11)
    bad = 0
    keys = [(_r.uniform(-5, 5), _r.uniform(-5, 5), _r.uniform(-5, 5)) for _ in range(40)]
    n = 35                                            # (n + 1) // 9 = 4
    step = (n + 1) // 9
    win = (1.0, 2.0)
    base = {k: root_delta(keys, win[0] + step * b, win[1] + step * b) for k, b in
            (("c", 4), ("top", 1), ("bot", 7), ("l", 3), ("r", 5), ("tl", 0), ("tr", 2), ("bl", 6), ("br", 8))}
    # corners: (h, v) -> block reached with weight 256/256
    for (h, v), (vert, hor, corner) in {(45, 33): ("top", "r", "tr"), (-45, 33): ("top", "l", "tl"),
                                        (45, -33): ("bot", "r", "br"), (-45, -33): ("bot", "l", "bl")}.items():
        got = aim_block_delta(keys, *win, n, h, v)
        if any(abs(got[i] - base[corner][i]) > 1e-9 for i in range(3)):
            bad += 1
            print("KO corner", (h, v))
    got = aim_block_delta(keys, *win, n, 0.0, 0.0)                     # weights 0/0: center
    if any(abs(got[i] - base["c"][i]) > 1e-9 for i in range(3)):
        bad += 1
        print("KO center")
    got = aim_block_delta(keys, *win, n, 0.0, 33.0)                    # alpha_v = 256, alpha_h = 0: vertical neighbour
    if any(abs(got[i] - base["top"][i]) > 1e-9 for i in range(3)):
        bad += 1
        print("KO vertical neighbour")
    got = aim_block_delta(keys, *win, n, 45.0, 0.0)                    # alpha_h = 256, alpha_v = 0: horizontal neighbour
    if any(abs(got[i] - base["r"][i]) > 1e-9 for i in range(3)):
        bad += 1
        print("KO horizontal neighbour")
    # literal transcription of the decompiled code (locals: 1=center +8, 2=vertical +0xA, 3=corner +0xC, 4=horizontal +0xE)
    for _ in range(300):
        h, v = _r.uniform(-60, 60), _r.uniform(-50, 50)
        lo = _r.uniform(0, 3)
        off, av, ah = aim_block_offsets(n, h, v)
        l1, l2, l3, l4 = (root_delta(keys, lo + off[k], lo + 1 + off[k]) for k in ("centre", "vertical", "coin", "horizontal"))
        f4 = f5 = float(256 - av); f3 = f6 = float(av); f7 = float(ah); f8 = float(256 - ah)
        lit = [((l4[i] * f5 + l3[i] * f6) * 0.00390625 * f7 + (l1[i] * f4 + l2[i] * f3) * 0.00390625 * f8) * 0.00390625 for i in range(3)]
        got = aim_block_delta(keys, lo, lo + 1, n, h, v)
        if any(abs(got[i] - lit[i]) > 1e-9 for i in range(3)):
            bad += 1
            print("KO transcription", h, v)
            break
    # same as the normal path when the descriptor is null (SetObjectAnimation, factor > 1)
    z = root_delta(keys, 2.0, 3.5)
    off0 = root_delta(keys, 2.0 + 0, 3.5 + 0)
    if any(abs(z[i] - off0[i]) > 1e-12 for i in range(3)):
        bad += 1
    print("block root displacement self-test:", "OK" if not bad else f"{bad} failure(s)")
    return 1 if bad else 0


def cmd_blend(args):
    """Statistics of the engine slerp on consecutive keys of a bank (.CTL/.ANI/.3DA)."""
    path = _path(args.file, "ANIMS")
    d = open(path, "rb").read()
    banks = []
    if path.lower().endswith(".ani"):
        classes, _ = parse_ani(d)
        banks = [r.bank for _, rs in classes for r in rs if r.bank]
    elif path.lower().endswith(".ctl"):
        banks = [e.bank for e in parse_ctl(d).entries() if e.bank and not e.bank_shared_with]
    else:
        banks = [parse_3da(d)]
    devs, norms = [], []
    for b in banks:
        for t in b.tracks:
            for k in range(1, len(t.rot) - 1):
                q1 = tuple(x / math.sqrt(sum(y * y for y in t.rot[k])) for x in t.rot[k])
                q2 = tuple(x / math.sqrt(sum(y * y for y in t.rot[k + 1])) for x in t.rot[k + 1])
                for f in (64, 128, 192):
                    r = slerp_engine(q1, q2, f)
                    norms.append(abs(math.sqrt(sum(x * x for x in r)) - 1.0))
                    devs.append(qangle_deg(r, qslerp_std(q1, q2, f / 256.0)))
    devs.sort(), norms.sort()
    n = len(devs)
    print(f"{os.path.basename(path)}: {len(banks)} banks, {n} interpolations (consecutive keys, t = 1/4, 1/2, 3/4)")
    print(f"  |norm-1|: median {norms[n // 2]:.1e}, p99 {norms[int(n * .99)]:.1e}, max {norms[-1]:.1e}")
    print(f"  gap to standard slerp (deg): median {devs[n // 2]:.3f}, p99 {devs[int(n * .99)]:.2f}, max {devs[-1]:.2f}")
    return 0


def cmd_blendselftest(_args):
    """Self-test of blending: slerp end points, key k at each corner of the aim grid, 3 x 3 blocks."""
    bad = 0
    random_q = []
    import random as _r
    _r.seed(7)
    for _ in range(2000):
        q = [_r.gauss(0, 1) for _ in range(4)]
        n = math.sqrt(sum(x * x for x in q))
        random_q.append(tuple(x / n for x in q))
    for i in range(0, 2000, 2):
        a, b = random_q[i], random_q[i + 1]
        if qangle_deg(slerp_engine(a, b, 0), a) > 0.05 or qangle_deg(slerp_engine(a, b, 256), b) > 0.05:
            bad += 1
    if bad:
        print("KO slerp end points:", bad)
    # aim grid: 15 distinct keys, each reached at a corner (alphas 0 or 256)
    keys = [(1.0, 0.0, 0.0, 0.0)] + [tuple(v / math.sqrt(sum(x * x for x in (math.cos(k * 0.2), math.sin(k * 0.2), 0, 0)))
                                          for v in (math.cos(k * 0.2), math.sin(k * 0.2), 0.0, 0.0)) for k in range(1, 16)]
    if sorted(AIM15.values()) != list(range(1, 16)):
        bad += 1
        print("KO AIM15 is not a permutation of 1..15")
    d = math.radians
    for (row, col), kidx in AIM15.items():
        # angle A for the column, B for the row (B=0: sinB <= 0 but alpha_b = 0 -> base row)
        a = {0: 0.0, 45: d(30), -45: d(-30), 90: d(75), -90: d(-75)}[col]
        sel = aim15_selection(a, 0.0)
        if row == "0" and col == 0 and (sel[0], sel[4]) != (1, 0):
            bad += 1
            print("KO center key", sel)
    ka, kd, kc, kb, ab, aa = aim15_selection(0.0, 0.0)
    if (ka, kd, kc, kb, ab, aa) != (1, 7, 12, 8, 0, 0):
        bad += 1
        print("KO grid at rest", (ka, kd, kc, kb, ab, aa))
    if aim15_selection(math.radians(80), 0.3)[:4] != (11, 3, 4, 13):
        bad += 1
        print("KO extreme A+, B+", aim15_selection(math.radians(80), 0.3))
    pose = aim15_pose(keys, 0.0, 0.0)
    if qangle_deg(pose, keys[1]) > 0.05:
        bad += 1
        print("KO rest pose != key 1")
    off, av, ah = aim_block_offsets(9, 22.5, -16.5)
    if off != {"centre": 4, "horizontal": 5, "vertical": 7, "coin": 8} or (av, ah) != (128, 128):
        bad += 1
        print("KO 3x3 blocks", off, av, ah)
    print("blend self-test:", "OK" if not bad else f"{bad} failure(s)")
    return 1 if bad else 0


def cmd_rootmotion(args):
    """Root displacement of each animation of a .ANI / .CTL, in the animation frame then in the world
    for a given heading (`--yaw`, degrees). Forward = -Z in the animation."""
    path = _path(args.file, "ANIMS")
    d = open(path, "rb").read()
    banks = []
    if path.lower().endswith(".ani"):
        classes, _ = parse_ani(d)
        for _, rs in classes:
            for r in rs:
                if r.bank:
                    banks.append((f"{r.name}#{r.id}", r.bank))
    elif path.lower().endswith(".ctl"):
        for e in parse_ctl(d).entries():
            if e.bank and not e.bank_shared_with:
                banks.append((cstr(e.name) if e.name else f"{e.id:#x}", e.bank))
    else:
        banks.append((os.path.basename(path), parse_3da(d)))
    m = perso_matrix(args.rotx, args.yaw, args.rotz)
    cls = collections.Counter()
    for name, b in banks:
        tr = [t for t in b.tracks if t.pos]
        if not tr:
            cls["sans piste de translation"] += 1
            continue
        delta = root_delta(tr[0].pos, 0.0, float(b.nframes))
        horiz = math.hypot(delta[0], delta[2])
        kind = "immobile" if horiz < 1.0 else ("avant (-Z)" if abs(delta[2]) >= abs(delta[0]) and delta[2] < 0 else
                                                "arriere (+Z)" if abs(delta[2]) >= abs(delta[0]) else "lateral (X)")
        cls[kind] += 1
        if args.list:
            w = world_delta(delta, m)
            print(f"{name:14s} {b.nframes:4d} i  anim=({delta[0]:8.1f},{delta[1]:8.1f},{delta[2]:8.1f})  "
                  f"world@{args.yaw:g}=({w[0]:8.1f},{w[1]:8.1f},{w[2]:8.1f})  {horiz / 39.37:5.2f} m  {kind}")
    print(f"{os.path.basename(path)} : {len(banks)} animations ; " + ", ".join(f"{k}: {v}" for k, v in cls.most_common()))
    return 0


def cmd_rootselftest(_args):
    """Self-test of root motion: (1) `euler_matrix`: proper rotation, identity at 0, and for a pure yaw
    `(0,0,-1).M = (sin, 0, -cos)`; (2) the 4 headings 0/90/180/270 set by `UpdateCharacterMovement` from the sign
    of dz / dx give -Z / +X / +Z / -X; (3) `root_delta`: exact integral on known keys."""
    bad = 0
    for a in range(0, 360, 15):
        m = perso_matrix(0, a, 0)
        det = (m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
               m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]))
        f = forward_vector(a)
        e = (math.sin(math.radians(a)), 0.0, -math.cos(math.radians(a)))
        if abs(det - 1) > 1e-9 or max(abs(f[i] - e[i]) for i in range(3)) > 1e-9:
            bad += 1
            print("KO heading", a, det, f, e)
    for a, want in ((0, (0, 0, -1)), (90, (1, 0, 0)), (180, (0, 0, 1)), (270, (-1, 0, 0))):
        f = forward_vector(a)
        if max(abs(f[i] - want[i]) for i in range(3)) > 1e-9:
            bad += 1
            print("KO axis", a, f, want)
    ident = euler_matrix(0, 0, 0)
    if ident != [[1, 0, 0], [0, 1, 0], [0, 0, 1]]:
        bad += 1
        print("KO identity", ident)
    keys = [(0, 0, 0), (1, 0, 0), (0, 2, 0), (0, 0, 4)]                   # key 0 = absolute position (ignored)
    tests = (((0.0, 3.0), (1.0, 2.0, 4.0)), ((0.5, 1.5), (0.5, 1.0, 0.0)), ((1.25, 1.75), (0.0, 1.0, 0.0)),
             ((2.5, 3.0), (0.0, 0.0, 2.0)), ((0.0, 0.0), (0.0, 0.0, 0.0)))
    for (lo, hi), want in tests:
        g = root_delta(keys, lo, hi)
        if max(abs(g[i] - want[i]) for i in range(3)) > 1e-9:
            bad += 1
            print("KO root_delta", lo, hi, g, want)
    print("root motion self-test:", "OK" if not bad else f"{bad} failure(s)")
    return 1 if bad else 0


def cmd_selftest(args):
    model = args.model or os.path.join(DEFAULT_GAME_DIR, "MESHES", "PERSOS", "KAI_FN.3DO")
    tmp = os.path.join(os.environ.get("TMPDIR", "/tmp"), "ani_ctl_selftest.gltf")
    total = worst = 0
    for f in ("policier.ani", "braqueur.ani", "passantH.ani"):
        d = open(os.path.join(DEFAULT_GAME_DIR, "ANIMS", f), "rb").read()
        classes, _ = parse_ani(d)
        for _, rs in classes:
            for r in rs:
                if r.bank and len(r.bank.tracks) == 19:
                    worst = max(worst, selftest(model, r.bank, tmp))
                    total += 1
    print(f"{total} animations: max gap engine FK / glTF FK = {worst:.2e}")
    return 0 if worst < 1e-2 else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("verify"); p.add_argument("files", nargs="*"); p.set_defaults(fn=cmd_verify)
    p = sub.add_parser("ani"); p.add_argument("file"); p.set_defaults(fn=cmd_ani)
    p = sub.add_parser("ctl"); p.add_argument("file"); p.add_argument("--entries", metavar="TABLE"); p.add_argument("--decode", action="store_true", help="decode flags, mask, blocks")
    p.add_argument("--profiles", action="store_true", help="show the fight profiles (0x9C)")
    p.set_defaults(fn=cmd_ctl)
    p = sub.add_parser("hitside"); p.add_argument("file", nargs="?", default="braqueur.ani"); p.add_argument("-n", type=int, default=20000); p.set_defaults(fn=cmd_hitside)
    p = sub.add_parser("gltf")
    p.add_argument("model"); p.add_argument("--ani"); p.add_argument("--rec", type=int, default=0)
    p.add_argument("--ctl"); p.add_argument("--move"); p.add_argument("--3da", dest="da3")
    p.add_argument("-o", "--out"); p.add_argument("--fps", type=float, default=30.0)
    p.add_argument("--root-motion", action="store_true"); p.add_argument("--no-textures", action="store_true")
    p.set_defaults(fn=cmd_gltf)
    p = sub.add_parser("selftest"); p.add_argument("model", nargs="?"); p.set_defaults(fn=cmd_selftest)
    p = sub.add_parser("rootmotion"); p.add_argument("file"); p.add_argument("--yaw", type=float, default=0.0)
    p.add_argument("--rotx", type=float, default=0.0); p.add_argument("--rotz", type=float, default=0.0)
    p.add_argument("--list", action="store_true"); p.set_defaults(fn=cmd_rootmotion)
    p = sub.add_parser("rootselftest"); p.set_defaults(fn=cmd_rootselftest)
    p = sub.add_parser("blend"); p.add_argument("file"); p.set_defaults(fn=cmd_blend)
    p = sub.add_parser("blendselftest"); p.set_defaults(fn=cmd_blendselftest)
    p = sub.add_parser("quadblend"); p.add_argument("file"); p.set_defaults(fn=cmd_quadblend)
    p = sub.add_parser("quadselftest"); p.set_defaults(fn=cmd_quadselftest)
    args = ap.parse_args(argv)
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
