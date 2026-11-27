#!/usr/bin/env python3
"""Reader/checker for Omikron: The Nomad Soul's `SCPTDATA\\*.SCX` files (loader `LoadSCXScene` (0x449750)).

An SCX file = 0x10-byte header, **payload** (`payloadSize` bytes, read in one block by the loader),
then a **chunk area** read sequentially with `fread` from the same handle (3D sounds, animation
banks, wav, 3DO models, camera). Each chunk has a small prefix {file_offset, size[, texture_size]}.
The chunk order follows the payload record order.

This module:
- splits the payload into `0xDEAD000x` records exactly like the loader
  (unknown tag = skip **one dword** and read a tag again);
- checks that the payload and the chunk area are fully consumed;
- decodes the scene objects (sequence instances, steps, commands, parameter pool, name tables),
  nodes, textures, camera (`ParseCameraFile`) and 3D sounds (`Load3DSoundParameterFile`).

Usage:
    python3 tools/ref/scx.py verify [SCPTDATA]        # the 220 files
    python3 tools/ref/scx.py show FILE.SCX            # readable summary
    python3 tools/ref/scx.py dump FILE.SCX            # objects, steps, commands and parameters
    python3 tools/ref/scx.py camera FILE.SCX          # camera editings / shots / keys
    python3 tools/ref/scx.py links [SCPTDATA]         # linked object pairs, initial active member, flags +0x1E / +0x5C
"""
from __future__ import annotations

import argparse
import glob
import os
import struct
import sys
from dataclasses import dataclass, field

DEFAULT_GAME_DIR = os.environ.get("OMIKRON_GAME_DIR", "")

MAGIC = 0x00DEAD00
VERSION = 5
END_TAG = 0xDEADFFFF

# tag -> (name, entry size in bytes)
TAG_SOUND3D, TAG_ANIM, TAG_OBJECTS, TAG_WAV, TAG_SPRITES, TAG_MODELS, TAG_NODES, TAG_TEXTURES, \
    TAG_FLAG8, TAG_CAMERA = (0xDEAD0000, 0xDEAD0001, 0xDEAD0002, 0xDEAD0003, 0xDEAD0004,
                             0xDEAD0005, 0xDEAD0006, 0xDEAD0007, 0xDEAD0008, 0xDEAD000A)
ENTRY_SIZE = {TAG_SOUND3D: 0x20, TAG_ANIM: 0x24, TAG_WAV: 0x1A, TAG_SPRITES: 0x24, TAG_MODELS: 0x1C,
              TAG_NODES: 0xC6 * 4, TAG_TEXTURES: 0x20}
OBJECT_SIZE = 0x64
STEP_SIZE = 0x18
NAME_SIZE = 0x15


def u32(d, o):
    return struct.unpack_from("<I", d, o)[0]


def i32(d, o):
    return struct.unpack_from("<i", d, o)[0]


def u16(d, o):
    return struct.unpack_from("<H", d, o)[0]


def cstr(b):
    return bytes(b).split(b"\0")[0].decode("latin1")


class ScxError(Exception):
    pass


# --------------------------------------------------------------------------------------------
# Decoded structures
# --------------------------------------------------------------------------------------------
@dataclass
class Record:
    tag: int
    offset: int                 # file offset of the tag
    count: int = 0
    end: int = 0                # file offset after the last byte the loader consumes
    skipped: int = 0            # number of dwords skipped right after (unknown tags)


@dataclass
class Chunk:
    kind: str                   # 3DP / 3DA / WAV / SPR / 3DO / CAM
    index: int
    offset: int                 # file offset of the prefix
    size: int                   # size of the main chunk
    extra: int = 0              # size of the texture stream (SPR/3DO)
    data_offset: int = 0
    riff_ok: bool = True        # WAV: RIFF size field matches the chunk size

    @property
    def end(self):
        return self.data_offset + self.size + self.extra


@dataclass
class ScriptObject:
    """Scene object = persistent sequence instance (0x64 bytes)."""
    index: int
    raw: bytes
    link_name: str | None       # scene object it is linked to (flag byte + 0x15 name)
    steps: list                 # [(code, sub, param_index, next_index, limit, counter)] steps (0x18)
    commands: list              # same for the chained commands
    names1: list                # script object name table 1
    names2: list                # name table 2

    def f(self, off):
        return u32(self.raw, off)


