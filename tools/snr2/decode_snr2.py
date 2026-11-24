#!/usr/bin/env python3
"""Decode the SN Systems DLL symbol table (.sndata, magic "SNR2") of a PS2 ELF.

The ProDG linker embeds this table so that SN DLLs (.rel files loaded with
snDllLoad) can link against symbols of the main executable. Cold Winter uses it
for netgame.rel. Each exported name is obfuscated with a per-position shift
cipher over the printable range 0x21..0x7e, with a key that repeats every 13
characters:

    plain = 0x21 + ((enc - 0x21 + KEY[i % 13]) % 94)

The runtime never decodes names. It compares encoded strings directly after
matching a 16-bit hash, which is h = h * 31 + byte over the encoded name.

Layout (all pointers are virtual addresses inside .sndata):
    +0x00 "SNR2"
    +0x04 relocation table pointer     +0x08 relocation count
    +0x0c symbol table pointer         +0x10 symbol count
    symbol entry (12 bytes): name_ptr, value, hash:u16, type:u8, flag:u8
    relocation entry (12 bytes): site, (symbol_index << 8) | mips_reloc_type, 0

Usage:
    decode_snr2.py <elf> [--symbols out.csv] [--relocs out.csv]

Without output options it prints the symbols to stdout.
"""

import argparse
import csv
import re
import struct
import sys

KEY = [24, 45, 34, 45, 48, 69, 31, 19, 76, 19, 40, 27, 41]

# Symbol type byte as used by the runtime loader (sn DLL code at 0x3d3d30 in
# the retail ELF). 1 entries have value 0 and are resolved from a loaded DLL.
SYMBOL_TYPES = {0: "null", 1: "import", 2: "global", 3: "weak", 4: "absolute"}

MIPS_RELOCS = {2: "R_MIPS_32", 4: "R_MIPS_26", 5: "R_MIPS_HI16", 6: "R_MIPS_LO16"}


def decode_name(enc):
    out = []
    for i, c in enumerate(enc):
        out.append(chr(0x21 + ((c - 0x21 + KEY[i % len(KEY)]) % 94)))
    return "".join(out)


def name_hash(enc):
    h = 0
    for c in enc:
        h = (h * 31 + c) & 0xFFFF
    return h


