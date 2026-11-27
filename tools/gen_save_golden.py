#!/usr/bin/env python3
"""Generates tests/data/save_golden.tsv by RUNNING the `IAM\\GAMES` writing machine code under `tools/x86emu.py`:

  S  `SaveScenarioState` (0x40d950, with `GetActiveSceneIndex` (0x419e00) and `GetPersoPosition` (0x41c270)): area, linked
     scene, quantized position, yaw, the 0x2000-byte copy;
  C  `SaveCurrentGameToSlot` (0x408ef0, with `GetGameClockTime` (0x41e680), `GetGameTimeHourOffset` (0x41e730),
     `GetSaveThumbnailPixels` (0x433090), `GetSaveHeaderDefaults`): the rewritten file image;
  N  `WriteSaveGameData` (0x408e70) and `SaveGamesDataBase` (0x4092a0, file missing): header and 0x802800 zero padding bytes;
  H  `SaveGamesDataBase` (file present): the replaced header;
  Z  `ClearSaveSlot` (0x4090a0): the changed bytes;
  B  `ClearSaveSlotsByName` (0x409100, with `LoadGameSlotsTable` (0x408a10)): the cleared slots.

Hooked: `LoadFileToMemory`, `OpenDataFile`, `CloseDataFile`, `WriteToSaveFile`, `WriteZeroPaddingToFile`, `FreeLoadedFile`
(the file is a machine buffer) and `__ftol` / `strncmp`. All inputs come from a 64-bit LCG that `tests/test_save_write.cpp`
reproduces: the output keeps only seeds, float inputs (as bits) and 64-bit FNV-1a fingerprints of the outputs, no game data.

Usage:
    python3 tools/gen_save_golden.py --game-dir <game dir>
"""

import argparse
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402

MASK64 = 0xFFFFFFFFFFFFFFFF
FNV_OFFSET, FNV_PRIME = 0xCBF29CE484222325, 0x100000001B3

SAVE_SCENARIO_STATE, SAVE_CURRENT, WRITE_NEW, SAVE_DB, CLEAR_SLOT, CLEAR_BY_NAME = 0x40D950, 0x408EF0, 0x408E70, 0x4092A0, 0x4090A0, 0x409100
OPEN_DATA, CLOSE_DATA, LOAD_FILE, WRITE_FILE, WRITE_ZERO, FREE_FILE, FTOL, STRNCMP = 0x40FE90, 0x40FF70, 0x411940, 0x40FF20, 0x40FF40, 0x412060, 0x4115A0, 0x4115B8

G_CTX, G_ACTIVE_SLOT, G_SLOT_RECORD, G_ACTIVE_INDEX, PERSO_TABLE, PERSO_STRIDE = 0x4E6D94, 0x69BC60, 0x69BC48, 0x4C2BC4, 0x9106A0, 0x520
G_CLOCK, G_MS, G_UNITS = 0x4C2BD4, 0x4C2BD0, 0x4C2C0C
G_NAME, G_THUMB, G_SAVEDATA, G_TYPED, G_TABLE = 0x6A05C0, 0x907FE0, 0x90E180, 0x69BDA0, 0x69BDC0

CTX, DEST, FILE = 0x20000000, 0x21000000, 0x30000000
HEADER, SLOT, FILE_SIZE = 0xDA8, 0x8028, 0x8035A8

LAYOUT_OFFSETS = [0x58C, 0x1064, 0x126C, 0x1314, 0x1398, 0x13FC]
LAYOUT_COUNTS = [694, 259, 670, 1032, 791, 4558]


def fnv1a(data):
    h = FNV_OFFSET
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & MASK64
    return h


class Prng:
    """The generator of `tests/test_save_write.cpp`: 64-bit LCG (Knuth), high 32 bits."""

    def __init__(self, seed):
        self.s = seed & MASK64

    def next(self):
        self.s = (self.s * 6364136223846793005 + 1442695040888963407) & MASK64
        return self.s >> 32

    def bytes(self, n):
        return bytes((self.next() >> 8) & 0xFF for _ in range(n))


def stream(seed, k):
    return Prng(seed * 1000003 + k)


