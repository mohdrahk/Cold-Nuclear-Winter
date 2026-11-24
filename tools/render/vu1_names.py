#!/usr/bin/env python3
"""Name VU1 microcode by matching it against the RenderWare PS2 SDK libraries.

The game's VU1 programs are the stock pipelines of RenderWare's PDS plugin
(`librppds.a`: one object per pipeline, `G3_<name>_dt.obj`, whose `.data` is the
microcode upload) plus a few routines in `librwcore.a` and `librpptank.a`. This
module reads every library in a folder (plain ar archives of ELF32 objects, no
dependencies) and tells which pipeline a 16 KB VU1 code image holds.

    python tools/render/vu1_names.py <sdk lib folder> image.bin [image.bin ...]

VU1 memory keeps what earlier, longer programs left behind, so a whole image can
resemble several pipelines. `identify(image, blobs, pc)` therefore prefers the
pipelines that contain the code at `pc` (the address a kick continues at), and
ranks them by how much of the pipeline is present in the image.

The SDK is not part of this repository; the libraries stay in refs/.
"""
import glob
import os
import struct
import sys

WINDOW = 64        # bytes compared at a time (8 instruction pairs)
MIN_SECTION = 256  # smaller sections are not microcode uploads


def ar_members(data):
    if data[:8] != b"!<arch>\n":
        return
    at = 8
    longnames = b""
    while at + 60 <= len(data):
        header = data[at:at + 60]
        name = header[:16].rstrip()
        size = int(header[48:58])
        body = data[at + 60:at + 60 + size]
        at += 60 + size + (size & 1)
        if name == b"//":
            longnames = body
            continue
        if name in (b"/", b"/SYM64/"):
            continue
        if name.startswith(b"/") and name[1:].isdigit():
            start = int(name[1:])
            end = longnames.find(b"/\n", start)
            name = longnames[start:end if end >= 0 else None]
        yield name.rstrip(b"/").decode("latin-1"), body


def elf_sections(body):
    """(name, bytes) of every PROGBITS section of an ELF32 little-endian object."""
    if body[:4] != b"\x7fELF" or body[4] != 1 or body[5] != 1:
        return
    shoff, = struct.unpack_from("<I", body, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", body, 0x2E)
    sections = [struct.unpack_from("<10I", body, shoff + i * shentsize) for i in range(shnum)]
    if shstrndx >= len(sections):
        return
    names = sections[shstrndx][4]
    for s in sections:
        if s[1] != 1:
            continue
        start = names + s[0]
        yield body[start:body.index(b"\0", start)].decode("latin-1"), body[s[4]:s[4] + s[5]]


def windows(data):
    """The distinct WINDOW-byte pieces of a section that are not mostly zero."""
    out = []
    for offset in range(0, len(data) - WINDOW + 1, WINDOW):
        piece = data[offset:offset + WINDOW]
        if piece.count(0) <= WINDOW * 3 // 4:
            out.append(piece)
    return out


def load_blobs(folder):
    """Candidate microcode sections: {name, lib, object, section, data, windows}."""
    blobs = []
    for path in sorted(glob.glob(os.path.join(folder, "*.a"))):
        with open(path, "rb") as f:
            archive = f.read()
        for member, body in ar_members(archive):
            for section, data in elf_sections(body) or ():
                if section not in (".data", ".vutext") or len(data) < MIN_SECTION:
                    continue
                pieces = windows(data)
                if len(pieces) < 4:
                    continue
                stem = member[:-4] if member.lower().endswith(".obj") else member
                if stem.endswith("_dt"):
                    stem = stem[:-3]
                blobs.append({"name": stem, "lib": os.path.basename(path), "object": member,
                              "section": section, "data": data, "windows": pieces})
    return blobs


def coverage(image, blob):
    hits = sum(1 for piece in blob["windows"] if image.find(piece) >= 0)
    return hits / len(blob["windows"])


def identify(image, blobs, pc=None, floor=0.5):
    """Pipelines present in the image, best first: a list of (share of the pipeline found,
    holds the code at pc, blob). With pc given, blobs holding the 16 bytes at pc sort first."""
    at_pc = image[pc:pc + 16] if pc is not None and 0 < pc <= len(image) - 16 else None
    ranked = []
    for blob in blobs:
        share = coverage(image, blob)
        if share < floor:
            continue
        holds = bool(at_pc) and at_pc.count(0) < 12 and blob["data"].find(at_pc) >= 0
        ranked.append((share, holds, blob))
    ranked.sort(key=lambda item: (item[1], item[0], len(item[2]["data"])), reverse=True)
    return ranked


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    blobs = load_blobs(sys.argv[1])
    print(f"{len(blobs)} candidate sections in {sys.argv[1]}")
    for path in sys.argv[2:]:
        with open(path, "rb") as f:
            image = f.read()
        ranked = identify(image, blobs)
        best = ", ".join(f"{b['name']} {share:.2f}" for share, _, b in ranked[:4]) or "no match"
        print(f"{os.path.basename(path)}: {best}")


if __name__ == "__main__":
    main()