@dataclass
class Scx:
    path: str
    data: bytes
    payload_size: int
    version: int
    header_dw2: int
    records: list = field(default_factory=list)
    chunks: list = field(default_factory=list)
    entries: dict = field(default_factory=dict)        # tag -> list of bytes (fixed entries)
    objects: list = field(default_factory=list)
    params: list = field(default_factory=list)         # parameter pool (dwords)
    camera: bytes | None = None
    camera_file: 'CameraFile | None' = None
    total_skipped: int = 0



# command code -> (handler name, parameter count seen on disk or None)
COMMANDS = {
    0x1000001: ("SetScriptActiveCameraByName", None),
    0x1000002: ("Script_InterpolateCameras", None),
    0x2000004: ("Script_SelectBodyAnimation", 10),
    0x200002A: ("Script_SelectRelativeBodyAnimation", 12),
    0x3000008: ("Script_MoveObjectOnPath", 15),
    0x300001A: ("Script_AnimationFromExternalScene", None),
    0x3000021: ("Script_MorphObject", None),
    0x3000023: ("Script_ScaleObjectX", 7),
    0x3000024: ("Script_ScaleObjectY", 7),
    0x3000025: ("Script_ScaleObjectZ", 7),
    0x300002B: ("Script_SwapObject", None),
    0x4000011: ("Script_ChainObjects", None),
    0x4000020: ("Script_MorphPaletteSprite", None),
    0x400000C: ("sprite 0x0C", 2),
    0x400000D: ("sprite 0x0D", None),
    0x400001B: ("sprite 0x1B", 6),
    0x400001C: ("sprite 0x1C", 6),
    0x400001D: ("sprite 0x1D", 6),
    0x400001F: ("sprite 0x1F", 1),
    0x4000028: ("sprite 0x28", 4),
    0x4000029: ("sprite 0x29", 2),
    0x5000014: ("Script_PlaySound", 4),
    0x5000015: ("Script_PlaySyncSound", 5),
    0x5000016: ("Script_StopSound", 2),
    0x6000017: ("Script_WaitForElapsedTime", 2),
    0x6000027: ("Script_SendMessage", None),
}