def make_blob(seed):
    """Synthetic scenario state: random bytes with the real layout of the six sections (offsets and counts of `IAM\\START`) and a valid current area."""
    p = stream(seed, 1)
    b = bytearray(p.bytes(0x2000))
    for i, off in enumerate(LAYOUT_OFFSETS):
        struct.pack_into("<I", b, 8 + 4 * i, off)
    for i, count in enumerate(LAYOUT_COUNTS):
        struct.pack_into("<H", b, 0x20 + 2 * i, count)
    struct.pack_into("<H", b, 0x586, p.next() % 259)
    return bytes(b)


def make_bytes(seed, k, n):
    return stream(seed, k).bytes(n)


def f32_bits(v):
    return struct.unpack("<I", struct.pack("<f", v))[0]


def sx32(v):
    return v - (1 << 32) if v & 0x80000000 else v


def sx16(v):
    return v - (1 << 16) if v & 0x8000 else v


class Rig:
    """The machine, its hooks and the simulated file (a buffer at `FILE`, filled by `preload`)."""

    def __init__(self, pe):
        self.m = Machine(pe)
        self.exists = True
        self.calls = []
        self.writes = []
        self.preloaded = {}
        m = self.m

        def ret(mc):
            return mc.pop()

        def args(mc, n):
            return [mc.read(mc.reg["esp"] + 4 * i, 4) for i in range(n)]

        def open_data(mc):
            r = ret(mc)
            _, mode = args(mc, 2)
            self.calls.append(("open", mode))
            mc.reg["eax"] = (1 if self.exists else 0) if mode == 3 else 1
            mc.eip = r

        def close_data(mc):
            r = ret(mc)
            self.calls.append(("close",))
            mc.eip = r

        def load_file(mc):
            r = ret(mc)
            self.calls.append(("load",))
            mc.reg["eax"] = FILE if self.exists else 0
            mc.eip = r

        def write_file(mc):
            r = ret(mc)
            ptr, size = args(mc, 2)
            self.writes.append((ptr, size, bytes(mc.rd8(ptr + i) for i in range(min(size, HEADER)))))
            self.calls.append(("write", ptr, size))
            mc.eip = r

        def write_zero(mc):
            r = ret(mc)
            (n,) = args(mc, 1)
            self.calls.append(("zero", n))
            mc.eip = r

        def free_file(mc):
            r = ret(mc)
            self.calls.append(("free",))
            mc.eip = r

        def ftol(mc):
            v = mc.st.pop()
            mc.reg["eax"] = int(v) & 0xFFFFFFFF if not (math.isnan(v) or math.isinf(v) or not -2147483648.0 <= v < 2147483648.0) else 0x80000000
            mc.eip = ret(mc)

        def strncmp(mc):
            r = ret(mc)
            a, b, n = args(mc, 3)
            res = 0
            for i in range(n):
                x, y = mc.rd8(a + i), mc.rd8(b + i)
                if x != y:
                    res = -1 if x < y else 1
                    break
                if x == 0:
                    break
            mc.reg["eax"] = res & 0xFFFFFFFF
            mc.eip = r

        for a, h in ((OPEN_DATA, open_data), (CLOSE_DATA, close_data), (LOAD_FILE, load_file), (WRITE_FILE, write_file), (WRITE_ZERO, write_zero), (FREE_FILE, free_file), (FTOL, ftol), (STRNCMP, strncmp)):
            m.hooks[a] = h

    def reset(self):
        self.calls, self.writes = [], []

    def put(self, addr, data):
        self.m.load(addr, data)

    def preload(self, off, data):
        self.m.load(FILE + off, data)
        for i, b in enumerate(data):
            self.preloaded[off + i] = b

    def file_changes(self):
        """Bytes of the simulated file changed by the code: {offset: byte}."""
        out = {}
        for a, v in self.m.mem.items():
            if FILE <= a < FILE + FILE_SIZE and self.preloaded.get(a - FILE, 0) != v:
                out[a - FILE] = v
        return out

    def read_file(self, off, n):
        return bytes(self.m.rd8(FILE + off + i) for i in range(n))


