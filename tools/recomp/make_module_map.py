#!/usr/bin/env python3
"""Build the netgame.rel (module) part of the PS2Recomp function map.

The combined image (`build/netgame/SLUS_208.45.linked`) holds the module in a
new `.netgame` PT_LOAD segment at 0x00800000. The module has no Ghidra map;
its functions come from its SNR2 symbol table (global, weak and absolute
symbols whose value falls in the code region), and the code those symbols do
not name is closed the same way `make_recomp_map.py` closes the main ELF's
gaps:

1. Switch case blocks. A jump table whose case targets fall outside the
   function that owns the `jr` gets the function extended over them. A `jr`
   that is itself outside any function is a whole switch function; it starts
   at the last entry before the `jr`.
2. Code reached from data. Every word in the module's data region that holds
   the address of code in a gap starts a function there, as do the branch,
   jump and call targets and the code addresses built with lui/addiu.
3. The rest of each gap becomes `FUN_` functions too, with trailing zero
   words trimmed.

The module uses absolute addressing (lui/addiu pairs), not gp-relative, so
constant tracking runs with gp unseeded.

The code region is module offsets [0x100, 0xc5b50); data is [0xc5b80, the end
of the module image). See `link_netgame.py` for how those bounds were found.

This module only computes the rows and jump tables; `make_recomp_map.py`
merges them into `config/coldwinter_functions.csv` and the generated
`[jump_tables]` section of `config/coldwinter.toml`.
"""

import bisect
import os
import struct
import sys
import types

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(HERE, "..", "names"))
sys.path.insert(0, os.path.join(HERE, "..", "netgame"))
sys.path.insert(0, HERE)

import mips  # noqa: E402
import jump_tables  # noqa: E402
from elfimage import ElfImage  # noqa: E402
from link_netgame import (HEADER_POINTER_FIELDS, SYM_ABSOLUTE, SYM_GLOBAL,  # noqa: E402
                          SYM_WEAK, Snr2)

MODULE_BASE = 0x00800000
CODE_START = 0x100    # module-relative, first code word
CODE_END = 0xc5b50    # module-relative, end of code (before serverMessageTypes)
DATA_START = 0xc5b80  # module-relative, first data word

MAX_TABLE = 1024


def hx(v):
    return "0x%08x" % v