# Parameter meanings. kind: obj = index in node name table 1; obj? = same or -1 (none); int = integer;
# flag = 0/1; f = float; fstate = run state (float, 0 on disk unless an initial value); zero = always 0 on disk
# (unused or state); sprite = index in the sprite table; anim/wav/path = index in the matching array.
SLOTS = {
    0x2000004: [("objet", "obj"), ("animation", "anim"), ("image_prec", "fstate"), ("image", "fstate"), ("rot_x", "f"), ("lacet", "f"),
                ("rot_z", "f"), ("dx_cm", "f"), ("dy_cm", "f"), ("dz_cm", "f")],
    0x200002A: [("objet", "obj"), ("animation", "anim"), ("image_prec", "fstate"), ("image", "fstate"), ("rot_x", "f"), ("lacet", "angle"),
                ("rot_z", "f"), ("chemin_fichier", "path"), ("chemin", "int"), ("dx_cm", "f"), ("dy_cm", "f"), ("dz_cm", "f")],
    0x3000008: [("objet", "obj"), ("fichier_3dp", "path"), ("chemin", "int"), ("interpolation", "interp"), ("sens", "flag"), ("relatif", "flag"),
                ("duree_images", "f"), ("position", "fstate"), ("position_prec", "fstate"), ("origine_x", "zero"), ("origine_y", "zero"),
                ("origine_z", "zero"), ("rot_x", "f"), ("lacet", "f"), ("rot_z", "f")],
    0x3000023: [("objet", "obj"), ("mode", "int"), ("echelle_debut", "f"), ("echelle_fin", "f"), ("echelle", "f"), ("duree_images", "f"), ("ecoule", "zero")],
    0x3000024: [("objet", "obj"), ("mode", "int"), ("echelle_debut", "f"), ("echelle_fin", "f"), ("echelle", "f"), ("duree_images", "f"), ("ecoule", "zero")],
    0x3000025: [("objet", "obj"), ("mode", "int"), ("echelle_debut", "f"), ("echelle_fin", "f"), ("echelle", "f"), ("duree_images", "f"), ("ecoule", "zero")],
    0x5000014: [("wav", "wav"), ("drapeaux", "int"), ("deja_joue", "zero"), ("emetteur", "obj?")],
    0x5000015: [("wav", "wav"), ("instant", "fstate"), ("inutilise", "any"), ("etat", "zero"), ("emetteur", "obj?")],
    0x5000016: [("wav", "wav"), ("emetteur", "obj?")],
    0x6000017: [("duree_images", "f"), ("ecoule", "zero")],
    0x400000C: [("sprite", "sprite"), ("type", "int")],
    0x400001B: [("sprite", "sprite"), ("debut", "f"), ("fin", "f"), ("courant", "f"), ("duree_images", "f"), ("ecoule", "zero")],
    0x400001C: [("sprite", "sprite"), ("debut", "f"), ("fin", "f"), ("courant", "f"), ("duree_images", "f"), ("ecoule", "zero")],
    0x400001D: [("sprite", "sprite"), ("debut_deg", "f"), ("fin_deg", "f"), ("courant_deg", "f"), ("duree_images", "f"), ("ecoule", "zero")],
    0x400001F: [("sprite", "sprite")],
    0x4000028: [("sprite", "sprite"), ("position_xyz", "sprite"), ("duree_images", "f"), ("ecoule", "zero")],
    0x4000029: [("sprite", "sprite"), ("image", "int")],
    # never on disk (meaning read from the handlers, not checked against data)
    0x1000001: [("camera", "int")],
    0x1000002: [("camera_a", "int"), ("camera_b", "int"), ("duree_images", "f"), ("ecoule", "f")],
    0x300001A: [("scene_externe", "int"), ("objet", "obj"), None, None, None, None, ("duree_images", "f"), ("ecoule", "f")],
    0x3000021: [("objet", "obj"), ("morph", "int"), ("duree_images", "f"), ("ecoule", "f")],
    0x300002B: [("objet_a", "obj"), ("objet_b", "obj")],
    0x4000011: [("objet_deplace", "obj"), ("objet_cible", "obj"), ("vx", "f"), ("vy", "f"), ("vz", "f"), ("duree_images", "f"), ("ecoule", "f")],
    0x4000020: [("sprite", "sprite"), ("palette_a", "int"), ("palette_b", "int"), None, ("duree_images", "f"), ("ecoule", "f")],
    0x6000027: [("texture_message", "int")],
}


def slot_ok(kind, v, o):
    """Checks a parameter against its `kind` (see SLOTS). Returns True if plausible."""
    f = struct.unpack("<f", struct.pack("<I", v))[0]
    isfloat = v == 0 or (0x00800000 <= v < 0x7F800000 or 0x80800000 <= v < 0xFF800000)
    if kind == "obj":
        return v < len(o.names1)
    if kind == "obj?":
        return v == 0xFFFFFFFF or v < len(o.names1)
    if kind in ("anim", "wav", "path", "sprite", "int"):
        return v < 0x10000 or v >= 0xFFFF0000
    if kind == "flag":
        return v in (0, 1)
    if kind == "interp":
        return v in (1, 2)
    if kind in ("f", "fstate"):
        return isfloat and abs(f) < 1e7
    if kind == "angle":                       # float; 3 commands of banque.SCX hold 2^32 (= (float)0xFFFFFFFF, editor artifact)
        return slot_ok("f", v, o) or v == 0x4F800000
    if kind == "zero":
        return v == 0
    return True