def setup_state(rig, seed, area, linked, slot, x, y, z, yaw):
    """Globals read by `SaveScenarioState`: the context (absolute pointers), the active slot, the active character record (position, yaw)."""
    m = rig.m
    blob = bytearray(make_blob(seed))
    for i, off in enumerate(LAYOUT_OFFSETS):
        struct.pack_into("<I", blob, 8 + 4 * i, CTX + off)  # the in-memory state holds ABSOLUTE pointers; `SaveScenarioState` makes them relative
    rig.put(CTX, bytes(blob))
    m.write(G_CTX, CTX, 4)
    m.write(G_ACTIVE_SLOT, slot, 4)
    m.write(G_SLOT_RECORD + slot * 16, area & 0xFFFFFFFF, 4)
    m.write(G_SLOT_RECORD + slot * 16 + 4, linked & 0xFFFFFFFF, 4)
    index = 3 + seed % 5
    m.write(G_ACTIVE_INDEX, index, 4)
    base = PERSO_TABLE + index * PERSO_STRIDE
    m.write(base + 0xF4, f32_bits(x), 4)
    m.write(base + 0xF8, f32_bits(y), 4)
    m.write(base + 0xFC, f32_bits(z), 4)
    m.write(base + 0x1A4, f32_bits(yaw), 4)


def interesting_floats(seed):
    """Position (3 axes) and yaw: arbitrary values, values on the boundary between two steps, zeros, negatives."""
    p = stream(seed, 9)
    step = struct.unpack("<f", struct.pack("<I", 0x3E1D7AF6))[0]

    def one(k):
        kind = p.next() % 8
        if kind == 0:
            v = 0.0
        elif kind == 1:
            v = -0.0
        elif kind == 2:  # an exact multiple of the step, or its nearest neighbour
            n = int(p.next() % 20001) - 10000
            v = n * step
            v = struct.unpack("<f", struct.pack("<f", v))[0]
            if p.next() % 2:
                bits = f32_bits(v) + (1 if p.next() % 2 else -1)
                v = struct.unpack("<f", struct.pack("<I", bits & 0xFFFFFFFF))[0]
        elif kind == 3:  # the boundary between two step integers (n + 1/2)
            n = int(p.next() % 20001) - 10000
            v = struct.unpack("<f", struct.pack("<f", (n + 0.5) * step))[0]
        elif kind == 4:
            v = (p.next() / 2**32 - 0.5) * 2000.0
        elif kind == 5:
            v = (p.next() / 2**32 - 0.5) * 4.0
        elif kind == 6:
            v = (p.next() / 2**32 - 0.5) * 60000.0
        else:
            v = (p.next() / 2**32) * 720.0 - 360.0
        return struct.unpack("<f", struct.pack("<f", v))[0]

    return [one(k) for k in range(4)]


def case_area_linked(seed):
    p = stream(seed, 8)
    area = [p.next() % 259, 0xFFFFFFFF, p.next() % 259, 0x10000 + p.next() % 259][p.next() % 4]
    linked = [-1, p.next() % 71, p.next() % 71, -2][p.next() % 4]
    return area, linked, p.next() % 4


def run_s(rig, seed):
    rig.reset()
    area, linked, slot = case_area_linked(seed)
    x, y, z, yaw = interesting_floats(seed)
    setup_state(rig, seed, area, linked, slot, x, y, z, yaw)
    rig.m.run(SAVE_SCENARIO_STATE, [DEST])
    dest = bytes(rig.m.rd8(DEST + i) for i in range(0x2000))
    raw = [sx32(struct.unpack_from("<I", dest, 0x2C + 4 * i)[0]) for i in range(4)]
    rec586 = sx16(struct.unpack_from("<H", dest, 0x586)[0])
    rec588 = sx16(struct.unpack_from("<H", dest, 0x588)[0])
    for i, off in enumerate(LAYOUT_OFFSETS):  # the six pointers of the copy are offsets
        assert struct.unpack_from("<I", dest, 8 + 4 * i)[0] == off
    row = ["S", str(seed), str(area), str(linked), str(slot)] + ["%08x" % f32_bits(v) for v in (x, y, z, yaw)] + [str(r) for r in raw] + [str(rec586), str(rec588), "%016x" % fnv1a(dest)]
    return "\t".join(row)