def build(linked, base=MODULE_BASE, code_start=CODE_START, code_end=CODE_END,
          data_start=DATA_START):
    """Return (rows, jump_tables, report) for the module, or None if absent.

    `rows` are dicts with `_start`, `_end`, `name`, `fix`, `component`,
    `source` and `module`, ready for `make_recomp_map.py` to merge and format.
    `jump_tables` is a list of `(table, jr, owner_name, targets)` tuples.
    """
    elf = ElfImage(linked)
    if ".netgame" not in elf.by_name:
        return None
    module = bytearray(elf.section_bytes(".netgame"))
    module_size = len(module)

    # Reconstruct the raw REL from the linked image: the linker added `base`
    # to the header's pointer fields and patched relocation sites, but left
    # the symbol table and name strings module-relative. Undo the header
    # fields so Snr2 can parse them with base 0.
    for field in HEADER_POINTER_FIELDS:
        v = struct.unpack_from("<I", module, field)[0]
        if v:
            struct.pack_into("<I", module, field, (v - base) & 0xFFFFFFFF)
    snr2 = Snr2(bytes(module), 0)

    code_lo = base + code_start
    code_hi = base + code_end
    data_lo = base + data_start
    data_hi = base + module_size
    report = []

    # Symbol functions: every exported symbol whose value is code.
    starts = {}
    for s in snr2.symbols:
        if s["type"] in (SYM_GLOBAL, SYM_WEAK):
            v = (base + s["value"]) & 0xFFFFFFFF
        elif s["type"] == SYM_ABSOLUTE:
            v = s["value"]
        else:
            continue
        if not (code_lo <= v < code_hi):
            continue
        if v & 3:
            report.append("skip unaligned symbol %s at %s" % (s["name"], hx(v)))
            continue
        if v not in starts or not starts[v]:
            starts[v] = s["name"]

    rows = []
    addrs = sorted(starts)
    for i, a in enumerate(addrs):
        b = addrs[i + 1] if i + 1 < len(addrs) else code_hi
        rows.append({"_start": a, "_end": b,
                     "name": starts[a] or "FUN_%08x" % a, "fix": ""})

    def make_owner(rows_list):
        list_starts = [r["_start"] for r in rows_list]

        def owner_of(addr):
            i = bisect.bisect_right(list_starts, addr) - 1
            if i >= 0 and rows_list[i]["_start"] <= addr < rows_list[i]["_end"]:
                return rows_list[i]
            return None
        return owner_of

    def compute_gaps(rows_list):
        gaps = []
        prev = code_lo
        for r in rows_list:
            if r["_start"] > prev:
                gaps.append([prev, r["_start"]])
            prev = max(prev, r["_end"])
        if prev < code_hi:
            gaps.append([prev, code_hi])
        return gaps

    gaps = compute_gaps(rows)
    gap_starts = [g[0] for g in gaps]

    def gap_of(a):
        i = bisect.bisect_right(gap_starts, a) - 1
        if i >= 0 and gaps[i][0] <= a < gaps[i][1]:
            return i
        return None

    # Jump tables: every jr on a register other than ra in the code region.
    text = types.SimpleNamespace(addr=code_lo, end=code_hi)
    tables = []
    for a in range(code_lo, code_hi, 4):
        w = elf.u32(a)
        if not jump_tables.is_jr(w) or (w >> 21) & 31 == jump_tables.RA:
            continue
        tables.append({"jr": a, "res": jump_tables.analyze_jr(elf, text, a)})
    table_words = set()
    for t in tables:
        if t["res"]:
            table, count, _ = t["res"]
            table_words.update(table + 4 * i for i in range(count))

    # Entries into gaps: code addresses referenced from data, from another
    # function's control flow, or built as a lui/addiu constant.
    entries = {}
    for a in range(data_lo, data_hi - 3, 4):
        v = elf.u32(a)
        if v & 3 or not (code_lo <= v < code_hi):
            continue
        if a in table_words or gap_of(v) is None:
            continue
        entries.setdefault(v, "data 0x%x" % (a - base))
    for r in rows:
        ins = mips.decode_range(elf, r["_start"], r["_end"])
        for x in ins:
            if (x.is_call or x.is_jump or x.is_branch) and x.target is not None \
                    and not (r["_start"] <= x.target < r["_end"]) \
                    and gap_of(x.target) is not None:
                entries.setdefault(x.target, "%s from %s" % (x.op, r["name"]))
        for x, _regs, hi in mips.track(ins, gp=None, keep_hi=True):
            if x.op in ("addiu", "ori") and x.rs in hi:
                v = (hi[x.rs] + (mips.s16(x.imm) if x.op == "addiu" else x.imm)) & 0xFFFFFFFF
                if not v & 3 and code_lo <= v < code_hi and gap_of(v) is not None:
                    entries.setdefault(v, "address built in " + r["name"])

    def first_code(lo, hi):
        a = lo
        while a < hi and elf.u32(a) == 0:
            a += 4
        return a

    def trim_end(lo, hi):
        while hi > lo + 4 and elf.u32(hi - 4) == 0:
            hi -= 4
        return hi

    def next_boundary(after, gap_end, exclude=()):
        cands = [e for e in entries if after < e < gap_end and e not in exclude]
        return min(cands) if cands else gap_end

    new_rows = []
    covered = []

    def read_table(table, count):
        return [elf.u32(table + 4 * i) for i in range(count)]

    # 1. Case blocks outside their owner, and switch functions outside any.
    unsized = []
    for t in tables:
        if t["res"] is None:
            unsized.append(t)
            continue
        table, count, _ = t["res"]
        targets = read_table(table, count)
        if any(x is None or not (code_lo <= x < code_hi) or x & 3 for x in targets):
            t["res"] = None
            unsized.append(t)
            continue
        owner = make_owner(rows)(t["jr"])
        outside = sorted({x for x in targets
                          if not owner or not (owner["_start"] <= x < owner["_end"])})
        t["targets"] = targets
        if not outside:
            continue
        gi = gap_of(outside[0])
        if gi is None or any(gap_of(x) != gi for x in outside):
            report.append("UNHANDLED table at %s (jr %s): targets in several places"
                          % (hx(table), hx(t["jr"])))
            continue
        g = gaps[gi]
        tset = set(targets)
        end = trim_end(g[0], next_boundary(max(outside), g[1], tset))
        if owner and owner["_end"] == g[0]:
            report.append("extend %s %s..%s -> %s: %d case targets of the table at %s"
                          % (owner["name"], hx(owner["_start"]), hx(owner["_end"]),
                             hx(end), len(outside), hx(table)))
            owner["_end"] = end
            owner["fix"] = "extended over switch case blocks (table %s)" % hx(table)
            covered.append((g[0], end))
        elif owner is None and g[0] <= t["jr"] < g[1]:
            start = first_code(g[0], t["jr"])
            prior = [e for e in entries if g[0] <= e <= t["jr"] and e not in tset]
            if prior:
                start = max(prior)
            new_rows.append({"name": "FUN_%08x" % start, "_start": start, "_end": end,
                             "fix": "switch function outside the symbol map (table %s)" % hx(table)})
            covered.append((start, end))
            report.append("new switch function %s..%s (jr %s, table %s)"
                          % (hx(start), hx(end), hx(t["jr"]), hx(table)))
        else:
            report.append("UNHANDLED table at %s (jr %s): owner does not end where its cases start"
                          % (hx(table), hx(t["jr"])))

    # 2 and 3. The rest of each gap.
    def is_covered(a):
        return any(s <= a < e for s, e in covered)

    for g in gaps:
        lo, hi = g
        points = sorted(e for e in entries if lo <= e < hi and not is_covered(e))
        cuts = []
        a = first_code(lo, hi)
        if a < hi and not is_covered(a) and (not points or a < points[0]):
            cuts.append((a, "unreferenced code in a gap"))
        cuts += [(p, "entry: " + entries[p]) for p in points]
        for i, (s, why) in enumerate(cuts):
            e = cuts[i + 1][0] if i + 1 < len(cuts) else hi
            for cs, ce in covered:
                if s < cs < e:
                    e = cs
            e = trim_end(s, e)
            if all(elf.u32(x) == 0 for x in range(s, e, 4)):
                continue
            new_rows.append({"name": "FUN_%08x" % s, "_start": s, "_end": e, "fix": why})

    all_rows = sorted(rows + new_rows, key=lambda r: r["_start"])
    for a, b in zip(all_rows, all_rows[1:]):
        if a["_end"] > b["_start"]:
            raise SystemExit("module map overlap: %s %s" % (a["name"], b["name"]))
    for r in all_rows:
        r["_end"] = min(r["_end"], code_hi)
        r["component"] = "netgame"
        r["source"] = "snr2" if r in rows else "recomp"
        r["module"] = "netgame"

    owner_of = make_owner(all_rows)

    # Size the tables that have no bounds check now that owners are final.
    known_tables = sorted(t["res"][0] for t in tables if t["res"])
    for t in unsized:
        owner = owner_of(t["jr"])
        table = table_address_without_bound(elf, text, t["jr"])
        if owner is None or table is None:
            report.append("dynamic jr %s in %s: not a jump table (stays a runtime dispatch)"
                          % (hx(t["jr"]), owner["name"] if owner else "?"))
            continue
        nxt = [k for k in known_tables if k > table]
        limit = min(nxt) if nxt else table + 4 * MAX_TABLE
        targets = []
        a = table
        while a < limit and len(targets) < MAX_TABLE:
            v = elf.u32(a)
            if v is None or v & 3 or not (owner["_start"] <= v < owner["_end"]):
                break
            targets.append(v)
            a += 4
        if len(targets) < 2:
            report.append("dynamic jr %s in %s: table at %s did not size"
                          % (hx(t["jr"]), owner["name"], hx(table)))
            continue
        t["res"] = (table, len(targets), None)
        t["targets"] = targets
        known_tables = sorted(known_tables + [table])
        report.append("table without a bounds check at %s (jr %s in %s): %d entries, sized by the owner's range"
                      % (hx(table), hx(t["jr"]), owner["name"], len(targets)))

    # Every table must now point inside the function that owns its jr.
    jt = []
    for t in tables:
        if not t["res"]:
            continue
        owner = owner_of(t["jr"])
        targets = t["targets"]
        bad = [x for x in targets
               if not owner or not (owner["_start"] <= x < owner["_end"])]
        if bad:
            report.append("UNHANDLED table at %s: %d targets outside %s"
                          % (hx(t["res"][0]), len(bad), owner and owner["name"]))
            continue
        jt.append((t["res"][0], t["jr"], owner["name"], targets))
    jt.sort()

    code_bytes = sum(r["_end"] - r["_start"] for r in all_rows)
    report.append("module code bytes in functions: %d of %d"
                  % (code_bytes, code_hi - code_lo))
    report.append("module jump tables: %d (%d entries)"
                  % (len(jt), sum(len(t[3]) for t in jt)))
    return all_rows, jt, report


