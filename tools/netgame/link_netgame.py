#!/usr/bin/env python3
"""Statically link a SN Systems DLL (.rel) into the Cold Winter boot ELF.

The game loads `MODULES/NETGAME.REL` at run time with its SN DLL loader
(`snDllLoaded` at 0x003d42e0 in the retail ELF). This tool reproduces that
linking ahead of time: it loads the module image at `--base`, applies the
module's own relocations, resolves the module's imports against the main
ELF's SNR2 export table, patches the main ELF's 129 relocation sites with
the module's exports, and writes a new ELF with one extra PT_LOAD segment
(and one section header) holding the module's code and data.

The module and the main ELF both use the "SNR2" table format; see
`tools/snr2/decode_snr2.py` and `docs/SYMBOLS.md` for the layout. The loader
behaviour this tool mirrors was recovered from the retail ELF:

- symbol type dispatch: null (0) -> value += base; import (1) -> resolve via
  find_export; global (2) -> value += base and register; weak (3) -> value +=
  base and register weakly; absolute (4) -> register unchanged.
- find_export (0x003d34e0) matches a registered symbol by 16-bit name hash
  then by the encoded name, and returns its value.
- relocation applier (0x003d3590): R_MIPS_32 stores the full word; R_MIPS_26,
  R_MIPS_HI16 and R_MIPS_LO16 skip a site whose instruction is a `break`
  placeholder (word & 0xfc00003f == 0xd).
- byte-stream relocations at module header +0x34 (compact encoding read by
  the linker at 0x003d3eb0).

Out of scope, stubbed: the module imports four `DNAS__*` symbols from
DNAS.REL. That module is absent offline, so find_export returns 0 for them;
the tool resolves them to 0 and reports them separately, not as unresolved.

Usage:
    link_netgame.py ELF REL --base ADDR -o OUT [--verify]
    link_netgame.py ELF --disc ISO_OR_FOLDER --base ADDR -o OUT [--verify]
"""

import argparse
import hashlib
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "snr2"))
sys.path.insert(0, os.path.dirname(__file__))
from decode_snr2 import decode_name, read_sections  # noqa: E402
from iso9660 import read_file as read_disc_file  # noqa: E402

MIPS_R32 = 2
MIPS_R26 = 4
MIPS_HI16 = 5
MIPS_LO16 = 6
RELOC_NAMES = {MIPS_R32: "R_MIPS_32", MIPS_R26: "R_MIPS_26",
               MIPS_HI16: "R_MIPS_HI16", MIPS_LO16: "R_MIPS_LO16"}

# Symbol type byte as used by the loader.
SYM_NULL = 0
SYM_IMPORT = 1
SYM_GLOBAL = 2
SYM_WEAK = 3
SYM_ABSOLUTE = 4

# Header pointer fields relocated by +base (the linker at 0x003d3d50).
HEADER_POINTER_FIELDS = (0x04, 0x0C, 0x14, 0x18, 0x1C, 0x20, 0x34, 0x38)

DNAS_PREFIX = b"DNAS__"

# The USA retail disc's MODULES\NETGAME.REL. The build pipeline reads the REL
# from the player's disc, so this is the fingerprint that pins the tool's
# other constants (the module's code extent in tools/recomp/make_module_map.py
# and the crt0 heap-bottom rewrite below) to that one image.
NETGAME_SHA256 = "4d4cc3418edac4bc98fc1a739bf55ff1456da325165ba3e291e95650e8bde959"

# The heap bottom (`_end`, 0x007fe1bc, the end of the main ELF's PT_LOAD)
# moves to the end of the module image, rounded up to the module's 0x80
# alignment, so the heap starts above the module. Two places hold it:
# - the lui/addiu pair crt0 passes to SetupHeap (syscall 0x3d). crt0 also
#   builds `_end` at 0x00100120 as the end of its .bss clear loop (from
#   __bss_start, 0x0071c380); that one stays, or crt0 zeroes the module.
# - newlib's sbrk (0x00530898) break, a .data word (`lw v0, 0x2a2c(s2)` with
#   s2 = 0x00690000) statically set to `_end`. Unmoved, malloc hands out the
#   module's own memory.
END_LITERALS = ((0x001001d0, 0x001001d8),)
END_DATA_WORDS = (0x00692a2c,)