def run_c(rig, seed):
    rig.reset()
    rig.preloaded.clear()
    m = rig.m
    m.mem = {a: v for a, v in m.mem.items() if not (FILE <= a < FILE + FILE_SIZE)}
    slot = seed % 256
    area, linked, active = case_area_linked(seed)
    x, y, z, yaw = interesting_floats(seed)
    setup_state(rig, seed, area, linked, active, x, y, z, yaw)
    header = make_bytes(seed, 2, HEADER)
    name = make_bytes(seed, 3, 0x20)
    thumb = make_bytes(seed, 4, 0x6000)
    p = stream(seed, 10)
    clock = p.next()
    units = [3600000, 1234567, 100000, 7200000, 3600000][p.next() % 5]
    ms = [p.next() % 90000000, p.next(), p.next() % units, 0xFFFFFF00][p.next() % 4]
    rig.put(G_SAVEDATA, header)
    rig.put(G_NAME, name)
    rig.put(G_THUMB, thumb)
    m.write(G_CLOCK, clock, 4)
    m.write(G_MS, ms, 4)
    m.write(G_UNITS, units, 4)
    # Simulated file: old header, old slot content, marker bytes in every other slot.
    rig.preload(0, make_bytes(seed, 6, HEADER))
    rig.preload(HEADER + slot * SLOT, make_bytes(seed, 5, SLOT))
    for s in range(256):
        if s != slot:
            rig.preload(HEADER + s * SLOT, b"\xA5" * 0x40)
            rig.preload(HEADER + (s + 1) * SLOT - 0x10, b"\x5A" * 0x10)
    before = dict(rig.preloaded)
    m.run(SAVE_CURRENT, [slot])
    changes = rig.file_changes()
    window = range(HEADER + slot * SLOT, HEADER + (slot + 1) * SLOT)
    assert all(off < HEADER or off in window for off in changes), "bytes changed outside the header and the slot"
    assert rig.calls[0] == ("load",) and ("open", 2) in rig.calls and rig.writes[-1][1] == FILE_SIZE and rig.writes[-1][0] == FILE, rig.calls
    assert rig.calls[-1] == ("free",) and rig.calls[-2] == ("close",)
    after_header = rig.read_file(0, HEADER)
    after_slot = rig.read_file(HEADER + slot * SLOT, SLOT)
    for s in range(256):  # markers of the other slots are untouched
        if s != slot:
            assert rig.read_file(HEADER + s * SLOT, 0x40) == b"\xA5" * 0x40
    del before
    row = ["C", str(seed), str(slot), str(area), str(linked), str(active)] + ["%08x" % f32_bits(v) for v in (x, y, z, yaw)] + [str(clock), str(ms), str(units)]
    row += ["%016x" % fnv1a(after_header), "%016x" % fnv1a(after_slot[:0x20]), "%016x" % fnv1a(after_slot[0x20:0x28]), "%016x" % fnv1a(after_slot[0x28:0x2028]), "%016x" % fnv1a(after_slot[0x2028:])]
    return "\t".join(row)


def run_n(rig, seed):
    rig.reset()
    header = make_bytes(seed, 2, HEADER)
    rig.put(G_SAVEDATA, header)
    results = []
    for entry, exists in ((WRITE_NEW, True), (SAVE_DB, False)):
        rig.reset()
        rig.exists = exists
        rig.m.run(entry, [])
        rig.exists = True
        writes = [w for w in rig.writes]
        zeros = [c[1] for c in rig.calls if c[0] == "zero"]
        assert len(writes) == 1 and writes[0][1] == HEADER and zeros == [0x802800], (rig.calls, writes)
        results.append(fnv1a(writes[0][2]))
        assert [c[0] for c in rig.calls][-1] == "close"
    assert results[0] == results[1] == fnv1a(header)
    return "\t".join(["N", str(seed), "%016x" % results[0], str(0x802800)])


def run_h(rig, seed):
    rig.reset()
    rig.preloaded.clear()
    rig.m.mem = {a: v for a, v in rig.m.mem.items() if not (FILE <= a < FILE + FILE_SIZE)}
    header = make_bytes(seed, 2, HEADER)
    rig.put(G_SAVEDATA, header)
    rig.preload(0, make_bytes(seed, 6, HEADER))
    for s in range(0, 256, 17):
        rig.preload(HEADER + s * SLOT, b"\xA5" * 0x40)
    rig.exists = True
    rig.m.run(SAVE_DB, [])
    changes = rig.file_changes()
    assert all(off < HEADER for off in changes)
    assert rig.writes[-1][1] == FILE_SIZE
    return "\t".join(["H", str(seed), "%016x" % fnv1a(rig.read_file(0, HEADER))])