# --------------------------------------------------------------------------------------------
# Parsing
# --------------------------------------------------------------------------------------------
def parse(path: str) -> Scx:
    d = open(path, "rb").read()
    if len(d) < 0x10 or u32(d, 0) != MAGIC:
        raise ScxError("magic 0x00DEAD00 absent")
    if u32(d, 4) != VERSION:
        raise ScxError(f"version {u32(d, 4)} != 5")
    psz = u32(d, 0xC)
    s = Scx(path, d, psz, VERSION, u32(d, 8))
    pay_end = 0x10 + psz
    if pay_end > len(d):
        raise ScxError("charge utile tronquee")
    p = 0x10
    while True:
        if p + 4 > pay_end:
            raise ScxError("depassement de la charge utile avant 0xDEADFFFF")
        tag = u32(d, p)
        rec = Record(tag, p)
        p += 4
        if tag == END_TAG:
            rec.end = p
            s.records.append(rec)
            break
        if p >= pay_end:                      # loader test: cursor >= end
            raise ScxError(f"tag {tag:#x} au bord de la charge utile")
        if tag == TAG_OBJECTS:
            p = _parse_objects(s, d, p, rec)
        elif tag in (TAG_SOUND3D, TAG_ANIM, TAG_WAV, TAG_SPRITES, TAG_MODELS, TAG_NODES, TAG_TEXTURES):
            n = u32(d, p)
            sz = ENTRY_SIZE[tag]
            rec.count = n
            s.entries[tag] = [d[p + 4 + i * sz: p + 4 + (i + 1) * sz] for i in range(n)]
            p += 4 + n * sz
        elif tag in (TAG_FLAG8, TAG_CAMERA):
            pass                               # no data in the payload
        else:
            # the loader does not recognize this dword: `g_pScxRecordCursor = _DstBuf + 1` -> skip 1 dword
            s.total_skipped += 1
            if s.records and s.records[-1].tag != -1:
                s.records[-1].skipped += 1
            continue
        rec.end = p
        s.records.append(rec)
    if p != pay_end:
        raise ScxError(f"charge utile : fin en {p:#x}, attendu {pay_end:#x}")
    _parse_chunks(s, d, pay_end)
    if s.camera is not None:
        s.camera_file = parse_camera(s.camera)
    return s


def _parse_objects(s: Scx, d: bytes, p: int, rec: Record) -> int:
    n = u32(d, p)
    p += 4
    rec.count = n
    obj_raw = [d[p + i * OBJECT_SIZE: p + (i + 1) * OBJECT_SIZE] for i in range(n)]
    p += n * OBJECT_SIZE
    nparam = u32(d, p)
    p += 4
    s.params = list(struct.unpack_from(f"<{nparam}I", d, p))
    p += nparam * 4
    for i, raw in enumerate(obj_raw):
        link = None
        if d[p] != 0:
            link = cstr(d[p + 1:p + 0x16])
            p += 0x16
        else:
            p += 1
        nsteps, ncmd = u32(raw, 0x20), u32(raw, 0x2C)
        steps = [struct.unpack_from("<6I", d, p + k * STEP_SIZE) for k in range(nsteps)]
        p += nsteps * STEP_SIZE
        cmds = [struct.unpack_from("<6I", d, p + k * STEP_SIZE) for k in range(ncmd)]
        p += ncmd * STEP_SIZE
        tabs = []
        for _ in range(2):
            m = u32(d, p)
            p += 4 + m * 8
            tabs.append([cstr(d[p + k * NAME_SIZE: p + (k + 1) * NAME_SIZE]) for k in range(m)])
            p += m * NAME_SIZE
        s.objects.append(ScriptObject(i, raw, link, steps, cmds, tabs[0], tabs[1]))
    return p


def _tex_stream_size(d: bytes, start: int) -> int:
    """Size of the texture stream after a `.3DO`: sum of (palette + data)."""
    root = u32(d, start + 8)
    ntex = u32(d, start + root + 0xD0)
    tex_t = u32(d, start + 0xC)
    tot = 0
    for k in range(ntex):
        e = start + tex_t + k * 0x50
        tot += (1 << d[e + 0x48]) * 3 + u32(d, e + 0x3C)
    return tot


def _parse_sound3d_blob(d: bytes, q: int):
    """`Load3DSoundParameterFile`: u32 n; n x { 0x14 B, u32, u32 m, m x 0x20 B }. Returns (list, end)."""
    n = u32(d, q)
    q += 4
    out = []
    for _ in range(n):
        head = d[q:q + 0x14]
        v1 = u32(d, q + 0x14)
        m = u32(d, q + 0x18)
        q += 0x1C
        subs = [struct.unpack_from("<8I", d, q + k * 0x20) for k in range(m)]
        q += m * 0x20
        out.append((head, v1, subs))
    return out, q


def _check_wav(d: bytes, start: int, size: int, i: int) -> bool:
    """`CreateSoundBuffer` reads `RIFF`+size+`WAVEfmt `+fmt size, the PCM format, then skips chunks up to
    `data` and reads its data: the block must end exactly at the end of the `data` chunk.
    Returns False if the RIFF size field (+4) is not `size - 8` (2 files: stale field)."""
    if d[start:start + 4] != b"RIFF" or d[start + 8:start + 16] != b"WAVEfmt ":
        raise ScxError(f"WAV{i} : en-tete RIFF/WAVEfmt absent")
    o = start + 12
    end = start + size
    while o + 8 <= end:
        cid, sz = d[o:o + 4], u32(d, o + 4)
        o += 8 + sz
        if cid == b"data":
            break
    else:
        raise ScxError(f"WAV{i} : bloc data introuvable")
    if o != end:
        raise ScxError(f"WAV{i} : fin du bloc data {o - start} != taille du bloc {size}")
    return u32(d, start + 4) + 8 == size


