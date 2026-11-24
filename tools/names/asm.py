#!/usr/bin/env python3
"""Read the game's code from the generated C++ in build/win/data/recomp, which keeps each MIPS instruction as a comment.

    python -I tools/names/asm.py dis 39b818 [3e7310 ...]     a function's instructions
    python -I tools/names/asm.py xref 39b818 [7219b0 ...]    instructions anywhere that mention those addresses
    python -I tools/names/asm.py str 5d0038                  the C string at an address
    python -I tools/names/asm.py find "Streams" [...]        where a string is in the linked ELF

Addresses are hex with no 0x. xref reads every generated file, so it takes a minute or two. Generated code and the ELF are
derived from the game: read them locally, and never commit them. Function names are in docs/data/retail_functions.csv.
"""
import glob
import os
import re
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GENERATED = os.path.join(ROOT, "build", "win", "data", "recomp")
ELF = os.path.join(ROOT, "build", "win", "data", "SLUS_208.45.linked")
LINE = re.compile(r"^\s*// (0x[0-9a-f]+): 0x[0-9a-f]+\s+(.*)$")


def dis(address):
    for path in glob.glob(os.path.join(GENERATED, f"*_0x{address:x}.cpp")):
        print("==", os.path.basename(path))
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                m = LINE.match(line)
                if m:
                    print(m.group(1)[2:], re.sub(r"\s+", " ", m.group(2)))


def xref(targets):
    patterns = {t: re.compile(rf"(\b0x{t}\b|func_0*{t}\b)", re.I) for t in targets}
    for entry in os.scandir(GENERATED):
        if not entry.name.endswith(".cpp") or entry.name.startswith("register"):
            continue
        with open(entry.path, encoding="utf-8", errors="replace") as f:
            for line in f:
                m = LINE.match(line)
                if m:
                    for target, pattern in patterns.items():
                        if pattern.search(m.group(2)):
                            print(target, entry.name[:-4], m.group(1), re.sub(r"\s+", " ", m.group(2)))


def segments(data):
    table, count = struct.unpack_from("<I", data, 28)[0], struct.unpack_from("<H", data, 44)[0]
    rows = [struct.unpack_from("<IIIII", data, table + i * 32) for i in range(count)]
    return [(address, offset, size) for kind, offset, address, _, size in rows if kind == 1]


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    command, args = argv[0], argv[1:]
    if command == "dis":
        for a in args:
            dis(int(a, 16))
    elif command == "xref":
        xref([a.lower().replace("0x", "").lstrip("0") for a in args])
    else:
        with open(ELF, "rb") as f:
            data = f.read()
        parts = segments(data)
        if command == "str":
            for a in args:
                address = int(a, 16)
                for start, offset, size in parts:
                    if start <= address < start + size:
                        at = offset + address - start
                        print(a, repr(data[at:data.index(b"\0", at)].decode("latin1")))
        elif command == "find":
            for text in args:
                at = -1
                while (at := data.find(text.encode(), at + 1)) >= 0:
                    for start, offset, size in parts:
                        if offset <= at < offset + size:
                            print(hex(start + at - offset), repr(data[at:data.index(b"\0", at)][:100]))
        else:
            print(__doc__)
            return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