def run_z(rig, seed):
    rig.reset()
    rig.preloaded.clear()
    rig.m.mem = {a: v for a, v in rig.m.mem.items() if not (FILE <= a < FILE + FILE_SIZE)}
    slot = (seed * 37) % 256
    rig.preload(HEADER + slot * SLOT, bytes(b | 1 for b in make_bytes(seed, 5, 0x40)))
    rig.m.run(CLEAR_SLOT, [slot])
    changes = rig.file_changes()
    assert list(changes) == [HEADER + slot * SLOT] and changes[HEADER + slot * SLOT] == 0, changes
    assert rig.writes[-1][1] == FILE_SIZE
    return "\t".join(["Z", str(seed), str(slot), str(HEADER + slot * SLOT)])


B_NAMES = [b"AAA", b"BBB", b"C" * 32, b"AA", b"A"]


def table_names(seed):
    """The name of each of the 256 slots of a `B` case (32 bytes)."""
    p = stream(seed, 7)
    out = []
    for _ in range(256):
        c = p.next() % 6
        if c == 0:
            out.append(bytes(32))
        elif c == 1:
            out.append(b"AAA" + bytes(29))
        elif c == 2:
            out.append(b"AAA\0" + p.bytes(28))
        elif c == 3:
            out.append(b"BBB" + bytes(29))
        elif c == 4:
            out.append(b"C" * 32)
        else:
            out.append(b"AAB" + bytes(29))
    return out


def run_b(rig, seed):
    rig.reset()
    rig.preloaded.clear()
    rig.m.mem = {a: v for a, v in rig.m.mem.items() if not (FILE <= a < FILE + FILE_SIZE)}
    names = table_names(seed)
    for s, n in enumerate(names):
        rig.preload(HEADER + s * SLOT, n)
    query = B_NAMES[seed % len(B_NAMES)]
    rig.put(G_TYPED, query + b"\0")
    rig.exists = True
    rig.m.run(CLEAR_BY_NAME, [G_TABLE, G_TYPED])
    changes = rig.file_changes()
    cleared = sorted((off - HEADER) // SLOT for off in changes)
    assert all((off - HEADER) % SLOT == 0 and v == 0 for off, v in changes.items()), changes
    assert not cleared or rig.writes[-1][1] == FILE_SIZE
    return "\t".join(["B", str(seed), query.hex(), ",".join(str(c) for c in cleared)])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "save_golden.tsv"))
    ap.add_argument("--s-cases", type=int, default=600)
    ap.add_argument("--c-cases", type=int, default=24)
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    rig = Rig(Pe(os.path.join(args.game_dir, "Runtime.exe")))
    rows = []
    for seed in range(1, args.s_cases + 1):
        rows.append(run_s(rig, seed))
    print(args.s_cases, "S cases", file=sys.stderr)
    for seed in range(1, args.c_cases + 1):
        rows.append(run_c(rig, 1000 + seed))
    print(args.c_cases, "C cases", file=sys.stderr)
    for seed in range(1, 5):
        rows.append(run_n(rig, 2000 + seed))
    for seed in range(1, 5):
        rows.append(run_h(rig, 3000 + seed))
    for seed in range(1, 9):
        rows.append(run_z(rig, 4000 + seed))
    for seed in range(1, 21):
        rows.append(run_b(rig, 5000 + seed))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# S: seed, area (g_dwSceneSlotRecordId), linked scene, active slot, x y z yaw bits, +0x2C +0x30 +0x34 +0x38 (ints), +0x586 +0x588 (shorts), fnv1a64 of the 0x2000 copied bytes\n")
        f.write("# C: seed, slot, area, linked scene, active slot, x y z yaw bits, clock, ms, units per hour, fnv1a64 of header / name / clock+sub-hour / state / thumbnail after the write\n")
        f.write("# N: seed, fnv1a64 of the written header, padding bytes; H: seed, fnv1a64 of the header after; Z: seed, slot, offset of the only changed byte; B: seed, queried name (hex), cleared slots\n")
        f.write("\n".join(rows) + "\n")
    print(f"Wrote {len(rows)} rows to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
