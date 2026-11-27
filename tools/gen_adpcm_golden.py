#!/usr/bin/env python3
"""Generates tests/data/adpcm_golden.tsv by EXECUTING `Runtime.exe` machine code (`x86emu.py` interpreter): `DecodeAdpcmMono`
(0x483200), `DecodeAdpcmStereo` (0x483340), `DecodeNibbleAudioSpan` (0x483850), `DecodeStereoAudioPair` (0x483520) on synthetic
inputs (bytes and states drawn from a fixed LCG), and `DecodeMusicFrame` (0x42d960) (with `ReadMusicStreamBytes` (0x42e290)) on
synthetic in-memory streams (state word 0 non-zero: no `mmio*` call), cut into requests of various sizes. With `--game-dir`, adds
the first requests of a few game files: only their 64-bit FNV-1a fingerprint goes into the file, no game data.

Usage:
    python3 tools/gen_adpcm_golden.py --runtime <Runtime.exe> [--game-dir <installation>]
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402

SRC = 0x7E000000      # input bytes
OUT = 0x7E400000      # output
STATE = 0x7E800000    # stream state (0x38F words)
PTRS = 0x7E900000     # pointers passed by address
OBJ = 0x7E910000      # object whose `+0xC` is the root track id
RINGS = 0x7EA00000    # motion frame rings

FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3


def fnv(data):
    h = FNV_OFFSET
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & 0xFFFFFFFFFFFFFFFF
    return h


class Lcg:
    def __init__(self, seed):
        self.s = seed & 0xFFFFFFFF

    def next(self):
        self.s = (self.s * 1103515245 + 12345) & 0xFFFFFFFF
        return self.s >> 8

    def below(self, n):
        return self.next() % n

    def bytes(self, n):
        return bytes(self.below(256) for _ in range(n))


def s32(v):
    v &= 0xFFFFFFFF
    return v - (1 << 32) if v >> 31 else v


def machine(pe):
    m = Machine(pe)
    return m


def read_bytes(m, a, n):
    return bytes(m.rd8(a + i) for i in range(n))


# --- IMA ---------------------------------------------------------------------------------------------
def ima_case(pe, stereo, src, state, out_bytes):
    """state: (sampleL, indexL, sampleR, indexR, lowNibble, held, bytesRead, bytesOut)."""
    m = machine(pe)
    m.load(SRC, src)
    m.write(PTRS, SRC, 4)
    st = STATE + 8
    m.write(st + 0, state[0] & 0xFFFF, 2)
    m.write(st + 2, state[1] & 0xFF, 1)
    m.write(st + 4, state[2] & 0xFFFF, 2)
    m.write(st + 6, state[3] & 0xFF, 1)
    m.write(st + 8, state[4], 4)
    m.write(st + 0xC, state[5] & 0xFFFFFFFF, 4)
    m.write(st + 0x10, state[6], 4)
    m.write(st + 0x14, state[7], 4)
    m.run(0x483340 if stereo else 0x483200, [PTRS, OUT, out_bytes, st])
    consumed = m.read(PTRS, 4) - SRC
    n = ((out_bytes + 3) >> 2) * 4 if out_bytes > 0 else 0
    out = read_bytes(m, OUT, n)
    fin = (struct.unpack("<h", struct.pack("<H", m.read(st, 2)))[0], struct.unpack("<b", bytes([m.read(st + 2, 1)]))[0],
           struct.unpack("<h", struct.pack("<H", m.read(st + 4, 2)))[0], struct.unpack("<b", bytes([m.read(st + 6, 1)]))[0],
           m.read(st + 8, 4), s32(m.read(st + 0xC, 4)), m.read(st + 0x10, 4), m.read(st + 0x14, 4))
    return consumed, n, fnv(out), fin


# --- filter decoder ----------------------------------------------------------------------------------
FILTER_FIELDS = [0x18, 0x1C, 0x30, 0x20, 0x34, 0x24, 0x38, 0x28, 0x3C, 0x2C, 0x40]  # counter, prev1 L/R, prev2 L/R, shift L/R, filter L/R, held L/R


def filter_case(pe, stereo, src, state, out_bytes, in_bytes):
    m = machine(pe)
    m.load(SRC, src)
    m.write(PTRS, SRC, 4)
    m.write(PTRS + 4, OUT, 4)
    m.write(PTRS + 8, out_bytes & 0xFFFFFFFF, 4)
    m.write(PTRS + 12, in_bytes & 0xFFFFFFFF, 4)
    st = STATE + 8
    for off, v in zip(FILTER_FIELDS, state):
        m.write(st + off, v & 0xFFFFFFFF, 4)
    m.run(0x483520 if stereo else 0x483850, [PTRS, PTRS + 4, PTRS + 8, PTRS + 12, st])
    consumed = m.read(PTRS, 4) - SRC
    written = m.read(PTRS + 4, 4) - OUT
    out = read_bytes(m, OUT, written)
    fin = tuple(s32(m.read(st + off, 4)) for off in FILTER_FIELDS)
    return consumed, written, fnv(out), s32(m.read(PTRS + 8, 4)), s32(m.read(PTRS + 12, 4)), fin


def filter_stream(rng, stereo, blocks, terminate):
    data = bytearray()
    for _ in range(blocks):
        if stereo:
            data += bytes([rng.below(5) << 4 | rng.below(13), rng.below(5) << 4 | rng.below(13)])
            data += rng.bytes(30)
        else:
            data += bytes([rng.below(5) << 4 | rng.below(13)])
            data += rng.bytes(15)
    if terminate:
        data += bytes([0x80 | rng.below(128)])
    return bytes(data)


# --- whole streams -----------------------------------------------------------------------------------
def make_stream(rng, mode, frame_size, frames, vertices, track_ids):
    d = bytearray(struct.pack("<4I", mode << 24 | frame_size, vertices, frames, len(track_ids)))
    for t in track_ids:
        d += struct.pack("<I", t)
    for _ in range(frames):
        for _t in track_ids:
            d += rng.bytes(0x10)  # the linked track's f32[3] is inserted below
        d += rng.bytes(vertices * 0x18)
        if mode >= 2:
            body = bytearray()
            stereo = mode == 3
            while len(body) + (32 if stereo else 16) <= frame_size:
                body += filter_stream(rng, stereo, 1, False)
            body += rng.bytes(frame_size - len(body))
            d += body
        else:
            d += rng.bytes(frame_size)
    return bytes(d)


def insert_linked(data, track_ids, root, vertices, frame_size, frames, rng):
    """Inserts the linked track's f32[3] (the last one carrying `root`) at the start of its block, frame by frame."""
    # Without a matching track, the original keeps the previous stream's index: 0 for a fresh state.
    linked = 0
    for i, t in enumerate(track_ids):
        if t == root:
            linked = i
    if not track_ids:
        return data
    head = 16 + 4 * len(track_ids)
    out = bytearray(data[:head])
    pos = head
    for _ in range(frames):
        for i in range(len(track_ids)):
            if i == linked:
                out += struct.pack("<3f", *(rng.below(2000) / 8.0 - 125.0 for _k in range(3)))
            out += data[pos:pos + 0x10]
            pos += 0x10
        out += data[pos:pos + vertices * 0x18 + frame_size]
        pos += vertices * 0x18 + frame_size
    return bytes(out)