def _parse_chunks(s: Scx, d: bytes, q: int):
    def prefix(nb, tag):
        nonlocal q
        if q + nb > len(d):
            raise ScxError("bloc tronque (prefixe)")
        vals = struct.unpack_from(f"<{nb // 4}I", d, q)
        if vals[0] != q:
            raise ScxError(f"prefixe en {q:#x} : offset annonce {vals[0]:#x} != position")
        return vals

    for rec in s.records:
        tag = rec.tag
        if tag in (TAG_SOUND3D, TAG_ANIM, TAG_WAV):
            kind = {TAG_SOUND3D: "3DP", TAG_ANIM: "3DA", TAG_WAV: "WAV"}[tag]
            for i in range(rec.count):
                a, b = prefix(8, tag)
                c = Chunk(kind, i, q, b, 0, q + 8)
                if q + 8 + b > len(d):
                    raise ScxError(f"bloc {kind}{i} depasse le fichier")
                if kind == "3DP":
                    _, e = _parse_sound3d_blob(d, q + 8)
                    if e - (q + 8) != b:
                        raise ScxError(f"3DP{i} : taille annoncee {b} != {e - q - 8}")
                elif kind == "WAV":
                    c.riff_ok = _check_wav(d, q + 8, b, i)
                s.chunks.append(c)
                q += 8 + b
        elif tag in (TAG_SPRITES, TAG_MODELS):
            for i in range(rec.count):
                if tag == TAG_SPRITES:
                    a, b, ex = prefix(12, tag)
                    hdr = 12
                else:
                    a, b = prefix(8, tag)
                    ex = None
                    hdr = 8
                start = q + hdr
                if d[start:start + 4] != b"OD3X":
                    raise ScxError(f"modele {i} : magic 3DO absent en {start:#x}")
                calc = _tex_stream_size(d, start)
                if ex is None:
                    ex = calc
                elif ex != calc:
                    raise ScxError(f"modele {i} : flux de textures annonce {ex} != calcule {calc}")
                c = Chunk("SPR" if tag == TAG_SPRITES else "3DO", i, q, b, ex, start)
                s.chunks.append(c)
                q = start + b + ex
        elif tag == TAG_CAMERA:
            a, b = prefix(8, tag)
            s.camera = d[q + 8:q + 8 + b]
            s.chunks.append(Chunk("CAM", 0, q, b, 0, q + 8))
            q += 8 + b
    if q != len(d):
        raise ScxError(f"zone de blocs : fin en {q:#x}, fichier de {len(d):#x} octets")



# --------------------------------------------------------------------------------------------
# Camera file (`ParseCameraFile` (0x49eef0), chunk 0xDEAD000A)
# --------------------------------------------------------------------------------------------
@dataclass
class CamState:            # A, 0x34: camera state
    id: int
    name: str
    pos: tuple
    target: tuple
    roll: float
    fov: float


@dataclass
class CamKey:              # B, 0x1C: key (time, state)
    id: int
    state_id: int
    time: float
    extra: tuple           # 3 floats (0 in all shipped data)


@dataclass
class CamShot:             # C, 0x18: shot = sequence of keys
    id: int
    name: str
    key_ids: list


@dataclass
class CamEditing:          # D, 0x20: editing = sequence of shots, tied to a script object
    key: int               # byte +0x00: editing key (`FindCameraEditingByKey`)
    name: str
    duration: int
    object_id: int         # +0x1C: scene object id (`FindObjectById`: object+0x1A)
    shot_ids: list


@dataclass
class CameraFile:
    version: int
    header_tail: tuple     # dwords +0x14..+0x23: overwritten by the loader (pointers), editor leftovers
    states: list
    keys: list
    shots: list
    editings: list