def _s16(x):
    return (x - 0x10000) if x & 0x8000 else x


class Snr2:
    """Parsed SNR2 table (either the main ELF's .sndata or a .rel module)."""

    def __init__(self, data, base):
        if data[:4] != b"SNR2":
            raise ValueError("bad SNR2 magic %r" % data[:4])
        self.data = data
        self.base = base
        rel_ptr, rel_count, sym_ptr, sym_count = struct.unpack_from("<IIII", data, 4)
        self.symbols = []
        for i in range(sym_count):
            name_ptr, value, info = struct.unpack_from("<III", data, sym_ptr - base + 12 * i)
            start = name_ptr - base
            end = data.index(b"\0", start)
            enc = data[start:end]
            self.symbols.append({
                "index": i,
                "value": value,
                "type": (info >> 16) & 0xFF,
                "flag": (info >> 24) & 0xFF,
                "hash": info & 0xFFFF,
                "name": decode_name(enc),
                "enc": enc,
            })
        self.relocs = []
        for i in range(rel_count):
            site, info, addend = struct.unpack_from("<III", data, rel_ptr - base + 12 * i)
            self.relocs.append({
                "site": site,
                "symbol": info >> 8,
                "reloc": info & 0xFF,
                "addend": addend,
            })


def decode_byte_stream(data, base):
    """Decode the module's compact relocation stream (header +0x34).

    Returns a list of (site, reloc_type, value) where `site` and `value` are
    absolute virtual addresses (base + module offset) and reloc_type is one of
    MIPS_R32 / MIPS_R26 / MIPS_HI16 / MIPS_LO16. `data` is the raw module file.
    """
    stream_ptr = struct.unpack_from("<I", data, 0x34)[0]
    pos = stream_ptr
    out = []
    site = 0
    while True:
        b = data[pos]
        pos += 1
        typ = b & 3
        delta = b & 0xFC
        if delta:
            site += delta
        else:
            w = struct.unpack_from("<I", data, pos)[0]
            pos += 4
            if w == 0:
                break
            site = base + w
        if typ == 0:  # LO16: low halfword already correct in the image
            value = base + struct.unpack_from("<H", data, site - base)[0]
            out.append((site, MIPS_LO16, value))
        elif typ == 1:  # HI16: high halfword plus a signed-halfword sub-stream
            # The loader reads the sub-stream with a local cursor (a2 = s0 at
            # 0x003d3f20) and leaves the main cursor s0 alone, so the first
            # sub-stream byte is re-read by the main loop as the next entry.
            acc = struct.unpack_from("<H", data, site - base)[0] << 16
            sub_site = site
            sub_pos = pos
            while True:
                sb = data[sub_pos]
                sub_pos += 1
                st = sb & 3
                sd = sb & 0xFC
                if sd:
                    sub_site += sd
                else:
                    sw = struct.unpack_from("<I", data, sub_pos)[0]
                    sub_pos += 4
                    if sw == 0:
                        raise ValueError("HI16 sub-stream word 0 at file offset %#x" % sub_pos)
                    sub_site = base + sw
                if st != 0:
                    continue
                acc = (acc + _s16(struct.unpack_from("<H", data, sub_site - base)[0])) & 0xFFFFFFFF
                out.append((site, MIPS_HI16, base + acc))
                break
        elif typ == 2:  # R_MIPS_26
            value = base + ((struct.unpack_from("<I", data, site - base)[0] & 0x3FFFFFF) << 2)
            out.append((site, MIPS_R26, value))
        else:  # typ == 3: R_MIPS_32
            value = base + struct.unpack_from("<I", data, site - base)[0]
            out.append((site, MIPS_R32, value))
    return out


def apply_reloc(blob, offset, reloc_type, value):
    """Patch one relocation in `blob` at `offset`. Returns True if patched,
    False if the site is a `break` placeholder the loader skips."""
    word = struct.unpack_from("<I", blob, offset)[0]
    if reloc_type == MIPS_R32:
        struct.pack_into("<I", blob, offset, value & 0xFFFFFFFF)
        return True
    if (word & 0xFC00003F) == 0xD:
        return False
    if reloc_type == MIPS_R26:
        new = (word & 0xFC000000) | ((value >> 2) & 0x3FFFFFF)
    elif reloc_type == MIPS_HI16:
        new = (word & 0xFFFF0000) | (((value + 0x8000) >> 16) & 0xFFFF)
    elif reloc_type == MIPS_LO16:
        new = (word & 0xFFFF0000) | (value & 0xFFFF)
    else:
        return False
    struct.pack_into("<I", blob, offset, new & 0xFFFFFFFF)
    return True


