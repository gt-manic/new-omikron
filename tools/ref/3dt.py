#!/usr/bin/env python3
"""Reference decoder for the `.3DT` format (Omikron: The Nomad Soul).

The companion `.3DO` holds the texture descriptors (`TextureEntry`, 0x50) and the `.3DT`
holds the data: for each entry, `[palette][texture]` where
`palette = (1 << bFormatCode) * 3` RGB bytes and `texture = nDataSize` bytes, raw if
`nDataSize == nWidth*nHeight`, otherwise LZSS-compressed (`DecompressLZSS` (0x4b4b40)).

Usage:
    python3 tools/ref/3dt.py <model.3do> [--png DIR]

Prints a summary per entry; with `--png DIR`, writes one PNG per texture (with its palette).
"""

import argparse
import os
import struct
import sys
import zlib

MAGIC_3DO = 0x5833444F
ENTRY_SIZE = 0x50

# --- DecompressLZSS (0x004b4b40) --------------------------------------------------------
def decompress_lzss(src):
    """Returns the decompressed bytes."""
    if len(src) < 2:
        return b""
    out = bytearray()
    out.append(src[0])                      # 1st byte = initial literal
    flags = src[1]                          # 2nd byte = first flags
    bits = 8
    i = 2
    n = len(src)
    while i < n:
        if (flags & 0x80) == 0:             # literal
            out.append(src[i]); i += 1
        else:                               # reference
            token = src[i]; i += 1
            kind = token & 3
            val = token >> 2
            if kind == 0:                   # RLE: repeat the last byte
                out.extend(bytes([out[-1]]) * (val + 2))
            elif kind == 1:                 # backref distance 1..256
                off = 1 + src[i]; i += 1
                for _ in range(val + 3):
                    out.append(out[-off])
            elif kind == 2:                 # backref distance 1..65536
                off = 1 + src[i + 1] + src[i] * 0x100
                i += 2
                for _ in range(val + 3):
                    out.append(out[-off])
            else:                           # backref distance multiple of 256
                off = src[i] * 0x100
                i += 1
                for _ in range(val + 3):
                    out.append(out[-off])
        bits -= 1
        if bits == 0:
            if i < n:
                flags = src[i]; i += 1
            bits = 8
        else:
            flags = (flags << 1) & 0xFF
    return bytes(out)

# --- Reading the `.3DO` -----------------------------------------------------------------
def read_texture_entries(do_path):
    """Returns the descriptors of the `.3DO` texture table."""
    d = open(do_path, "rb").read()
    if len(d) < 0x2C or struct.unpack_from("<I", d, 0)[0] != MAGIC_3DO:
        raise ValueError(f"{do_path}: magic 3DO absent")
    root, tex_t = struct.unpack_from("<II", d, 8)
    count = struct.unpack_from("<I", d, root + 0xD0)[0]
    entries = []
    for i in range(count):
        b = tex_t + i * ENTRY_SIZE
        entries.append(dict(
            index=i,
            name=_cstr(d[b:b + 0x14]),
            texture_name=_cstr(d[b + 0x14:b + 0x28]),
            palette_name=_cstr(d[b + 0x28:b + 0x3B]),
            data_size=struct.unpack_from("<I", d, b + 0x3C)[0],
            format_code=d[b + 0x48],
            width=struct.unpack_from("<h", d, b + 0x4C)[0],
            height=struct.unpack_from("<h", d, b + 0x4E)[0],
        ))
    return entries

def _cstr(b):
    return b.split(b"\0")[0].decode("latin1", "replace")

# --- Reading the `.3DT` -----------------------------------------------------------------
def companion_3dt(do_path):
    """The `.3DT` next to `do_path`, whatever the case of its name (`Jangir.3DO` goes with `jangir.3DT`); None if absent."""
    directory, base = os.path.split(do_path)
    want = os.path.splitext(base)[0].lower() + ".3dt"
    return next((os.path.join(directory, n) for n in os.listdir(directory or ".") if n.lower() == want), None)

def read_3dt(do_path, entries=None):
    """Decodes the companion `.3DT`. Returns one dict per entry:
    {palette (bytes 3*N), width, height, indices (bytes w*h), compressed (bool)}."""
    if entries is None:
        entries = read_texture_entries(do_path)
    dt_path = companion_3dt(do_path)
    if dt_path is None:
        raise FileNotFoundError("no .3DT next to " + do_path)
    blob = open(dt_path, "rb").read()
    off = 0
    result = []
    for e in entries:
        pal_n = (1 << (e["format_code"] & 0x1F)) * 3
        palette = blob[off:off + pal_n]; off += pal_n
        raw = blob[off:off + e["data_size"]]; off += e["data_size"]
        target = e["width"] * e["height"]
        if e["data_size"] == target:
            indices, compressed = raw, False
        else:
            indices, compressed = decompress_lzss(raw), True
        if len(indices) != target:
            raise ValueError(f"{dt_path}: entree {e['index']} : {len(indices)} octets "
                             f"decompresses != {target} attendus")
        result.append(dict(entry=e, palette=palette,
                           width=e["width"], height=e["height"],
                           indices=indices, compressed=compressed))
    if off != len(blob):
        raise ValueError(f"{dt_path}: {len(blob) - off} octets non consommes")
    return result

# --- PNG output -------------------------------------------------------------------------
def write_png(path, width, height, rgb):
    stride = width * 3
    raw = b"".join(b"\x00" + rgb[y * stride:(y + 1) * stride] for y in range(height))
    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))
    png = (b"\x89PNG\r\n\x1a\n" +
           chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
           chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))
    open(path, "wb").write(png)

def indices_to_rgb(palette, indices):
    rgb = bytearray(len(indices) * 3)
    ncol = len(palette) // 3
    for j, idx in enumerate(indices):
        c = (idx % ncol) * 3
        rgb[3 * j:3 * j + 3] = palette[c:c + 3]
    return bytes(rgb)

# --- CLI --------------------------------------------------------------------------------
def main(argv=None):
    ap = argparse.ArgumentParser(description=".3DT format decoder (Omikron).")
    ap.add_argument("model", help="path of a .3DO file")
    ap.add_argument("--png", metavar="DIR", help="write one PNG per texture")
    args = ap.parse_args(argv)

    textures = read_3dt(args.model)
    for t in textures:
        e = t["entry"]
        kind = "LZSS" if t["compressed"] else "raw"
        print(f"[{e['index']}] {e['name']!r} tex={e['texture_name']!r} pal={e['palette_name']!r} "
              f"fmt={e['format_code']} {t['width']}x{t['height']} "
              f"palette={len(t['palette']) // 3} colors data={e['data_size']}B ({kind})")
        if args.png:
            os.makedirs(args.png, exist_ok=True)
            stem = os.path.splitext(os.path.basename(args.model))[0]
            out = os.path.join(args.png, f"{stem}_{e['index']:02d}.png")
            write_png(out, t["width"], t["height"], indices_to_rgb(t["palette"], t["indices"]))
    if args.png:
        print(f"{len(textures)} texture(s) exported to {args.png}")
    return 0

if __name__ == "__main__":
    sys.exit(main())
