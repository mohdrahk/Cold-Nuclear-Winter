#!/usr/bin/env python3
"""Match RenderWare Graphics 3.5 PS2 SDK library functions in the Cold Winter ELF.

The SDK ships as `ar` archives of MIPS ELF objects (`rwsdk/lib/sky2/release/*.a`
and `rwsdk/lib/sky2/debug/*.a`). Each object has a `.text` section, its
relocations (`.rel.text`) and a symbol table that names every function with
its offset and size. The game is built from RenderWare 3.6.0.3, one minor
release after the 3.5 SDK, so many functions are byte-identical apart from the
fields the linker relocates.

The matcher reuses the masking idea from `sce_sigscan.py`: build one pattern
per SDK function and clear every relocated field in it (R_MIPS_26 jump
targets, R_MIPS_HI16/R_MIPS_LO16 immediates, R_MIPS_GPREL16 and R_MIPS_LITERAL
gp-relative words, and R_MIPS_32 words). A pattern then matches the ELF at an
address when, after clearing the same fields on the ELF side, the bytes agree.

Two tiers of direct match are recorded:

  - `exact`: the pattern matches at exactly one ELF address, and that address
    is claimed by exactly one SDK name.
  - `second`: the pattern matched at several addresses, but exactly one of
    them is the start of an ELF function (from `docs/data/retail_functions.csv`)
    whose bytes fit the whole pattern.

A pattern that matches more than one address (with no unique function fit),
and an address claimed by more than one SDK name, are dropped from naming but
still listed with status `ambiguous`. A pattern must keep at least 64 unmasked
bits after masking to count, which removes near-empty structural matches.

Step 3 is call-graph propagation: when a confidently matched function has an
R_MIPS_26 relocation, the `jal` site in the ELF is decoded and the SDK name of
the callee is proposed for the ELF function it lands on. These are written as
tier `callgraph` rows and treated as a separate, lower-confidence source.

Usage:
    rwsdk_match.py <elf> <sdk-dir> <out.csv> [--functions retail_functions.csv]
"""

import argparse
import csv
import os
import struct
import sys
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elfimage import ElfImage  # noqa: E402

# Mask per relocation type: the bits of the instruction word that survive.
MASKS = {
    "NONE": 0xFFFFFFFF,
    "MIPS_26": 0xFC000000,
    "MIPS_LO16": 0xFFFF0000,
    "MIPS_HI16": 0xFFFF0000,
    "MIPS_GPREL16": 0xFFFF0000,
    "MIPS_LITERAL": 0xFFFF0000,
    "MIPS_32": 0,
}
# Relocation type number (Elf32_Rel r_info & 0xff) -> mask name.
RELOC_TYPES = {
    2: "MIPS_32",
    4: "MIPS_26",
    5: "MIPS_HI16",
    6: "MIPS_LO16",
    7: "MIPS_GPREL16",
    8: "MIPS_LITERAL",
}

MIN_UNMASKED_BITS = 64   # a match must keep this many bits after masking
MIN_SIZE = 8             # bytes; 64 unmasked bits already implies >= 8 bytes


class Pattern:
    __slots__ = ("library", "object", "name", "offset", "size", "words",
                 "word_masks", "masked_words", "unmasked_bits", "calls", "src")

    def __init__(self, library, object_name, name, offset, size, words, word_masks,
                 src="release"):
        self.library = library
        self.object = object_name
        self.name = name
        self.offset = offset
        self.size = size
        self.words = words
        self.word_masks = word_masks
        self.masked_words = tuple(w & m for w, m in zip(words, word_masks))
        self.unmasked_bits = sum(bin(m).count("1") for m in word_masks)
        self.calls = []  # (offset within the function, callee symbol name)
        self.src = src


def _longname(table, off):
    for sep in (b"/\n", b"\n", b"\x00"):
        end = table.find(sep, off)
        if end >= 0:
            return table[off:end].decode("latin1")
    return ""


