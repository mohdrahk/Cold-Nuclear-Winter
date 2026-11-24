#!/usr/bin/env python3
"""Match PS2 SDK library functions in an ELF against PS2Recomp's SCE symbol DB.

PS2Recomp (refs/PS2Recomp) embeds a snapshot of the sce-symbol-scanner
database in ps2xAnalyzer/include/ps2recomp/sce_symbol_database_data.h. Each
entry is the SHA-1 of a library function's bytes with relocated fields masked
(26-bit jump targets and 16-bit HI/LO immediates zeroed, 32-bit words
cleared), plus a prefix tree over the leading words for fast candidate lookup.
This is a Python port of ps2xAnalyzer/src/sce_symbol_scanner.cpp.

Differences from the C++ integration, all on the side of fewer false names:
  - a hit must also have at least 256 unmasked bits (same rule as upstream);
  - when several library/name identities match at one address, the match is
    dropped as ambiguous (upstream does the same), but they are listed in the
    output with status "ambiguous" so a person can resolve them;
  - the SDK versions of each matched variant are kept, which shows whether the
    match comes from a 3.0.x build;
  - the symbol scope (GLOBAL or LOCAL) and the number of addresses where the
    same library/name matched are written out. A GLOBAL name that matches at
    several addresses is a structural match (a generic destructor shape, for
    example), not an identity, and build_names.py does not use it.

Usage:
    sce_sigscan.py <elf> <PS2Recomp checkout> <out.csv>
"""

import argparse
import csv
import hashlib
import json
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elfimage import ElfImage  # noqa: E402

MASKS = {
    "NONE": 0xFFFFFFFF,
    "MIPS_26": 0xFC000000,
    "MIPS_LO16": 0xFFFF0000,
    "MIPS_HI16": 0xFFFF0000,
    "MIPS_GPREL16": 0xFFFF0000,
    "MIPS_LITERAL": 0xFFFF0000,
    "MIPS_32": 0,
}
STATIC_BITS_LOST = {"NONE": 32, "MIPS_26": 6, "MIPS_LO16": 16, "MIPS_HI16": 16,
                    "MIPS_GPREL16": 16, "MIPS_LITERAL": 16, "MIPS_32": 0}


def norm_reloc(t):
    t = (t or "NONE").upper()
    aliases = {"MIPS26": "MIPS_26", "LO16": "MIPS_LO16", "HI16": "MIPS_HI16",
               "MIPSLO16": "MIPS_LO16", "MIPSHI16": "MIPS_HI16", "MIPS32": "MIPS_32",
               "MIPSGPREL16": "MIPS_GPREL16", "MIPSLITERAL": "MIPS_LITERAL"}
    t = aliases.get(t, t)
    return t if t in MASKS else "NONE"


def load_db(header_path):
    text = open(header_path, encoding="utf-8").read()
    i_sym = text.index("kSymbolsJsonChunks[]")
    i_tree = text.index("kTreeJsonChunks[]")

    def join(part):
        return "".join(m.group(1) for m in
                       re.finditer(r'R"PS2SDB\((.*?)\)PS2SDB"', part, re.S))

    return json.loads(join(text[i_sym:i_tree])), json.loads(join(text[i_tree:]))


class Variant:
    __slots__ = ("library", "name", "hash", "variant", "size", "relocs", "sdk",
                 "is_function", "static_bits", "scope")

    def __init__(self, library, name, hash_text, variant, rec):
        self.library = library
        self.name = name
        self.hash = bytes.fromhex(hash_text)
        self.variant = variant
        self.size = rec.get("size", 0)
        self.is_function = rec.get("type", "").upper() in ("FUNCTION", "FUNC")
        self.sdk = rec.get("sdk", [])
        self.scope = rec.get("scope", "")
        self.relocs = []
        lost = 0
        for off, r in rec.get("relocations", {}).items():
            t = norm_reloc(r.get("type"))
            self.relocs.append((int(off, 0), t))
            lost += STATIC_BITS_LOST[t]
        total = self.size * 8
        self.static_bits = 0 if lost >= total else total - lost