class Elf:
    """Minimal 32-bit little-endian ELF reader/writer for the main image."""

    def __init__(self, data):
        self.data = bytearray(data)
        if bytes(self.data[:4]) != b"\x7fELF" or self.data[4] != 1 or self.data[5] != 1:
            raise ValueError("expected a 32-bit little-endian ELF")
        self.shoff, = struct.unpack_from("<I", self.data, 0x20)
        self.shentsize, self.shnum, self.shstrndx = struct.unpack_from(
            "<HHH", self.data, 0x2E)
        self.phoff, = struct.unpack_from("<I", self.data, 0x1C)
        self.phentsize, self.phnum = struct.unpack_from("<HH", self.data, 0x2A)
        self.sections = []
        for i in range(self.shnum):
            self.sections.append(list(struct.unpack_from(
                "<IIIIIIIIII", self.data, self.shoff + i * self.shentsize)))
        shstr = self.sections[self.shstrndx]
        self.shstr_off, self.shstr_size = shstr[4], shstr[5]

    def offset_of(self, va):
        """File offset of a virtual address in a loaded PROGBITS section."""
        for s in self.sections:
            addr, off, size = s[3], s[4], s[5]
            if addr and s[1] != 8 and addr <= va < addr + size:
                return off + (va - addr)
        return None

    def loaded_end(self):
        """Highest PT_LOAD vaddr + memsz (the ELF's current `_end`)."""
        end = 0
        for i in range(self.phnum):
            p_type, _, p_vaddr, _, _, p_memsz, _, _ = struct.unpack_from(
                "<IIIIIIII", self.data, self.phoff + i * self.phentsize)
            if p_type == 1:
                end = max(end, p_vaddr + p_memsz)
        return end


def build_output(main, module_image, base, module_size):
    """Return the linked ELF bytes: main ELF + new phdr + new section + module."""
    # Rebuild everything from the end of the original section-name table on.
    tail_start = main.shstr_off + main.shstr_size
    tail = bytearray(main.data[:tail_start])
    tail += b".netgame\0"
    new_shstr_size = main.shstr_size + len(b".netgame\0")
    while len(tail) % 4:
        tail += b"\0"
    new_shoff = len(tail)

    # Section header table: the original entries, the grown .shstrtab, and a
    # new ".netgame" PROGBITS section.
    entries = [list(s) for s in main.sections]
    entries[main.shstrndx][5] = new_shstr_size
    entries.append([main.shstr_size, 1, 0x7, base, 0, module_size, 0, 0, 0x80, 0])
    table = bytearray()
    for e in entries:
        table += struct.pack("<IIIIIIIIII", *e)
    assert len(table) == (main.shnum + 1) * main.shentsize
    tail += table

    # Module segment, aligned to 0x80 (its loader alignment).
    while len(tail) % 0x80:
        tail += b"\0"
    module_off = len(tail)
    tail += module_image
    out = tail

    # Second program header (PT_LOAD) right after the original single phdr.
    module_segment = struct.pack("<IIIIIIII", 1, module_off, base, base,
                                 module_size, module_size, 0x7, 0x80)
    out[main.phoff + main.phentsize:main.phoff + 2 * main.phentsize] = module_segment

    # ELF header updates.
    struct.pack_into("<I", out, 0x20, new_shoff)
    struct.pack_into("<H", out, 0x30, main.shnum + 1)
    struct.pack_into("<H", out, 0x2C, main.phnum + 1)

    # The ".netgame" section entry now has its real file offset (sh_offset is
    # the fifth word of the entry we just appended).
    new_index = main.shnum
    off = new_shoff + new_index * main.shentsize + 4 * 4
    struct.pack_into("<I", out, off, module_off)

    return bytes(out)


def _load_imm(value):
    """lui/addiu immediate pair that builds `value` (addiu sign-extends)."""
    if value & 0x8000:
        hi = (value >> 16) + 1
        lo = (value & 0xffff) - 0x10000
    else:
        hi = value >> 16
        lo = value & 0xffff
    return hi & 0xffff, lo & 0xffff