def read_archive(path):
    """Return [(object name, object bytes)] from a GNU `ar` archive."""
    data = open(path, "rb").read()
    if data[:8] != b"!<arch>\n":
        return []
    pos = 8
    longnames = b""
    members = []
    while pos < len(data):
        if pos + 60 > len(data):
            break
        hdr = data[pos:pos + 60]
        if hdr[58:60] != b"`\n":
            break
        raw = hdr[:16]
        try:
            size = int(hdr[48:58].rstrip().decode())
        except ValueError:
            break
        body = data[pos + 60:pos + 60 + size]
        name = ""
        if raw.startswith(b"//"):
            longnames = body
        elif raw.startswith(b"/"):
            ref = raw[1:].rstrip()
            if ref.isdigit():
                name = _longname(longnames, int(ref))
        else:
            name = raw.rstrip().decode("latin1")
        if name:
            members.append((name.rstrip("/"), body))
        pos += 60 + size + (size & 1)
    return members


def parse_object(library, object_name, body, src="release"):
    """Return the list of function patterns in one MIPS ELF object."""
    if body[:4] != b"\x7fELF" or body[4] != 1 or body[5] != 1:
        return []
    d = body
    if len(d) < 0x34:
        return []
    shoff, = struct.unpack_from("<I", d, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x2E)
    raw = [struct.unpack_from("<IIIIIIIIII", d, shoff + i * shentsize)
           for i in range(shnum)]
    stroff = raw[shstrndx][4]

    def sname(off):
        end = d.index(b"\0", stroff + off)
        return d[stroff + off:end].decode("latin1")

    secs = {sname(r[0]): r for r in raw}
    text = secs.get(".text")
    if not text:
        return []
    text_ndx = next(i for i, r in enumerate(raw) if sname(r[0]) == ".text")
    text_bytes = d[text[4]:text[4] + text[5]]
    symtab = secs.get(".symtab")
    strtab = secs.get(".strtab")
    if not symtab or not strtab:
        return []
    so = symtab[4]
    stro = strtab[4]
    nsym = symtab[5] // 16

    def symname(off):
        if not off:
            return ""
        end = d.index(b"\0", stro + off)
        return d[stro + off:end].decode("latin1")

    syms = []
    for i in range(nsym):
        st_name, st_value, st_size, st_info, st_other, st_shndx = \
            struct.unpack_from("<IIIBBH", d, so + i * 16)
        syms.append((symname(st_name), st_value, st_size, st_info, st_shndx))

    # Relocations against .text, as {offset: (type number, target symbol name)}.
    relocs = {}
    for rn in (".rel.text", ".rela.text"):
        r = secs.get(rn)
        if not r:
            continue
        entsize = 12 if rn.startswith(".rela") else 8
        for i in range(r[5] // entsize):
            if entsize == 8:
                r_offset, r_info = struct.unpack_from("<II", d, r[4] + i * 8)
            else:
                r_offset, r_info, _ = struct.unpack_from("<IIi", d, r[4] + i * 12)
            rsym = r_info >> 8
            tname = syms[rsym][0] if 0 <= rsym < len(syms) else ""
            relocs[r_offset] = (r_info & 0xFF, tname)
    reloc_items = sorted(relocs.items())

    out = []
    for name, val, size, info, shndx in syms:
        if (info & 0xF) != 2 or shndx != text_ndx or size <= 0:
            continue
        if val + size > len(text_bytes) or size % 4:
            continue
        nwords = size // 4
        words = tuple(struct.unpack_from("<I", text_bytes, val + 4 * j)[0]
                      for j in range(nwords))
        word_masks = [0xFFFFFFFF] * nwords
        calls = []
        for off, (rtype, tname) in reloc_items:
            if off < val:
                continue
            if off >= val + size:
                break
            j = (off - val) // 4
            word_masks[j] &= MASKS.get(RELOC_TYPES.get(rtype), 0xFFFFFFFF)
            if rtype == 4 and tname:  # R_MIPS_26: a jal target
                calls.append((off - val, tname))
        p = Pattern(library, object_name, name, val, size, words, tuple(word_masks),
                    src=src)
        p.calls = calls
        out.append(p)
    return out


def load_patterns(sdk_dir):
    """Load function patterns from every release lib, then every debug lib."""
    patterns = []
    for tier in ("release", "debug"):
        libdir = os.path.join(sdk_dir, "rwsdk", "lib", "sky2", tier)
        for lib in sorted(f for f in os.listdir(libdir) if f.endswith(".a")):
            path = os.path.join(libdir, lib)
            for obj_name, body in read_archive(path):
                if body[:4] != b"\x7fELF":
                    continue
                patterns.extend(parse_object(os.path.basename(lib), obj_name, body,
                                             src=tier))
    return patterns


def load_function_map(path):
    """Map function start address -> size, from retail_functions.csv."""
    out = {}
    with open(path) as f:
        for row in csv.DictReader(f):
            start = int(row["start"], 16)
            end = int(row["end"], 16)
            out[start] = end - start
    return out


def matches_at(code, off, p):
    if off + p.size > len(code):
        return False
    words, masks, want = p.words, p.word_masks, p.masked_words
    for i in range(len(words)):
        w = struct.unpack_from("<I", code, off + 4 * i)[0]
        if (w & masks[i]) != want[i]:
            return False
    return True


def scan(elf, patterns):
    """Map pattern index -> sorted list of ELF addresses where it matches."""
    text = elf.by_name[".text"]
    code = elf.data[text.offset:text.offset + text.size]
    idx = defaultdict(list)
    for pid, p in enumerate(patterns):
        if p.words:
            m = p.word_masks[0]
            idx[(m, p.words[0] & m)].append(pid)
    first_masks = {k[0] for k in idx}
    matches = defaultdict(list)
    for off in range(0, len(code) - 3, 4):
        w0 = struct.unpack_from("<I", code, off)[0]
        for m in first_masks:
            for pid in idx.get((m, w0 & m), ()):
                if matches_at(code, off, patterns[pid]):
                    matches[pid].append(text.addr + off)
    return matches


def _sort_key(patterns, pid):
    """Rank copies of one SDK name: release lib first, then more unmasked bits."""
    p = patterns[pid]
    return (0 if p.src == "release" else 1, -p.unmasked_bits, pid)


def classify(patterns, matches, func_map):
    """Direct match rows and the usable (pattern -> tier/address) set.

    Patterns are grouped by SDK name (release and debug, and the occasional
    object that ships the same symbol twice, collapse to one), so a name that
    matches several ELF addresses is ambiguous no matter which copy matched.
    """
    rows = []
    usable = {}
    by_name = {}
    for pid, addrs in matches.items():
        p = patterns[pid]
        if p.unmasked_bits < MIN_UNMASKED_BITS or p.size < MIN_SIZE:
            continue
        by_name.setdefault(p.name, []).append(pid)

    candidates = {}  # ELF address -> {SDK name: (pid, tier)}
    for name, pids in by_name.items():
        pid = min(pids, key=lambda i: _sort_key(patterns, i))
        # Union every address the name's patterns matched at.
        addrs = sorted({a for i in pids for a in matches.get(i, ())})
        p = patterns[pid]
        if len(addrs) == 1:
            candidates.setdefault(addrs[0], {})[name] = (pid, "exact")
            continue
        fits = [a for a in addrs
                if func_map is not None and a in func_map and func_map[a] >= p.size]
        if len(fits) == 1:
            candidates.setdefault(fits[0], {})[name] = (pid, "second")
        else:
            # Structural or duplicate: one row flags the whole name.
            rows.append((addrs[0], name, p.library, p.object, "exact",
                         p.unmasked_bits, "ambiguous"))

    # Resolve address collisions (several SDK names at one ELF address).
    for addr, names in candidates.items():
        if len(names) == 1:
            name, (pid, tier) = next(iter(names.items()))
            p = patterns[pid]
            rows.append((addr, name, p.library, p.object, tier,
                         p.unmasked_bits, "unique"))
            usable[pid] = (tier, addr)
        else:
            for name, (pid, tier) in names.items():
                p = patterns[pid]
                rows.append((addr, name, p.library, p.object, tier,
                             p.unmasked_bits, "ambiguous"))
    return rows, usable


def propagate(elf, patterns, usable, func_map):
    """Call-graph candidates: SDK callee names from matched callers' jal sites."""
    text = elf.by_name[".text"]
    direct = {addr for _, (_, addr) in usable.items()}
    proposals = defaultdict(set)
    for pid, (_, addr) in usable.items():
        p = patterns[pid]
        for rel_off, tname in p.calls:
            site = addr + rel_off
            w = elf.u32(site)
            if w is None or (w >> 26) != 0x03:  # jal / j
                continue
            target = ((site + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2)
            if func_map is not None:
                if target not in func_map:
                    continue
            elif not (text.addr <= target < text.end and target % 4 == 0):
                continue
            if target in direct:
                continue
            proposals[target].add(tname)
    rows = []
    for target, names in proposals.items():
        if len(names) == 1:
            rows.append((target, next(iter(names)), "", "", "callgraph", "", "callgraph"))
        else:
            rows.append((target, " ".join(sorted(names)), "", "", "callgraph", "", "ambiguous"))
    return rows


def write_matches(rows, path):
    order = {"exact": 0, "second": 1, "callgraph": 2}
    rows = sorted(rows, key=lambda r: (r[0], order.get(r[4], 3), r[1]))
    with open(path, "w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["address", "name", "library", "object", "tier",
                    "unmasked_bits", "status"])
        for addr, name, library, obj, tier, bits, status in rows:
            w.writerow([f"0x{addr:08x}", name, library, obj, tier, bits, status])


def summarize(rows, out):
    from collections import Counter
    tier = Counter(r[4] for r in rows)
    status = Counter(r[6] for r in rows)
    libs = Counter(r[2] for r in rows if r[4] in ("exact", "second") and r[6] == "unique")
    print(f"{len(rows)} rows -> {out}", file=sys.stderr)
    print(f"tier: {dict(tier)}", file=sys.stderr)
    print(f"status: {dict(status)}", file=sys.stderr)
    print(f"unique direct per library: {dict(libs)}", file=sys.stderr)


def add_names(reg, path):
    """Namer for build_names.py: unique direct matches and call-graph names."""
    n = 0
    with open(path) as f:
        for row in csv.DictReader(f):
            status = row["status"]
            if status not in ("unique", "callgraph"):
                continue
            a = int(row["address"], 16)
            tier = row["tier"]
            if tier == "exact":
                conf, ev = "high", (
                    f"RW SDK 3.5 {row['library']} {row['object']} exact byte match, "
                    f"{row['unmasked_bits']} unmasked bits")
            elif tier == "second":
                conf, ev = "medium", (
                    f"RW SDK 3.5 {row['library']} {row['object']} unique function fit, "
                    f"{row['unmasked_bits']} unmasked bits")
            elif tier == "callgraph":
                conf, ev = "low", "callee of a matched RW SDK 3.5 function (call graph)"
            else:
                continue
            if reg.add(a, row["name"], "function", "rwsdk", conf, evidence=ev):
                n += 1
    return n


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("elf")
    ap.add_argument("sdk_dir")
    ap.add_argument("out")
    ap.add_argument("--functions", default="")
    args = ap.parse_args()

    elf = ElfImage(args.elf)
    patterns = load_patterns(args.sdk_dir)
    func_map = load_function_map(args.functions) if args.functions else None
    matches = scan(elf, patterns)
    rows, usable = classify(patterns, matches, func_map)
    rows.extend(propagate(elf, patterns, usable, func_map))
    write_matches(rows, args.out)
    summarize(rows, args.out)


if __name__ == "__main__":
    main()