def stream_case(pe, data, channels, root, requests):
    m = machine(pe)
    m.load(SRC, data)
    s = STATE
    w = lambda i, v: m.write(s + 4 * i, v & 0xFFFFFFFF, 4)  # noqa: E731
    w(0, 1)                 # in memory
    w(0x23, channels)
    w(0x24, 8 if channels == 1 else 4)
    w(0x25, 0x1E)
    w(0x26, len(data))      # ResetMusicStream: remaining = size
    w(0x38B, SRC)
    w(0x38C, SRC)
    w(0x38D, len(data))
    ring = 8
    w(0x253, ring)
    w(0x254, RINGS)
    w(0x389, RINGS + ring * 0x12C0)
    w(0x388, RINGS + ring * (0x12C0 + 0x1E0))
    m.write(PTRS + 0x20, OBJ, 4)
    m.write(OBJ + 0xC, root, 4)
    w(0x255, PTRS + 0x20)
    results = []
    for req in requests:
        m.mem.update({OUT + i: 0 for i in range(req)})
        ok = m.run(0x42D960, [req, OUT, PTRS, s])
        produced = m.read(PTRS, 4)
        out = read_bytes(m, OUT, produced)
        results.append((ok, produced, fnv(out)))
        if produced < req:
            break
    counters = tuple(m.read(s + 4 * i, 4) for i in (0x26, 0x29, 0x2A, 0x2B, 0x2C))
    return results, counters


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime", required=True)
    ap.add_argument("--game-dir")
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "adpcm_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(args.runtime)
    rng = Lcg(20261016)
    rows = []

    for i in range(48):
        stereo = i % 2 == 1
        src = rng.bytes(rng.below(90) + 1)
        state = (rng.below(65536) - 32768, rng.below(89), rng.below(65536) - 32768, rng.below(89), rng.below(2), struct.unpack("<b", bytes([rng.below(256)]))[0],
                 rng.below(1000), rng.below(1000))
        if i % 7 == 0:
            state = (32000, 88, -32000, 88, 0, 0, 0, 0)  # saturation
        cap = len(src) * (4 if stereo else 8) - (0 if stereo or state[4] == 0 else 0)
        out_bytes = [cap, cap - 3, rng.below(cap + 1), 0, 4, 6][i % 6]
        if not stereo and state[4] == 1:
            out_bytes = min(out_bytes, cap - 4) if cap > 4 else 0
        out_bytes = max(out_bytes, 0)
        consumed, n, h, fin = ima_case(pe, stereo, src, state, out_bytes)
        rows.append("\t".join(["ima_stereo" if stereo else "ima_mono", str(i), src.hex(), ",".join(str(v) for v in state), str(out_bytes),
                               str(consumed), str(n), f"{h:016x}", ",".join(str(v) for v in fin)]))

    for i in range(40):
        stereo = i % 2 == 1
        src = filter_stream(rng, stereo, rng.below(5) + 1, i % 3 == 0)
        counter = 0 if i % 4 < 2 else (rng.below(30) + 1 if not stereo else 4 + rng.below(60))
        state = [counter, rng.below(4000) - 2000, rng.below(4000) - 2000, rng.below(4000) - 2000, rng.below(4000) - 2000,
                 rng.below(13), rng.below(13), rng.below(5), rng.below(5), rng.below(256), rng.below(256)]
        out_bytes = [100000 & ~3, rng.below(400) * 4, 8, 0][i % 4]
        in_bytes = [len(src), rng.below(len(src) + 1), len(src) + 10, 3][(i // 4) % 4]
        if stereo:
            out_bytes = out_bytes & ~1
        consumed, written, h, out_left, in_left, fin = filter_case(pe, stereo, src, state, out_bytes, in_bytes)
        rows.append("\t".join(["filter_stereo" if stereo else "filter_mono", str(i), src.hex(), ",".join(str(v) for v in state), str(out_bytes), str(in_bytes),
                               str(consumed), str(written), f"{h:016x}", str(out_left), str(in_left), ",".join(str(v) for v in fin)]))

    for i in range(24):
        mode = [0, 1, 0, 1, 2, 3][i % 6]
        channels = [1, 1, 2, 2, 1, 1][i % 6] if mode == 0 else 1
        frame_size = rng.below(60) + 33 if mode < 2 else [48, 64, 80, 96][rng.below(4)]
        frames = rng.below(4) + 1
        vertices = rng.below(3)
        track_ids = [rng.below(4) for _ in range(rng.below(4))]
        root = rng.below(4)
        data = make_stream(rng, mode, frame_size, frames, vertices, track_ids)
        data = insert_linked(data, track_ids, root, vertices, frame_size, frames, rng)
        requests = [[rng.below(200) * 4 + 4 for _ in range(12)], [100000], [4] * 40 + [rng.below(50) * 4 for _ in range(8)], [rng.below(64) * 4 + 4 for _ in range(30)]][i % 4]
        if mode >= 2:
            # Modes 2 and 3 loop forever in the original once the bound `((expand x 15) >> 4) x remaining` is no longer a multiple of
            # the sample size (at end of file): requests stay far from the end.
            budget = frames * frame_size * 3
            kept = []
            for r in requests:
                if r > budget:
                    break
                kept.append(r)
                budget -= r
            requests = kept or [4]
        elif vertices or track_ids or channels == 1:
            # In memory, the `remaining x expand` bound also counts motion data and the started byte of a mono stream: a request past
            # the end of the audio starts a missing frame and the original loops forever (stereo music has no motion data; voice is
            # read through `mmio`): requests stop at the end of the audio.
            budget = frames * frame_size * (8 if channels == 1 and mode == 0 else 4)
            kept = []
            for r in requests:
                kept.append(min(r, budget))
                budget -= kept[-1]
                if budget == 0:
                    break
            requests = kept
        if os.environ.get("ADPCM_DEBUG"):
            print("stream", i, mode, channels, frame_size, frames, vertices, track_ids, root, requests, file=sys.stderr)
        results, counters = stream_case(pe, data, channels, root, requests)
        rows.append("\t".join(["stream", str(i), data.hex(), str(channels), str(root), ",".join(str(r) for r in requests),
                               ";".join(f"{ok},{n},{h:016x}" for ok, n, h in results), ",".join(str(v) for v in counters)]))

    if args.game_dir:
        corpus = [("TRACKS/10.ADP", 2), ("TRACKS/153.ADP", 2), ("VOICEOFF/JINGOFF1.ADP", 1), ("VOICEOFF/JINGOFF2.ADP", 1), ("MORPH/03F242.3dm", 1), ("MORPH/FFFFFF.3DM", 1)]
        for i, (name, channels) in enumerate(corpus):
            path = os.path.join(args.game_dir, name)
            with open(path, "rb") as f:
                data = f.read(60000)  # the first frames are enough: requests stay below
            requests = [0x1000, 0x2F0, 0x1C4, 0x2000, 0x10, 0x3A0]
            results, counters = stream_case(pe, data, channels, 0xFFFFFFFF, requests)
            rows.append("\t".join(["corpus", str(i), name, str(channels), ",".join(str(r) for r in requests),
                                   ";".join(f"{ok},{n},{h:016x}" for ok, n, h in results), ",".join(str(v) for v in counters[1:])]))

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# ima_mono|ima_stereo\tid\tinput (hex)\tstate (smpL,idxL,smpR,idxR,lowNibble,byte,read,out)\trequested bytes\tbytes read\tbytes written\tFNV-1a 64 of the output\tfinal state\n")
        f.write("# filter_mono|filter_stereo\tid\tinput (hex)\tstate (counter,prev1 L,prev1 R,prev2 L,prev2 R,shift L,shift R,filter L,filter R,byte L,byte R)\toutput allowed\tinput allowed\t"
                "bytes read\tbytes written\tFNV\toutput left\tinput left\tfinal state\n")
        f.write("# stream\tid\tfile (hex)\tchannels\troot track\trequests\tper request: return,produced,FNV\tfinal state (+0x98,+0xA4,+0xA8,+0xAC,+0xB0)\n")
        f.write("# corpus\tid\tgame file (first 60 000 bytes)\tchannels\trequests\tper request: return,produced,FNV\tfinal state (+0xA4,+0xA8,+0xAC,+0xB0)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