def patch_heap_bottom(main_image, old_end, new_end):
    """Rewrite the crt0 `_end` lui/addiu pairs. Returns a list of patches."""
    patches = []
    for lui_addr, addiu_addr in END_LITERALS:
        lui_off = main_image.offset_of(lui_addr)
        addiu_off = main_image.offset_of(addiu_addr)
        if lui_off is None or addiu_off is None:
            sys.exit("cannot locate the _end literal at 0x%08x / 0x%08x"
                     % (lui_addr, addiu_addr))
        lui = struct.unpack_from("<I", main_image.data, lui_off)[0]
        addiu = struct.unpack_from("<I", main_image.data, addiu_off)[0]
        if (lui >> 26) != 0x0F or (addiu >> 26) != 0x09:
            sys.exit("the _end literal at 0x%08x is not lui/addiu" % lui_addr)
        rt = (lui >> 16) & 31
        if ((addiu >> 21) & 31) != rt or ((addiu >> 16) & 31) != rt:
            sys.exit("the _end literal at 0x%08x has mismatched registers" % lui_addr)
        current = (((lui & 0xffff) << 16) + _s16(addiu & 0xffff)) & 0xffffffff
        if current != old_end:
            sys.exit("the _end literal at 0x%08x builds 0x%08x, expected 0x%08x"
                     % (lui_addr, current, old_end))
        hi, lo = _load_imm(new_end)
        struct.pack_into("<I", main_image.data, lui_off, (0x0F << 26) | (rt << 16) | hi)
        struct.pack_into("<I", main_image.data, addiu_off,
                         (0x09 << 26) | (rt << 21) | (rt << 16) | lo)
        patches.append((lui_addr, addiu_addr, current, new_end))
    for addr in END_DATA_WORDS:
        off = main_image.offset_of(addr)
        current = struct.unpack_from("<I", main_image.data, off)[0] if off is not None else None
        if current != old_end:
            sys.exit("the sbrk break at 0x%08x holds %s, expected 0x%08x"
                     % (addr, "nothing" if current is None else "0x%08x" % current, old_end))
        struct.pack_into("<I", main_image.data, off, new_end)
        patches.append((addr, addr, current, new_end))
    return patches


