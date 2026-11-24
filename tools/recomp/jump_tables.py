#!/usr/bin/env python3
"""Find the switch jump tables in the Cold Winter ELF.

GCC 2.9x compiles a dense `switch` into this shape (registers vary, and the
`lui` often sits in the delay slot of the bounds-check branch):

    sltiu  t, idx, N          # bounds check
    beqz   t, default
    lui    base, %hi(table)
    sll    idx, idx, 2
    addiu  base, base, %lo(table)    # or the %lo is the lw offset
    addu   ptr, idx, base
    lw     target, 0(ptr)
    jr     target

For every `jr` on a register other than `ra` this walks back over the
instructions before it, recovers the table address and the case count, and
reads the table. A table counts only when all N entries point into `.text`.

PS2Recomp finds these tables itself, but only keeps case targets that lie
inside the function that owns the `jr`. Ghidra left many case blocks outside
their function (Phase 2: 3,668 instructions in no function), so this tool
also reports, per table, which targets fall outside the owner and where.
`make_recomp_map.py` uses the result to give those case blocks back to their
function.

Output: CSV with one row per jr site.
"""

import argparse
import csv
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "names"))

from elfimage import ElfImage  # noqa: E402

RA = 31


def s16(x):
    return x - 0x10000 if x & 0x8000 else x


def fields(w):
    return (w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31,
            (w >> 6) & 31, w & 0x3f, w & 0xffff)


def is_jr(w):
    op, rs, rt, rd, sa, fn, _ = fields(w)
    return op == 0 and fn == 0x08


def writes(w):
    """Destination GPR of an instruction, or None (only what we need)."""
    op, rs, rt, rd, sa, fn, imm = fields(w)
    if op == 0:
        if fn in (0x08, 0x0c, 0x0d, 0x0f, 0x18, 0x19, 0x1a, 0x1b, 0x11, 0x13):
            return None
        return rd or None
    if op in (0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x18, 0x19,
              0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x37, 0x1a,
              0x1b, 0x1e):
        return rt or None
    if op == 0x03:
        return RA
    if op == 0x1c:
        return rd or None
    if op in (0x10, 0x11, 0x12) and rs in (0, 1, 2):
        return rt or None
    return None


def load_functions(path):
    funcs = []
    with open(path, newline="") as f:
        for row in csv.DictReader(f):
            funcs.append((int(row["start"], 16), int(row["end"], 16), row["name"]))
    funcs.sort()
    return funcs


def owner_of(funcs, starts, addr):
    import bisect
    i = bisect.bisect_right(starts, addr) - 1
    if i >= 0 and funcs[i][0] <= addr < funcs[i][1]:
        return funcs[i]
    return None


def resolve_constant(elf, lo_bound, at, reg):
    """Value of `reg` just before `at`, from a lui and addiu/ori pair.

    Walks back linearly (no control flow) to `lo_bound`. Returns None when
    the register is written by anything else first.
    """
    low = 0
    have_low = False
    a = at - 4
    while a >= lo_bound:
        w = elf.u32(a)
        op, rs, rt, rd, sa, fn, imm = fields(w)
        if writes(w) == reg:
            if op == 0x0f:  # lui
                return ((imm << 16) + low) & 0xffffffff
            if op == 0x09 and rs == reg and not have_low:  # addiu reg, reg, lo
                low, have_low = s16(imm), True
            elif op == 0x0d and rs == reg and not have_low:  # ori
                low, have_low = imm, True
            else:
                return None
        a -= 4
    return None