def read_sections(elf):
    if elf[:4] != b"\x7fELF" or elf[4] != 1 or elf[5] != 1:
        raise ValueError("expected a 32-bit little-endian ELF")
    shoff, = struct.unpack_from("<I", elf, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", elf, 0x2E)
    raw = []
    for i in range(shnum):
        raw.append(struct.unpack_from("<IIIIIIIIII", elf, shoff + i * shentsize))
    strtab_off = raw[shstrndx][4]
    sections = {}
    for name_off, _type, _flags, addr, off, size, *_ in raw:
        end = elf.index(b"\0", strtab_off + name_off)
        sections[elf[strtab_off + name_off:end].decode("latin1")] = (addr, off, size)
    return sections


# GCC 2.x operator codes (__<code>__<class>...)
GCC2_OPERATORS = {
    "nw": "new", "dl": "delete", "vn": "new[]", "vd": "delete[]", "as": "=",
    "eq": "==", "ne": "!=", "lt": "<", "gt": ">", "le": "<=", "ge": ">=",
    "pl": "+", "mi": "-", "ml": "*", "dv": "/", "md": "%", "apl": "+=",
    "ami": "-=", "aml": "*=", "adv": "/=", "ls": "<<", "rs": ">>", "pp": "++",
    "mm": "--", "rf": "->", "rm": "->*", "vc": "[]", "cl": "()", "nt": "!",
    "co": "~", "er": "^", "aa": "&&", "oo": "||", "ad": "&", "or": "|",
}

# GCC 2.x mangling, just enough to split "member__<class><args>" and
# "_<class>$<static>" into class and member. Arguments are left mangled.
def _parse_class(s):
    """Parse a (possibly Q-qualified) class name at the start of s."""
    m = re.match(r"Q(\d)|Q_(\d+)_", s)
    if m:
        parts = []
        count = int(m.group(1) or m.group(2))
        pos = m.end()
        for _ in range(count):
            n = re.match(r"\d+", s[pos:])
            if not n:
                return None, s
            ln = int(n.group(0))
            pos += n.end()
            if pos + ln > len(s):
                return None, s
            parts.append(s[pos:pos + ln])
            pos += ln
        return "::".join(parts), s[pos:]
    n = re.match(r"\d+", s)
    if not n:
        return None, s
    ln = int(n.group(0))
    name = s[n.end():n.end() + ln]
    if len(name) != ln:
        return None, s
    return name, s[n.end() + ln:]


def split_gcc2(sym):
    """Return (class, member, kind) for a GCC 2.x mangled symbol, or ('', sym, '')."""
    if sym.startswith("_vt$"):
        # _vt$<class>[$<base>...]: the vtable of <class>, or of its <base> subobject
        parts = []
        rest = sym[4:]
        while rest:
            cls, rest = _parse_class(rest)
            if not cls:
                return "", sym, ""
            parts.append(cls)
            rest = rest[1:] if rest.startswith("$") else rest
        member = "vtable" if len(parts) == 1 else "vtable for " + ", ".join(parts[1:])
        return parts[0], member, "vtable"
    if sym.startswith("_$_"):
        cls, rest = _parse_class(sym[3:])
        if cls and not rest:
            return cls, "~" + cls.split("::")[-1], "destructor"
    m = re.match(r"_(\d|Q)", sym)
    if m and "$" in sym:
        cls, rest = _parse_class(sym[1:])
        if cls and rest.startswith("$"):
            return cls, rest[1:], "static data"
    if sym.startswith("__") and len(sym) > 2 and (sym[2].isdigit() or sym[2] == "Q"):
        cls, rest = _parse_class(sym[2:])
        if cls:
            return cls, cls.split("::")[-1], "constructor"
    idx = sym.find("__", 1)
    while idx != -1:
        member, tail = sym[:idx], sym[idx + 2:]
        const = tail.startswith("C")
        if const:
            tail = tail[1:]
        if tail[:1].isdigit() or tail[:1] == "Q":
            cls, _ = _parse_class(tail)
            if cls:
                if member.startswith("_$_"):
                    return cls, "~" + cls.split("::")[-1], "destructor"
                if member.startswith("__") and member[2:] in GCC2_OPERATORS:
                    op = GCC2_OPERATORS[member[2:]]
                    return cls, ("operator " if op[0].isalpha() else "operator") + op, "operator"
                return cls, member, "method (const)" if const else "method"
        if tail[:1] == "F" and member:
            return "", member, "function"
        idx = sym.find("__", idx + 1)
    return "", sym, ""


def parse(elf_path):
    elf = open(elf_path, "rb").read()
    sections = read_sections(elf)
    if ".sndata" not in sections:
        raise ValueError("no .sndata section")
    base, off, size = sections[".sndata"]
    data = elf[off:off + size]
    if data[:4] != b"SNR2":
        raise ValueError("bad .sndata magic %r" % data[:4])
    rel_ptr, rel_count, sym_ptr, sym_count = struct.unpack_from("<IIII", data, 4)

    def at(addr):
        return addr - base

    symbols = []
    for i in range(sym_count):
        name_ptr, value, info = struct.unpack_from("<III", data, at(sym_ptr) + 12 * i)
        start = at(name_ptr)
        enc = data[start:data.index(b"\0", start)]
        h = info & 0xFFFF
        if enc and name_hash(enc) != h:
            raise ValueError("hash mismatch at symbol %d" % i)
        symbols.append({
            "index": i,
            "value": value,
            "type": SYMBOL_TYPES.get((info >> 16) & 0xFF, str((info >> 16) & 0xFF)),
            "hash": h,
            "name": decode_name(enc),
        })
    relocs = []
    for i in range(rel_count):
        site, info, _ = struct.unpack_from("<III", data, at(rel_ptr) + 12 * i)
        relocs.append({
            "site": site,
            "symbol": info >> 8,
            "reloc": MIPS_RELOCS.get(info & 0xFF, str(info & 0xFF)),
        })
    return symbols, relocs


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("elf")
    ap.add_argument("--symbols", help="write symbols CSV here")
    ap.add_argument("--relocs", help="write relocations CSV here")
    ap.add_argument("--markdown", action="store_true",
                    help="print the symbols as a Markdown table (for docs/SYMBOLS.md)")
    args = ap.parse_args()
    symbols, relocs = parse(args.elf)

    def write_symbols(f):
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["index", "address", "type", "hash", "mangled", "class", "member", "kind"])
        for s in symbols:
            if s["type"] == "null":
                continue
            cls, member, kind = split_gcc2(s["name"])
            w.writerow([s["index"], "0x%08x" % s["value"], s["type"], "0x%04x" % s["hash"],
                        s["name"], cls, member, kind])

    if args.symbols:
        with open(args.symbols, "w", newline="") as f:
            write_symbols(f)
    if args.relocs:
        with open(args.relocs, "w", newline="") as f:
            w = csv.writer(f, lineterminator="\n")
            w.writerow(["site", "reloc", "symbol_index", "symbol"])
            for r in relocs:
                w.writerow(["0x%08x" % r["site"], r["reloc"], r["symbol"],
                            symbols[r["symbol"]]["name"]])
    if args.markdown:
        print("| # | Address | Type | Class | Member | Mangled |")
        print("| --- | --- | --- | --- | --- | --- |")
        for s in sorted(symbols, key=lambda s: (s["value"] == 0, s["value"], s["index"])):
            if s["type"] == "null":
                continue
            cls, member, _ = split_gcc2(s["name"])
            print("| %d | `0x%08x` | %s | %s | %s | `%s` |" % (
                s["index"], s["value"], s["type"], cls.replace("|", "\\|"),
                member.replace("|", "\\|"), s["name"]))
    elif not args.symbols and not args.relocs:
        write_symbols(sys.stdout)


if __name__ == "__main__":
    main()