def parse_camera(c: bytes) -> CameraFile:
    """Decodes the camera file and checks that it is exactly consumed and that every reference
    (key -> state, shot -> keys, editing -> shots) resolves, as `ParseCameraFile` does."""
    if len(c) < 0x24:
        raise ScxError("camera : fichier trop court")
    ver, nA, nB, nC, nD = struct.unpack_from("<5I", c, 0)
    if ver != 3:
        raise ScxError(f"camera : version {ver} != 3")
    o = 0x24
    states = []
    for i in range(nA):
        b = c[o + i * 0x34:o + (i + 1) * 0x34]
        f = struct.unpack_from("<8f", b, 0x10)
        states.append(CamState(u32(b, 0), cstr(b[4:0x10]), f[0:3], f[3:6], f[6], f[7]))
    o += nA * 0x34
    keys = []
    for i in range(nB):
        b = c[o + i * 0x1C:o + (i + 1) * 0x1C]
        keys.append(CamKey(u32(b, 0), u32(b, 4), struct.unpack_from("<f", b, 8)[0],
                           struct.unpack_from("<3f", b, 0xC)))
    o += nB * 0x1C
    c_off = o
    o += nC * 0x18
    counts_c = [u16(c, c_off + i * 0x18 + 0x0E) for i in range(nC)]
    shots = []
    for i in range(nC):
        b = c[c_off + i * 0x18:c_off + (i + 1) * 0x18]
        n = counts_c[i]
        ids = list(struct.unpack_from(f"<{n}I", c, o)) if n else []
        o += n * 4
        shots.append(CamShot(u32(b, 0), cstr(b[4:0x0E]), ids))
    d_off = o
    o += nD * 0x20
    editings = []
    for i in range(nD):
        b = c[d_off + i * 0x20:d_off + (i + 1) * 0x20]
        n = u16(b, 0x0C)
        ids = list(struct.unpack_from(f"<{n}I", c, o)) if n else []
        o += n * 4
        editings.append(CamEditing(b[0], cstr(b[1:0x0C]), u32(b, 0x18), u16(b, 0x1C), ids))
    if o != len(c):
        raise ScxError(f"camera : {o} octets decodes, fichier de {len(c)}")
    sid = {x.id for x in states}
    kid = {x.id for x in keys}
    cid = {x.id for x in shots}
    if any(k.state_id not in sid for k in keys):
        raise ScxError("camera : cle vers etat inexistant")
    if any(k not in kid for sh in shots for k in sh.key_ids):
        raise ScxError("camera : prise vers cle inexistante")
    if any(k not in cid for e in editings for k in e.shot_ids):
        raise ScxError("camera : montage vers prise inexistante")
    return CameraFile(ver, struct.unpack_from("<4I", c, 0x14), states, keys, shots, editings)


def camera_editing_length(cam: CameraFile, ed: CamEditing) -> float:
    """Total length: sum over the shots of the last key's time (`PlayCameraEditing`)."""
    by_id = {k.id: k for k in cam.keys}
    by_shot = {s.id: s for s in cam.shots}
    return sum(by_id[by_shot[sid].key_ids[-1]].time for sid in ed.shot_ids if by_shot[sid].key_ids)

# --------------------------------------------------------------------------------------------
# CLI
# --------------------------------------------------------------------------------------------
def scx_files(directory: str):
    for pat in ("*.SCX", "*.scx"):
        for f in glob.glob(os.path.join(directory, pat)):
            yield f


def default_dir():
    return os.path.join(DEFAULT_GAME_DIR, "SCPTDATA")


def cmd_verify(args):
    directory = args.dir or default_dir()
    files = sorted(set(scx_files(directory)), key=str.lower)
    bad = 0
    tot = dict(files=0, objects=0, steps=0, commands=0, params=0, chunks=0, skipped=0, riff_stale=0)
    for f in files:
        try:
            s = parse(f)
        except (ScxError, struct.error, IndexError) as e:
            print(f"KO  {os.path.basename(f)} : {e}")
            bad += 1
            continue
        tot["files"] += 1
        tot["objects"] += len(s.objects)
        tot["steps"] += sum(len(o.steps) for o in s.objects)
        tot["commands"] += sum(len(o.commands) for o in s.objects)
        tot["params"] += len(s.params)
        tot["chunks"] += len(s.chunks)
        tot["skipped"] += s.total_skipped
        tot["riff_stale"] += sum(1 for c in s.chunks if c.kind == "WAV" and not c.riff_ok)
    print(f"{tot['files']}/{len(files)} files OK, {bad} failed")
    print("  " + ", ".join(f"{k}={v}" for k, v in tot.items()))
    if tot["riff_stale"]:
        print(f"  {tot['riff_stale']} WAV with a stale RIFF size field (the chunk is correct)")
    return 1 if bad else 0



