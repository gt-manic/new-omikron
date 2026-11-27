#!/usr/bin/env python3
"""Generates tests/data/tag_scripts_golden.tsv: the fingerprint of the disassembly of all the game's tag scripts.

The opcode table (153 opcodes and operand sizes) comes from the reverse-engineering tools' `tag_disasm`; jump following is
rewritten here, independently of the C++ in `src/vm/`. For each resource (`IAM\\SCENE`, `IAM\\AREA`, `IAM\\DIALOG`,
`IAM\\GLOBAL`), the entry points are those of the loaders (entry script, three modes of each zone, addresses; condition and
action of dialogue choices; event scripts), deduplicated, sorted. Each script is disassembled following both branches of
conditional jumps and cases (0x05, 0x06, 0x2A to 0x2C), the unconditional jump 0x04, up to the 0x03s. The fingerprint is a 64-bit
FNV-1a over the canonical stream of `stream` (u32 little-endian): per script, entry, instruction count, end and indirect jump
count, then for each instruction its position, opcode and target (0xFFFFFFFF if none). No game asset is written.

Usage:
    python3 tools/gen_tag_golden.py --game-dir <installation>
"""

import argparse
import os
import struct
import sys

FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
MASK = (1 << 64) - 1

CASE_SKIP = {0x2A, 0x2B, 0x2C}
RELATIVE = {0x04, 0x05, 0x06} | CASE_SKIP


def fnv1a(data):
    h = FNV_OFFSET
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & MASK
    return h


def u32(*values):
    return b"".join(struct.pack("<I", v & 0xFFFFFFFF) for v in values)


def disassemble(T, data, entry):
    """Follows every path from `entry`; returns ({position: (opcode, size, target|None)}, indirect jumps)."""
    seen = {}
    indirect = 0
    todo = [entry]
    while todo:
        pc = todo.pop()
        while pc not in seen:
            if pc >= len(data):
                raise ValueError(f"position {pc} outside the buffer")
            op = data[pc]
            size = T.OPERAND_SIZE.get(op)
            if size is None or pc + 1 + size > len(data):
                raise ValueError(f"invalid or truncated opcode {op:#x} at {pc}")
            target = None
            if op in RELATIVE:
                raw = struct.unpack_from("<H", data, pc + 1)[0]
                if raw != 0xFFFF and raw & 0x4000:
                    indirect += 1
                else:
                    rel = struct.unpack_from("<h", data, pc + 1)[0]
                    target = pc + 1 + 2 + rel
                    if not 0 <= target < len(data):
                        raise ValueError(f"jump outside the buffer at {pc}")
                    todo.append(target)
            seen[pc] = (op, 1 + size, target)
            if op == 0x03 or op == 0x04:
                break
            pc += 1 + size
            if pc >= len(data):
                raise ValueError("script runs off the buffer without 0x03")
    # overlap
    last_end = -1
    for pos in sorted(seen):
        if pos < last_end:
            raise ValueError(f"overlapping instructions at {pos}")
        last_end = pos + seen[pos][1]
    return seen, indirect


def stream(T, data, entries):
    out = bytearray()
    n_instr = 0
    for entry in entries:
        seen, indirect = disassemble(T, data, entry)
        end = max(pos + seen[pos][1] for pos in seen)
        out += u32(entry, len(seen), end, indirect)
        for pos in sorted(seen):
            op, _size, target = seen[pos]
            out += u32(pos, op, 0xFFFFFFFF if target is None else target)
        n_instr += len(seen)
    return bytes(out), n_instr


def uniq(values):
    return sorted({v for v in values if v})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data",
                                                  "tag_scripts_golden.tsv"))
    args = ap.parse_args()

    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "ref"))
    import dialog as D  # noqa: E402
    import iam_scene as S  # noqa: E402
    import iam_state as G  # noqa: E402
    import tag_disasm as T  # noqa: E402

    rows = []

    def add(source, index, data, entries):
        s, n = stream(T, data, entries)
        rows.append(f"{source}\t{index}\t{len(entries)}\t{n}\t{fnv1a(s):016x}")

    for name, kwargs in (("SCENE", {}), ("AREA", {"shift": 0x20, "header_size": 0xB4})):
        data, index = S.load_index(os.path.join(args.game_dir, "IAM", name))
        for i, (offset, size) in sorted(index.items()):
            sc = S.parse_scene(i, data[offset:offset + size], **kwargs)
            d = sc.data
            entries = [sc.entry_script]
            for k in range(sc.counts["zones"]):
                entries += struct.unpack_from("<3I", d, sc.ptrs["zones"] + k * 0x44)
            for k in range(sc.counts["addresses"]):
                entries.append(struct.unpack_from("<I", d, sc.ptrs["addresses"] + k * 8)[0])
            add(name, i, d, uniq(entries))

    data, index = S.load_index(os.path.join(args.game_dir, "IAM", "DIALOG"))
    for i, (offset, size) in sorted(index.items()):
        rec = D.parse_record(i, data[offset:offset + size])
        entries = []
        for e in rec.entries:
            entries += list(e.cond) + list(e.script)
        add("DIALOG", i, rec.data, uniq(entries))

    with open(os.path.join(args.game_dir, "IAM", "GLOBAL"), "rb") as f:
        g = G.parse_global(f.read())
    add("GLOBAL", 0, g.data, uniq(off for off, _type in g.scripts))

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# resource\tindex\tscripts\tinstructions\tfnv1a64(canonical disassembly stream)\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} resources, {sum(int(r.split(chr(9))[2]) for r in rows)} scripts written to {args.out}",
          file=sys.stderr)


if __name__ == "__main__":
    main()
