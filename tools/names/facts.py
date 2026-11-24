"""Per-function facts for the Phase 2 namers, computed from the ELF and the
Ghidra function boundaries (build/ghidra/phase2/.../func_bodies.csv).

For every function:
  - calls: (site, target, args) for each jal and jalr (target None for
    jalr), where args maps a0..a3 to a constant when the straight-line
    tracker in mips.py knows it;
  - addrs: every 32-bit address the function forms (lui/addiu, lui/ori, gp
    relative) or loads from or stores to, with the instruction address;
  - syscalls: (site, v1 value) for each syscall instruction.

The tracker is conservative and misses values that flow through branches or
memory, so the namers treat a missing fact as "unknown", never as "absent".
Ghidra's own references (refs.csv) are merged into addrs when present.
"""

import csv
import os
import sys
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mips  # noqa: E402

GP_VALUE = 0x00719ff0


class Function:
    __slots__ = ("entry", "end", "name", "source", "calls", "addrs", "syscalls",
                 "insns", "callers", "stores_ptr")

    def __init__(self, entry, end, name, source):
        self.entry = entry
        self.end = end            # exclusive
        self.name = name
        self.source = source
        self.calls = []           # (site, target, {reg: value})
        self.addrs = []           # (site, address)
        self.syscalls = []        # (site, number or None)
        self.insns = 0
        self.callers = set()
        self.stores_ptr = []      # (site, value stored, base reg, offset): sw of a known constant

    @property
    def size(self):
        return self.end - self.entry


def load_functions(path):
    funcs = {}
    with open(path) as f:
        for row in csv.DictReader(f):
            entry = int(row["entry"], 16)
            end = int(row["max"], 16) + 1
            funcs[entry] = Function(entry, end, row["name"], row["source"])
    return funcs


def analyze(elf, funcs, refs_path=None):
    text = elf.by_name[".text"]
    for fn in funcs.values():
        if not (text.addr <= fn.entry < text.end):
            continue
        # Bodies can be non-contiguous; decode up to the next function start
        # or the body maximum, whichever is first.
        insns = mips.decode_range(elf, fn.entry, min(fn.end, text.end))
        fn.insns = len(insns)
        for ins, regs, hi in mips.track(insns, gp=GP_VALUE, keep_hi=True):
            if ins.op in ("jal", "jalr"):
                args = {r: regs[r] for r in (mips.A0, mips.A1, mips.A2, mips.A3) if r in regs}
                fn.calls.append((ins.addr, ins.target if ins.op == "jal" else None, args))
            elif ins.op == "syscall":
                fn.syscalls.append((ins.addr, regs.get(3)))
            if ins.op in ("addiu", "ori", "daddiu") and ins.rs != 0:
                base = regs.get(ins.rs)
                if base is None or (ins.rs != mips.GP and base & 0xffff):
                    base = hi.get(ins.rs)
                if base is not None and (ins.rs == mips.GP or base & 0xffff == 0):
                    if ins.op == "ori":
                        v = base | ins.imm
                    else:
                        v = (base + mips.s16(ins.imm)) & 0xffffffff
                    fn.addrs.append((ins.addr, v))
            a = mips.mem_address(ins, regs)
            if a is None and ins.rs in hi and ins.rs != mips.SP:
                a = mips.mem_address(ins, hi)
            if a is not None and ins.rs != mips.SP:
                fn.addrs.append((ins.addr, a))
            if ins.op in ("sw",) and ins.rt in regs and ins.rt != 0 and ins.rs != mips.SP:
                fn.stores_ptr.append((ins.addr, regs[ins.rt], ins.rs, mips.s16(ins.imm)))
    if refs_path and os.path.exists(refs_path):
        with open(refs_path) as f:
            for row in csv.DictReader(f):
                if not row["func"]:
                    continue
                fn = funcs.get(int(row["func"], 16))
                if fn is None:
                    continue
                fn.addrs.append((int(row["from"], 16), int(row["to"], 16)))
    for fn in funcs.values():
        for _, target, _ in fn.calls:
            callee = funcs.get(target) if target is not None else None
            if callee is not None:
                callee.callers.add(fn.entry)
    return funcs


def addr_index(funcs):
    """Map address -> set of function entries that reference it."""
    idx = defaultdict(set)
    for fn in funcs.values():
        for _, a in fn.addrs:
            idx[a].add(fn.entry)
    return idx