def build_index(symbols):
    index = {}
    for lib, names in symbols.items():
        for name, hashes in names.items():
            for h, variants in hashes.items():
                for v, rec in variants.items():
                    index[(lib, name, h, int(v, 16))] = Variant(lib, name, h, int(v, 16), rec)
    return index


def compile_tree(node):
    """Turn the JSON tree into (offset, {mask: {value: [child]}}, symbols)."""
    edges = {}
    for e in node.get("next", []):
        m = e["match"]
        t = norm_reloc(m.get("relocation", {}).get("type"))
        mask = MASKS[t]
        edges.setdefault(mask, {}).setdefault(m.get("value", 0) & mask, []).append(
            compile_tree(e["child"]))
    syms = [(s.get("library", ""), s.get("name", ""), s.get("hash", ""), s.get("variant", 0))
            for s in node.get("symbols", [])]
    return (node.get("offset", 0), edges, syms)


def candidates(code, off, root):
    out = []
    stack = [root]
    n = len(code)
    while stack:
        node_off, edges, _ = stack.pop()
        p = off + node_off
        if p + 4 > n:
            continue
        value = struct.unpack_from("<I", code, p)[0]
        for mask, by_value in edges.items():
            for child in by_value.get(value & mask, ()):
                out.extend(child[2])
                if child[1]:
                    stack.append(child)
    return out


def matches(code, off, v):
    if off + v.size > len(code):
        return False
    b = bytearray(code[off:off + v.size])
    for roff, t in v.relocs:
        if roff + 4 > len(b):
            continue
        val = struct.unpack_from("<I", b, roff)[0]
        struct.pack_into("<I", b, roff, val & MASKS[t])
    return hashlib.sha1(b).digest() == v.hash


def scan(elf, symbols, tree):
    index = build_index(symbols)
    root = compile_tree(tree)
    results = []
    for sec in elf.sections:
        if not sec.is_code or sec.name != ".text":
            continue
        code = elf.data[sec.offset:sec.offset + sec.size]
        for off in range(0, len(code) - 3, 4):
            keys = candidates(code, off, root)
            if not keys:
                continue
            hits = {}
            for k in keys:
                v = index.get(k)
                if v is None or not v.is_function or v.size == 0:
                    continue
                if matches(code, off, v):
                    hits[k] = v
            if hits:
                results.append((sec.addr + off, list(hits.values())))
    return results


def write_results(results, path):
    with open(path, "w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["address", "name", "library", "size", "status", "static_bits", "scope",
                    "hits", "sdk", "alternatives"])
        counts = {}
        rows = []
        hits_per_name = {}
        for addr, hits in results:
            viable = [v for v in hits if v.static_bits >= 256]
            ids = sorted({(v.library, v.name) for v in (viable or hits)})
            if viable and len(ids) == 1:
                status = "unique"
            elif viable:
                status = "ambiguous"
            else:
                status = "short"
            best = max(viable or hits, key=lambda v: (v.size, v.static_bits))
            sdks = sorted({s for v in hits if (v.library, v.name) == (best.library, best.name)
                           for s in v.sdk})
            alts = " ".join(f"{lib}:{name}" for lib, name in ids
                            if (lib, name) != (best.library, best.name))
            counts[status] = counts.get(status, 0) + 1
            if status != "short":
                key = (best.library, best.name)
                hits_per_name[key] = hits_per_name.get(key, 0) + 1
            rows.append((addr, best, status, sdks, alts))
        for addr, best, status, sdks, alts in rows:
            w.writerow([f"0x{addr:08x}", best.name, best.library, best.size, status,
                        best.static_bits, best.scope,
                        hits_per_name.get((best.library, best.name), 0), " ".join(sdks), alts])
    print(f"{len(results)} addresses matched: {counts}", file=sys.stderr)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("elf")
    ap.add_argument("ps2recomp")
    ap.add_argument("out")
    args = ap.parse_args()

    header = os.path.join(args.ps2recomp, "ps2xAnalyzer", "include", "ps2recomp",
                          "sce_symbol_database_data.h")
    symbols, tree = load_db(header)
    elf = ElfImage(args.elf)
    write_results(scan(elf, symbols, tree), args.out)


if __name__ == "__main__":
    main()
