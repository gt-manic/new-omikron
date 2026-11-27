"""Minimal 32-bit PE reader for the generators: sections and bytes by virtual address."""
import struct


class Pe:
    def __init__(self, path):
        with open(path, "rb") as f:
            self.data = f.read()
        d = self.data
        pe = struct.unpack_from("<I", d, 0x3C)[0]
        count = struct.unpack_from("<H", d, pe + 6)[0]
        opt = struct.unpack_from("<H", d, pe + 20)[0]
        self.base = struct.unpack_from("<I", d, pe + 24 + 28)[0]
        self.secs = []  # (name, virtual address, virtual size, raw offset, raw size)
        o = pe + 24 + opt
        for _ in range(count):
            name = d[o:o + 8].rstrip(b"\0").decode()
            vs, va, rs, ro = struct.unpack_from("<IIII", d, o + 8)
            self.secs.append((name, self.base + va, vs, ro, rs))
            o += 40

    def section(self, name):
        return next(s for s in self.secs if s[0] == name)

    def read(self, va, n):
        """`n` bytes at `va`; zeros past the raw data of the section (uninitialized `.data`)."""
        for _, v, vs, ro, rs in self.secs:
            if v <= va < v + max(vs, rs):
                off = ro + va - v
                return self.data[off:off + n] if va - v < rs else b"\0" * n
        raise ValueError(f"address outside the image: {va:#x}")
