"""Minimal reader for the Cold Winter boot ELF (32-bit little-endian MIPS).

Shared by the Phase 2 naming tools. Only what they need: section headers,
reads by virtual address, and C string helpers.
"""

import struct


class Section:
    def __init__(self, name, sh_type, flags, addr, offset, size):
        self.name = name
        self.type = sh_type
        self.flags = flags
        self.addr = addr
        self.offset = offset
        self.size = size

    @property
    def end(self):
        return self.addr + self.size

    @property
    def is_code(self):
        return bool(self.flags & 0x4) and self.addr != 0

    @property
    def has_bits(self):
        return self.type != 8  # SHT_NOBITS


class ElfImage:
    def __init__(self, path):
        with open(path, "rb") as f:
            self.data = f.read()
        d = self.data
        if d[:4] != b"\x7fELF" or d[4] != 1 or d[5] != 1:
            raise ValueError("expected a 32-bit little-endian ELF")
        shoff, = struct.unpack_from("<I", d, 0x20)
        shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x2E)
        raw = [struct.unpack_from("<IIIIIIIIII", d, shoff + i * shentsize)
               for i in range(shnum)]
        stroff = raw[shstrndx][4]
        self.sections = []
        for name_off, sh_type, flags, addr, off, size, *_ in raw:
            end = d.index(b"\0", stroff + name_off)
            name = d[stroff + name_off:end].decode("latin1")
            self.sections.append(Section(name, sh_type, flags, addr, off, size))
        self.by_name = {s.name: s for s in self.sections}
        # Loaded sections only, sorted by address
        self.loaded = sorted((s for s in self.sections if s.addr and s.size),
                             key=lambda s: s.addr)

    def section_at(self, va):
        for s in self.loaded:
            if s.addr <= va < s.end:
                return s
        return None

    def offset_of(self, va):
        s = self.section_at(va)
        if s is None or not s.has_bits:
            return None
        return s.offset + (va - s.addr)

    def read(self, va, size):
        off = self.offset_of(va)
        if off is None:
            return None
        return self.data[off:off + size]

    def u32(self, va):
        off = self.offset_of(va)
        if off is None:
            return None
        return struct.unpack_from("<I", self.data, off)[0]

    def u16(self, va):
        off = self.offset_of(va)
        if off is None:
            return None
        return struct.unpack_from("<H", self.data, off)[0]

    def cstring(self, va, limit=512):
        off = self.offset_of(va)
        if off is None:
            return None
        end = self.data.find(b"\0", off, off + limit)
        if end < 0:
            return None
        return self.data[off:end].decode("latin1")

    def section_bytes(self, name):
        s = self.by_name[name]
        return self.data[s.offset:s.offset + s.size]
