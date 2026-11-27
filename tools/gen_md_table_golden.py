#!/usr/bin/env python3
"""Generates tests/data/md_table_golden.tsv: the `MD*` message table (`g_aMdMessageTable` (0x4cb168)) read from `Runtime.exe`.

Each 12-byte entry is an 8-byte zero-padded name followed by the handler address; a null entry ends the table. Writes
"index <TAB> name <TAB> handler address" for the `game/md_messages` test (no game content: 66 names and code addresses).

Usage:
    python3 tools/gen_md_table_golden.py --game-dir <installation>
"""

import argparse
import os
import struct

TABLE_VA = 0x004CB168


def read_pe_va(data, va, size):
    """Reads `size` bytes at virtual address `va` from the PE sections on disk."""
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    sections = struct.unpack_from("<H", data, pe + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe + 20)[0]
    base = struct.unpack_from("<I", data, pe + 24 + 28)[0]
    table = pe + 24 + opt_size
    for i in range(sections):
        name, vsize, vaddr, rsize, raw = struct.unpack_from("<8sIIII", data, table + 40 * i)
        start = base + vaddr
        if start <= va and va + size <= start + max(vsize, rsize):
            off = raw + (va - start)
            return data[off:off + size]
    raise SystemExit("address 0x%08x outside the sections" % va)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "tests", "data", "md_table_golden.tsv"))
    args = ap.parse_args()
    with open(os.path.join(args.game_dir, "Runtime.exe"), "rb") as f:
        data = f.read()
    rows = []
    for i in range(200):
        entry = read_pe_va(data, TABLE_VA + 12 * i, 12)
        name = entry[:8]
        handler = struct.unpack_from("<I", entry, 8)[0]
        if handler == 0 and name == b"\0" * 8:
            break
        rows.append((i, name.split(b"\0")[0].decode("ascii"), handler))
    with open(args.out, "w", newline="\n") as out:
        out.write("# index\tname\thandler (table g_aMdMessageTable @ 0x004CB168 of Runtime.exe)\n")
        for i, name, handler in rows:
            out.write("%d\t%s\t0x%08x\n" % (i, name, handler))
    print("%d entries written to %s" % (len(rows), os.path.normpath(args.out)))


if __name__ == "__main__":
    main()