def _fmt_param(v: int) -> str:
    """A parameter is a dword; shows the integer, or the float when plausible (|f| between 1e-3 and 1e9)."""
    f = struct.unpack("<f", struct.pack("<I", v))[0]
    if v == 0xFFFFFFFF:
        return "-1"
    if v != 0 and 1e-3 <= abs(f) <= 1e9 and v >= 0x00800000:
        return f"{f:g}f"
    return str(v)


LABELS = False


def dump_object(s: Scx, o: ScriptObject, out):
    r = o.raw
    name = cstr(r[4:0x18])
    oid = struct.unpack_from("<h", r, 0x1A)[0]
    loop = i32(r, 0x34)
    out.write(f"object {o.index} \"{name}\" id={oid} loop={'inf' if loop == -1 else loop}"
              f"{' link=' + o.link_name if o.link_name else ''} flags={u16(r, 0x1E):#x}/{u32(r, 0x5C):#x}\n")
    if o.names1:
        out.write("  nodes: " + ", ".join(f"{i}={n}" for i, n in enumerate(o.names1)) + "\n")

    def cmd(prefix, st):
        code, nparam, pidx, nxt, limit, counter = st
        nm = COMMANDS.get(code, (f"code {code:#x}", None))[0]
        ps = s.params[pidx:pidx + nparam]
        lim = "inf" if limit == 0xFFFFFFFF else str(limit)
        lab = SLOTS.get(code)
        if LABELS and lab:
            txt = ", ".join((f"{lab[i][0]}=" if i < len(lab) and lab[i] else "") + _fmt_param(v) for i, v in enumerate(ps))
        else:
            txt = ", ".join(_fmt_param(v) for v in ps)
        out.write(f"  {prefix} {nm} x{lim}  ({txt})\n")

    for k, st in enumerate(o.steps):
        cmd(f"step {k}:", st)
        cur = st[3]
        while cur != 0xFFFFFFFF:
            cmd("     +", o.commands[cur])
            cur = o.commands[cur][3]
    orphans = set(range(len(o.commands)))
    for st in o.steps:
        cur = st[3]
        while cur != 0xFFFFFFFF:
            orphans.discard(cur)
            cur = o.commands[cur][3]
    for k in sorted(orphans):
        if not any(o.commands[j][3] == k for j in range(len(o.commands))):
            cmd(f"orphan {k}:", o.commands[k])


def cmd_slots(args):
    """Checks the parameter slots (SLOTS) on every file; fails if any is violated."""
    import collections
    viol, total = collections.Counter(), 0
    for f in scx_files(args.dir or default_dir()):
        s = parse(f)
        for o in s.objects:
            for code, nparam, pidx, _nx, _lim, _cnt in list(o.steps) + list(o.commands):
                lab = SLOTS.get(code)
                if not lab:
                    continue
                ps = s.params[pidx:pidx + nparam]
                if len(ps) != len(lab):
                    viol[(hex(code), "parameter count")] += 1
                    continue
                for i, v in enumerate(ps):
                    total += 1
                    if lab[i] and not slot_ok(lab[i][1], v, o):
                        viol[(hex(code), lab[i][0], lab[i][1])] += 1
    for k, n in sorted(viol.items()):
        print("KO", k, n)
    print(f"{total} parameters checked, {sum(viol.values())} violation(s)")
    return 1 if viol else 0


def cmd_dump(args):
    global LABELS
    LABELS = args.labels
    s = parse(args.file)
    for o in s.objects:
        dump_object(s, o, sys.stdout)
    return 0