def analyze_jr(elf, text, jr_addr, window=40):
    """Return (table, count, index_reg) for a GCC switch jr, or None."""
    w = elf.u32(jr_addr)
    _, jreg, _, _, _, _, _ = fields(w)
    lo_bound = max(text.addr, jr_addr - window * 4)
    # lw jreg, off(ptr)
    a = jr_addr - 4
    lw = None
    while a >= lo_bound:
        x = elf.u32(a)
        if writes(x) == jreg:
            op, rs, rt, rd, sa, fn, imm = fields(x)
            if op in (0x23, 0x27):
                lw = (a, rs, s16(imm))
            break
        a -= 4
    if lw is None:
        return None
    lw_addr, ptr, off = lw
    # addu ptr, x, y
    a = lw_addr - 4
    addu = None
    while a >= lo_bound:
        x = elf.u32(a)
        if writes(x) == ptr:
            op, rs, rt, rd, sa, fn, imm = fields(x)
            if op == 0 and fn in (0x21, 0x2d):
                addu = (a, rs, rt)
            break
        a -= 4
    if addu is None:
        return None
    addu_addr, ra_, rb_ = addu
    # one operand is the table base constant, the other the scaled index
    for base_reg, idx_reg in ((ra_, rb_), (rb_, ra_)):
        base = resolve_constant(elf, lo_bound, addu_addr, base_reg)
        if base is None:
            continue
        table = (base + off) & 0xffffffff
        # sll idx, src, 2
        a = addu_addr - 4
        src = None
        while a >= lo_bound:
            x = elf.u32(a)
            if writes(x) == idx_reg:
                op, rs, rt, rd, sa, fn, imm = fields(x)
                if op == 0 and fn == 0x00 and sa == 2:
                    src = (a, rt)
                break
            a -= 4
        if src is None:
            continue
        sll_addr, src_reg = src
        # sltiu t, src, N (the bounds check). The index may be copied or
        # sign-extended on the way (`dsll32 r, r, 0; dsra32 r, r, 0`, moves);
        # follow those back to the register the bounds check tests.
        a = sll_addr - 4
        count = None
        while a >= lo_bound:
            x = elf.u32(a)
            op, rs, rt, rd, sa, fn, imm = fields(x)
            if op == 0x0b and rs == src_reg:
                count = imm
                break
            if writes(x) == src_reg:
                if op == 0 and fn in (0x3c, 0x3f) and sa == 0:  # dsll32/dsra32 r, x, 0
                    src_reg = rt
                elif op == 0 and fn in (0x21, 0x25, 0x2d) and rt == 0:  # move
                    src_reg = rs
                else:
                    break
            a -= 4
        if count:
            return table, count, src_reg
    return None


def main():
    root = os.path.normpath(os.path.join(HERE, "..", ".."))
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--elf", default=os.path.join(root, "game/retail/SLUS_208.45"))
    ap.add_argument("--functions", default=os.path.join(root, "docs/data/retail_functions.csv"))
    ap.add_argument("--out", default=os.path.join(root, "build/recomp/jump_tables.csv"))
    args = ap.parse_args()

    elf = ElfImage(args.elf)
    text = elf.by_name[".text"]
    funcs = load_functions(args.functions)
    starts = [f[0] for f in funcs]

    rows = []
    for a in range(text.addr, text.end, 4):
        w = elf.u32(a)
        if not is_jr(w):
            continue
        reg = (w >> 21) & 31
        if reg == RA:
            continue
        own = owner_of(funcs, starts, a)
        res = analyze_jr(elf, text, a)
        row = {"jr": "0x%08x" % a, "reg": reg,
               "function": own[2] if own else "", "fstart": "0x%08x" % own[0] if own else "",
               "fend": "0x%08x" % own[1] if own else "",
               "table": "", "count": "", "targets": "", "outside": "", "status": ""}
        if res is None:
            row["status"] = "unresolved"
            rows.append(row)
            continue
        table, count, _ = res
        targets = []
        ok = True
        for i in range(count):
            t = elf.u32(table + 4 * i)
            if t is None or not (text.addr <= t < text.end) or t & 3:
                ok = False
                break
            targets.append(t)
        if not ok:
            row["status"] = "bad-table"
            row["table"] = "0x%08x" % table
            row["count"] = count
            rows.append(row)
            continue
        uniq = sorted(set(targets))
        outside = [t for t in uniq if not own or not (own[0] <= t < own[1])]
        row.update(table="0x%08x" % table, count=count,
                   targets=" ".join("0x%08x" % t for t in targets),
                   outside=" ".join("0x%08x" % t for t in outside),
                   status="ok" if not outside else "outside")
        rows.append(row)

    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    with open(args.out, "w", newline="") as f:
        wr = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        wr.writeheader()
        wr.writerows(rows)
    from collections import Counter
    c = Counter(r["status"] for r in rows)
    print("jr sites (not ra): %d  %s" % (len(rows), dict(c)))


if __name__ == "__main__":
    main()
