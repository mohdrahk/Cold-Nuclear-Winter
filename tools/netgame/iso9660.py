#!/usr/bin/env python3
"""Minimal ISO 9660 and folder disc reader for the build tools.

`link_netgame.py` reads `MODULES\\NETGAME.REL` from the player's disc, which
is either an ISO image or a folder of extracted disc files. This module finds
one file by its PS2 path and returns its bytes, matching how the host disc
layer (`src/runtime/disc/disc.cpp`) resolves names:

- 2048-byte sectors; the primary volume descriptor is found from sector 16.
- directory records: length at the record start, name length at +32, name at
  +33, flags at +25 (bit 1 = directory), LSN at +2 and size at +10, all
  little-endian. Records never cross a sector boundary; a zero length byte
  skips to the next sector. The "." and ".." entries are skipped.
- names are matched case-insensitively; a ";N" version suffix and a trailing
  "." are optional on the requested path.

Only the file bytes are needed here, so this module walks directories on
demand instead of building the whole tree. The image is untrusted game data:
callers run this with `python -I`.
"""

import os
import struct

SECTOR = 2048


def _le16(b):
    return struct.unpack_from("<H", b)[0]


def _le32(b):
    return struct.unpack_from("<I", b)[0]


def _upper(name):
    return name.upper()


def _clean(name):
    """Strip the ";N" version suffix and a trailing "." from a disc name."""
    if ";" in name:
        name = name[:name.index(";")]
    if name.endswith("."):
        name = name[:-1]
    return name


def split_path(path):
    """Split a PS2 path into components, mirroring cw::disc::splitPath."""
    if ":" in path:
        path = path[path.index(":") + 1:]
    parts = []
    current = ""
    for c in path:
        if c in "\\/":
            if current and current != ".":
                parts.append(current)
            current = ""
        else:
            current += c
    if current and current != ".":
        parts.append(current)
    if parts:
        parts[-1] = _clean(parts[-1])
        if not parts[-1]:
            parts.pop()
    return parts


class _Iso:
    def __init__(self, path):
        self.f = open(path, "rb")

    def _sector(self, lsn):
        self.f.seek(lsn * SECTOR)
        return self.f.read(SECTOR)

    def open_root(self):
        for lsn in range(16, 1 << 31):
            sector = self._sector(lsn)
            if len(sector) < SECTOR or sector[1:6] != b"CD001":
                break
            if sector[0] == 255:
                break
            if sector[0] != 1:
                continue
            root = sector[156:156 + 34]
            return _le32(root[2:6]), _le32(root[10:14])
        raise ValueError("no ISO9660 primary volume descriptor")

    def _directory(self, lsn, size):
        data = bytearray()
        for s in range((size + SECTOR - 1) // SECTOR):
            data += self._sector(lsn + s)
        out = {}
        pos = 0
        while pos < size:
            length = data[pos]
            if length == 0:
                pos = (pos // SECTOR + 1) * SECTOR
                continue
            if length < 34 or pos + length > len(data):
                break
            record = data[pos:pos + length]
            pos += length
            name_length = record[32]
            if 33 + name_length > length:
                continue
            if name_length == 1 and record[33] in (0, 1):
                continue
            name = _clean(record[33:33 + name_length].decode("latin1"))
            out[_upper(name)] = {
                "name": name,
                "directory": bool(record[25] & 0x02),
                "lsn": _le32(record[2:6]),
                "size": _le32(record[10:14]),
            }
        return out

    def find(self, path):
        lsn, size = self.open_root()
        current = self._directory(lsn, size)
        parts = split_path(path)
        for part in parts[:-1]:
            entry = current.get(_upper(part))
            if not entry or not entry["directory"]:
                return None
            current = self._directory(entry["lsn"], entry["size"])
        return current.get(_upper(parts[-1]))

    def read(self, entry):
        self.f.seek(entry["lsn"] * SECTOR)
        return self.f.read(entry["size"])


class _Folder:
    def __init__(self, root):
        self.root = root

    def find(self, path):
        node = self.root
        parts = split_path(path)
        for part in parts[:-1]:
            node = self._child(node, part)
            if node is None:
                return None
            if not os.path.isdir(node):
                return None
        return self._child(node, parts[-1])

    def _child(self, node, name):
        for child in os.listdir(node):
            if child.upper() == name.upper():
                return os.path.join(node, child)
        return None

    def read(self, entry):
        with open(entry, "rb") as f:
            return f.read()


def read_file(disc, path):
    """Return the bytes of `path` on the disc (ISO image or folder), or None."""
    if os.path.isdir(disc):
        back = _Folder(disc)
    else:
        back = _Iso(disc)
    entry = back.find(path)
    if entry is None:
        return None
    if isinstance(back, _Iso) and entry["directory"]:
        return None
    return back.read(entry)