def cmd_camera(args):
    s = parse(args.file)
    cf = s.camera_file
    if cf is None:
        print("no camera chunk (0xDEAD000A)")
        return 0
    by_key = {k.id: k for k in cf.keys}
    by_state = {x.id: x for x in cf.states}
    by_shot = {x.id: x for x in cf.shots}
    print(f"camera v{cf.version}: {len(cf.states)} states, {len(cf.keys)} keys, {len(cf.shots)} shots, "
          f"{len(cf.editings)} editings")
    for e in cf.editings:
        print(f"  editing key={e.key} \"{e.name}\" duration={e.duration} object={e.object_id} "
              f"shots={e.shot_ids}")
        for sid in e.shot_ids:
            sh = by_shot[sid]
            print(f"    shot {sh.id} \"{sh.name}\"")
            for kid in sh.key_ids:
                k = by_key[kid]
                st = by_state[k.state_id]
                print(f"      t={k.time:g}  \"{st.name}\" pos=({st.pos[0]:.1f},{st.pos[1]:.1f},{st.pos[2]:.1f}) "
                      f"target=({st.target[0]:.1f},{st.target[1]:.1f},{st.target[2]:.1f}) "
                      f"roll={st.roll:g} fov={st.fov:g}")
    return 0

def _obj_name(o):
    return cstr(o.raw[4:0x18])


def cmd_links(args):
    """Survey of linked objects (`LinkSceneObject`), initial active member (bit 0 of `+0x5C`),
    `+0x1E` values (bits `0x10` / `0x20`, never read by the binary) and `open` / `close` name suffix."""
    import collections
    actifs = collections.Counter()      # number of members with bit 0 set in each mutual pair
    flags = collections.Counter()       # (+0x1E value, name suffix)
    bad = 0
    nlinked = nunres = npairs = 0
    for f in sorted(scx_files(args.dir or default_dir())):
        s = parse(f)
        by_name = {_obj_name(o): o for o in s.objects}
        seen = set()
        for o in s.objects:
            name = _obj_name(o)
            flags[(u16(o.raw, 0x1E), "open" if name.lower().endswith("open") else
                   "close" if name.lower().endswith("close") else "autre")] += 1
            if not o.link_name:
                if u32(o.raw, 0x5C) & 1:
                    bad += 1                       # bit 0 on an unlinked object
                continue
            nlinked += 1
            par = by_name.get(o.link_name)
            if par is None:
                nunres += 1
                continue
            mutual = par.link_name == name
            if mutual and name not in seen:
                seen.update((name, o.link_name))
                npairs += 1
                actifs[(u32(o.raw, 0x5C) & 1) + (u32(par.raw, 0x5C) & 1)] += 1
    print(f"{nlinked} linked objects, {nunres} unresolved names, {npairs} mutual pairs; "
          f"bit 0 of +0x5C on an unlinked object: {bad}")
    print("members with bit 0 per mutual pair (0/1/2 -> pair count):", dict(sorted(actifs.items())))
    print("+0x1E / name suffix:", {f"{k[0]:#x}/{k[1]}": v for k, v in sorted(flags.items())
                                          if k[0] or k[1] != "autre"})
    return 0


def cmd_show(args):
    s = parse(args.file)
    print(f"{s.path}: {len(s.data)} B, payload {s.payload_size}, dword@8={s.header_dw2}")
    for r in s.records:
        print(f"  record {r.tag:#010x} @ {r.offset:#x} count={r.count} end={r.end:#x} skipped={r.skipped}")
    for c in s.chunks:
        print(f"  chunk {c.kind}{c.index} @ {c.offset:#x} size={c.size} textures={c.extra}")
    print(f"  objects={len(s.objects)} params={len(s.params)}")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    v = sub.add_parser("verify")
    v.add_argument("dir", nargs="?")
    v.set_defaults(fn=cmd_verify)
    sh = sub.add_parser("show")
    sh.add_argument("file")
    sh.set_defaults(fn=cmd_show)
    du = sub.add_parser("dump", help="disassemble the objects/sequences of a file")
    du.add_argument("file")
    du.add_argument("-l", "--labels", action="store_true", help="label the parameters (SLOTS)")
    du.set_defaults(fn=cmd_dump)
    sl = sub.add_parser("slots", help="check the parameter slot meanings on the 220 files")
    sl.add_argument("dir", nargs="?")
    sl.set_defaults(fn=cmd_slots)
    ca = sub.add_parser("camera", help="decode the camera file (0xDEAD000A)")
    ca.add_argument("file")
    ca.set_defaults(fn=cmd_camera)
    li = sub.add_parser("links", help="linked object pairs and flags +0x1E / +0x5C")
    li.add_argument("dir", nargs="?")
    li.set_defaults(fn=cmd_links)
    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