def table_address_without_bound(elf, text, jr_addr, window=40):
    """Table address for lui/addiu/addu/lw/jr when there is no bounds check."""
    w = elf.u32(jr_addr)
    jreg = (w >> 21) & 31
    lo = max(text.addr, jr_addr - window * 4)
    a = jr_addr - 4
    while a >= lo:
        x = elf.u32(a)
        if jump_tables.writes(x) == jreg:
            op, rs, rt, rd, sa, fn, imm = jump_tables.fields(x)
            if op not in (0x23, 0x27):
                return None
            ptr, off = rs, (imm - 0x10000 if imm & 0x8000 else imm)
            b = a - 4
            while b >= lo:
                y = elf.u32(b)
                if jump_tables.writes(y) == ptr:
                    op2, rs2, rt2, rd2, _, fn2, _ = jump_tables.fields(y)
                    if op2 != 0 or fn2 not in (0x21, 0x2d):
                        return None
                    for base_reg in (rs2, rt2):
                        base = jump_tables.resolve_constant(elf, lo, b, base_reg)
                        if base is not None:
                            return (base + off) & 0xFFFFFFFF
                    return None
                b -= 4
            return None
        a -= 4
    return None


def main():
    root = os.path.normpath(os.path.join(HERE, "..", ".."))
    result = build(os.path.join(root, "build/netgame/SLUS_208.45.linked"))
    if result is None:
        print("no module linked (build/netgame/SLUS_208.45.linked)")
        return
    rows, jt, report = result
    print("module functions: %d" % len(rows))
    for line in report:
        print("  " + line)
    print("rows (first 30):")
    for r in rows[:30]:
        print("  %s..%s %-8s %s" % (hx(r["_start"]), hx(r["_end"]), r["source"], r["name"]))
    print("jump tables: %d" % len(jt))


if __name__ == "__main__":
    main()