def resolve_module(module, main_snr2, base):
    """Resolve the module's symbol values. Returns (values, stubbed, unresolved)."""
    main_exports = {}
    for s in main_snr2.symbols:
        if s["type"] in (SYM_GLOBAL, SYM_WEAK, SYM_ABSOLUTE):
            main_exports[(s["hash"], s["name"])] = s

    values = [0] * len(module.symbols)
    stubbed = []
    unresolved = []
    for s in module.symbols:
        t = s["type"]
        if t == SYM_IMPORT:
            if s["name"].startswith("DNAS__"):
                values[s["index"]] = 0
                stubbed.append(s["name"])
            else:
                m = main_exports.get((s["hash"], s["name"]))
                if m is None:
                    values[s["index"]] = 0
                    unresolved.append(s["name"])
                else:
                    values[s["index"]] = m["value"]
        elif t == SYM_ABSOLUTE:
            values[s["index"]] = s["value"]
        else:  # null, global, weak: module-relative, shifted by base
            values[s["index"]] = (s["value"] + base) & 0xFFFFFFFF
    return values, stubbed, unresolved


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("elf")
    ap.add_argument("rel", nargs="?",
                    help="path to MODULES\\NETGAME.REL, or omit and pass --disc")
    ap.add_argument("--disc", help="ISO image or extracted disc folder to read the REL from")
    ap.add_argument("--base", required=True, type=lambda x: int(x, 0),
                    help="EE virtual address to load the module at (hex)")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--verify", action="store_true",
                    help="decode a sample of patched sites and module relocations")
    args = ap.parse_args()
    # LO16 stream entries keep only the low halfword of the module offset, so
    # they are right only when the base adds nothing to it.
    if args.base & 0xFFFF:
        sys.exit("--base must be 64 KB aligned (low 16 bits zero)")

    with open(args.elf, "rb") as f:
        main_bytes = f.read()
    if args.disc:
        module_bytes = read_disc_file(args.disc, r"MODULES\NETGAME.REL")
        if module_bytes is None:
            sys.exit("cannot find MODULES\\NETGAME.REL on the disc %s" % args.disc)
    elif args.rel:
        with open(args.rel, "rb") as f:
            module_bytes = f.read()
    else:
        sys.exit("pass the REL path or --disc")

    actual = hashlib.sha256(module_bytes).hexdigest()
    if actual != NETGAME_SHA256:
        sys.exit("NETGAME.REL has SHA-256 %s, expected %s (USA disc)" % (actual, NETGAME_SHA256))

    sections = read_sections(main_bytes)
    if ".sndata" not in sections:
        sys.exit("main ELF has no .sndata section")
    sndata_addr, sndata_off, sndata_size = sections[".sndata"]
    main_snr2 = Snr2(main_bytes[sndata_off:sndata_off + sndata_size], sndata_addr)

    # The module is itself an SNR2 blob, module-relative (base 0).
    module = Snr2(module_bytes, 0)
    module_size = struct.unpack_from("<I", module_bytes, 0x2C)[0]
    if module_size != len(module_bytes):
        sys.exit("module size field %#x != file size %#x; bss handling not implemented"
                 % (module_size, len(module_bytes)))

    values, stubbed, unresolved = resolve_module(module, main_snr2, args.base)
    if unresolved:
        for name in unresolved:
            print("unresolved import: %s" % name)
        sys.exit("failed: %d unresolved imports" % len(unresolved))

    # Module exports for the main ELF's relocation sites.
    module_exports = {}
    for s in module.symbols:
        if s["type"] in (SYM_GLOBAL, SYM_WEAK):
            module_exports[(s["hash"], s["name"])] = values[s["index"]]

    # Build and relocate the module image.
    module_image = bytearray(module_bytes)
    for field in HEADER_POINTER_FIELDS:
        v = struct.unpack_from("<I", module_image, field)[0]
        if v:
            struct.pack_into("<I", module_image, field, (v + args.base) & 0xFFFFFFFF)

    reloc_counts = {MIPS_R32: 0, MIPS_R26: 0, MIPS_HI16: 0, MIPS_LO16: 0}
    skipped = 0
    for r in module.relocs:
        value = (values[r["symbol"]] + r["addend"]) & 0xFFFFFFFF
        if apply_reloc(module_image, r["site"], r["reloc"], value):
            reloc_counts[r["reloc"]] = reloc_counts.get(r["reloc"], 0) + 1
        else:
            skipped += 1
    stream_relocs = decode_byte_stream(module_bytes, args.base)
    for site, reloc_type, value in stream_relocs:
        if apply_reloc(module_image, site - args.base, reloc_type, value):
            reloc_counts[reloc_type] = reloc_counts.get(reloc_type, 0) + 1
        else:
            skipped += 1

    # Patch the main ELF's relocation sites with the module's exports.
    main_image = Elf(main_bytes)
    patched = 0
    main_unresolved = []
    for r in main_snr2.relocs:
        sym = main_snr2.symbols[r["symbol"]]
        if sym["type"] != SYM_IMPORT:
            sys.exit("main ELF relocation %d references symbol %d (type %d), expected import"
                     % (r["symbol"], sym["index"], sym["type"]))
        value = module_exports.get((sym["hash"], sym["name"]))
        if value is None:
            main_unresolved.append(sym["name"])
            continue
        apply_reloc(main_image.data, main_image.offset_of(r["site"]), r["reloc"], value)
        patched += 1
    if main_unresolved:
        for name in main_unresolved:
            print("main ELF site unresolved against module: %s" % name)
        sys.exit("failed: %d main-ELF sites unresolved" % len(main_unresolved))

    # Move the heap bottom up to the end of the module so newlib's sbrk does
    # not hand the module's own image back to malloc.
    old_end = main_image.loaded_end()
    new_end = (args.base + module_size + 0x7F) & ~0x7F
    for lui_addr, addiu_addr, was, now in patch_heap_bottom(main_image, old_end, new_end):
        print("heap bottom: _end at 0x%08x/0x%08x 0x%08x -> 0x%08x"
              % (lui_addr, addiu_addr, was, now))

    out = build_output(main_image, bytes(module_image), args.base, module_size)
    os.makedirs(os.path.dirname(os.path.abspath(args.output)) or ".", exist_ok=True)
    with open(args.output, "wb") as f:
        f.write(out)

    total_relocs = sum(reloc_counts.values())
    imports_resolved = sum(1 for s in module.symbols if s["type"] == SYM_IMPORT) - len(stubbed)
    print("main ELF: %d symbols, %d relocation sites" % (len(main_snr2.symbols), len(main_snr2.relocs)))
    print("module: %d symbols, %d table relocations, %d stream relocations"
          % (len(module.symbols), len(module.relocs), len(stream_relocs)))
    print("imports resolved: %d" % imports_resolved)
    print("imports stubbed (DNAS.REL out of scope): %d%s"
          % (len(stubbed), (": " + ", ".join(stubbed)) if stubbed else ""))
    print("imports unresolved: %d" % len(unresolved))
    print("module relocations applied: %s (total %d)" %
          (", ".join("%s=%d" % (RELOC_NAMES[t], reloc_counts[t]) for t in sorted(reloc_counts)),
           total_relocs))
    if skipped:
        print("module relocation sites skipped (break placeholder): %d" % skipped)
    print("main ELF sites patched: %d/%d" % (patched, len(main_snr2.relocs)))
    init = struct.unpack_from("<I", module_bytes, 0x18)[0]
    fini = struct.unpack_from("<I", module_bytes, 0x1C)[0]
    print("constructors: init=0x%08x fini=0x%08x (in OUT)"
          % (args.base + init, args.base + fini))
    print("wrote %s" % args.output)

    if args.verify:
        verify(args, main_snr2, module, values, main_image, module_image, module_exports,
               stream_relocs)


def verify(args, main_snr2, module, values, main_image, module_image, module_exports,
           stream_relocs):
    main_export_values = {s["value"] for s in main_snr2.symbols
                          if s["type"] in (SYM_GLOBAL, SYM_WEAK, SYM_ABSOLUTE)}
    ok = checked = 0
    for r in main_snr2.relocs:
        if checked >= 20:
            break
        sym = main_snr2.symbols[r["symbol"]]
        expected = module_exports[(sym["hash"], sym["name"])]
        off = main_image.offset_of(r["site"])
        word = struct.unpack_from("<I", main_image.data, off)[0]
        if r["reloc"] == MIPS_R26:
            target = (r["site"] & 0xF0000000) | ((word & 0x3FFFFFF) << 2)
            good = target == expected
        elif r["reloc"] == MIPS_R32:
            target = word
            good = target == expected
        elif r["reloc"] == MIPS_HI16:
            target = (word & 0xFFFF) << 16
            good = (word & 0xFFFF) == (((expected + 0x8000) >> 16) & 0xFFFF)
        elif r["reloc"] == MIPS_LO16:
            target = word & 0xFFFF
            good = (word & 0xFFFF) == (expected & 0xFFFF)
        else:
            target = word
            good = True
        ok += good
        checked += 1
        print("  site %#08x %s -> %#08x %s" %
              (r["site"], RELOC_NAMES.get(r["reloc"], str(r["reloc"])), expected,
               "OK" if good else "MISMATCH"))

    # 10 module import relocations (the 12-byte table is all imports) plus 10
    # internal relocations from the compact stream.
    mod_ok = mod_checked = 0
    for r in module.relocs[:10]:
        s = module.symbols[r["symbol"]]
        value = (values[s["index"]] + r["addend"]) & 0xFFFFFFFF
        good = value == 0 or value in main_export_values
        mod_ok += good
        mod_checked += 1
        print("  module import reloc %#08x %s -> %#08x %s" %
              (r["site"], RELOC_NAMES.get(r["reloc"], str(r["reloc"])), value,
               "OK" if good else "NOT A MAIN ELF EXPORT"))
    for site, reloc_type, value in stream_relocs[:10]:
        good = args.base <= value < args.base + len(module_image)
        mod_ok += good
        mod_checked += 1
        print("  module internal reloc %#08x %s -> %#08x %s" %
              (site, RELOC_NAMES.get(reloc_type, str(reloc_type)), value,
               "OK" if good else "OUT OF MODULE"))
    print("verify: %d/%d main sites, %d/%d module relocations OK" %
          (ok, checked, mod_ok, mod_checked))


if __name__ == "__main__":
    main()
