"""Just enough R5900 decoding for the naming tools.

Covers the integer instructions that build constants and addresses (lui,
addiu, ori, daddiu, the register moves), loads and stores, calls, jumps and
branches. Anything else decodes as "other", with the destination register
when it is a plain R-type or I-type write, so constant tracking can forget
clobbered registers.

The main helper is `track()`, a straight-line constant propagator over one
function body. It knows nothing about control flow: register values are
dropped at every branch target and after every call, which keeps it
conservative. That is enough to recover the arguments of most calls
(`li a1, 0x116; jal RwEngineRegisterPlugin`) and the addresses formed with
lui/addiu pairs, including the common case where the low half sits in the
branch or call delay slot.
"""

import struct

REG_NAMES = ["zero", "at", "v0", "v1", "a0", "a1", "a2", "a3",
             "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
             "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7",
             "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"]
A0, A1, A2, A3 = 4, 5, 6, 7
GP, SP, RA = 28, 29, 31

BRANCH_OPS = {0x04: "beq", 0x05: "bne", 0x06: "blez", 0x07: "bgtz",
              0x14: "beql", 0x15: "bnel", 0x16: "blezl", 0x17: "bgtzl"}
LOAD_OPS = {0x20: "lb", 0x21: "lh", 0x23: "lw", 0x24: "lbu", 0x25: "lhu",
            0x27: "lwu", 0x37: "ld", 0x1e: "lq", 0x31: "lwc1", 0x22: "lwl", 0x26: "lwr",
            0x1a: "ldl", 0x1b: "ldr"}
STORE_OPS = {0x28: "sb", 0x29: "sh", 0x2b: "sw", 0x3f: "sd", 0x1f: "sq", 0x39: "swc1",
             0x2a: "swl", 0x2e: "swr", 0x2c: "sdl", 0x2d: "sdr"}


def s16(x):
    return x - 0x10000 if x & 0x8000 else x


class Insn:
    __slots__ = ("addr", "word", "op", "rs", "rt", "rd", "imm", "target", "dest",
                 "is_branch", "is_call", "is_jump", "has_delay")

    def __init__(self, addr, word):
        self.addr = addr
        self.word = word
        op = word >> 26
        rs = (word >> 21) & 31
        rt = (word >> 16) & 31
        rd = (word >> 11) & 31
        funct = word & 0x3f
        self.rs, self.rt, self.rd = rs, rt, rd
        self.imm = word & 0xffff
        self.target = None
        self.dest = None
        self.is_branch = self.is_call = self.is_jump = self.has_delay = False
        self.op = "other"
        if op == 0x0f:
            self.op, self.dest = "lui", rt
        elif op == 0x09:
            self.op, self.dest = "addiu", rt
        elif op == 0x19:
            self.op, self.dest = "daddiu", rt
        elif op == 0x0d:
            self.op, self.dest = "ori", rt
        elif op in (0x08, 0x18, 0x0a, 0x0b, 0x0c, 0x0e):
            self.dest = rt
        elif op == 0x03:
            self.op, self.is_call, self.has_delay = "jal", True, True
            self.target = ((addr + 4) & 0xF0000000) | ((word & 0x3ffffff) << 2)
            self.dest = RA
        elif op == 0x02:
            self.op, self.is_jump, self.has_delay = "j", True, True
            self.target = ((addr + 4) & 0xF0000000) | ((word & 0x3ffffff) << 2)
        elif op in BRANCH_OPS:
            self.op, self.is_branch, self.has_delay = BRANCH_OPS[op], True, True
            self.target = (addr + 4 + (s16(self.imm) << 2)) & 0xffffffff
        elif op == 0x01 and rt in (0, 1, 2, 3, 0x10, 0x11, 0x12, 0x13):
            self.op, self.is_branch, self.has_delay = "regimm", True, True
            self.target = (addr + 4 + (s16(self.imm) << 2)) & 0xffffffff
            if rt >= 0x10:
                self.is_call, self.dest = True, RA
        elif op in LOAD_OPS:
            self.op = LOAD_OPS[op]
            if op not in (0x31,):
                self.dest = rt
        elif op in STORE_OPS:
            self.op = STORE_OPS[op]
        elif op == 0x00:
            if funct == 0x08:
                self.op, self.is_jump, self.has_delay = "jr", True, True
            elif funct == 0x09:
                self.op, self.is_call, self.has_delay, self.dest = "jalr", True, True, rd
            elif funct == 0x0c:
                self.op = "syscall"
            elif funct in (0x21, 0x25, 0x2d) and rt == 0:
                self.op, self.dest = "move", rd   # addu/or/daddu rd, rs, zero
            elif funct in (0x21, 0x25, 0x2d) and rs == 0:
                self.op, self.dest = "move_rt", rd
            else:
                self.dest = rd if word else None
        elif op == 0x11:
            # COP1: mfc1/cfc1 write a GPR
            if rs in (0, 2):
                self.dest = rt
            elif rs == 8:
                self.op, self.is_branch, self.has_delay = "bc1", True, True
                self.target = (addr + 4 + (s16(self.imm) << 2)) & 0xffffffff
        elif op == 0x12:
            if rs in (1, 2):  # qmfc2 / cfc2
                self.dest = rt
            elif rs == 8:
                self.op, self.is_branch, self.has_delay = "bc2", True, True
                self.target = (addr + 4 + (s16(self.imm) << 2)) & 0xffffffff
        elif op == 0x10:
            if rs == 0:  # mfc0
                self.dest = rt
        elif op == 0x1c:
            # MMI: most write rd
            self.dest = rd
        if self.dest == 0:
            self.dest = None


def decode_range(elf, start, end):
    data = elf.read(start, end - start)
    out = []
    for i in range(0, len(data) - 3, 4):
        out.append(Insn(start + i, struct.unpack_from("<I", data, i)[0]))
    return out


def track(insns, gp=None, branch_targets=None, keep_hi=False):
    """Yield (insn, regs_before) with known constant register values.

    regs_before maps register number to a 32-bit value known just before the
    instruction executes. For an instruction in a delay slot, the effects of
    the slot are applied before the branch or call is reported: the caller
    sees the call (or the memory access) with the arguments it really gets.
    Values are dropped at branch targets and after calls (except gp and sp).

    With `keep_hi`, a third value is yielded: register -> the last lui value
    written to it in linear order, kept across branch targets and calls until
    the register is written again. GCC often hoists the lui of an address
    above a branch and puts the low half after the join, so this finds
    addresses that the strict tracker drops. Callers treat these as
    candidates and check that the result points at something sensible.
    """
    regs = {0: 0}
    if gp is not None:
        regs[GP] = gp
    targets = branch_targets if branch_targets is not None else {
        i.target for i in insns if i.is_branch or i.is_jump}
    pending = None
    hi = {}
    for ins in insns:
        if ins.addr in targets and pending is None:
            regs = {0: 0, GP: regs.get(GP)} if GP in regs else {0: 0}
        snapshot = dict(regs)
        if pending is not None:
            # this is a delay slot: apply it first, then report the branch/call
            hi_before = dict(hi)
            apply(ins, regs)
            update_hi(ins, hi)
            if keep_hi:
                yield ins, snapshot, hi_before
                yield pending, dict(regs), dict(hi)
            else:
                yield ins, snapshot
                yield pending, dict(regs)
            update_hi(pending, hi)
            if pending.is_call:
                keep = {r: regs[r] for r in (0, GP, SP) if r in regs}
                for r in (16, 17, 18, 19, 20, 21, 22, 23, 30):  # saved registers survive
                    if r in regs:
                        keep[r] = regs[r]
                regs = keep
            elif pending.is_jump or pending.is_branch:
                pass
            pending = None
            continue
        if ins.has_delay:
            pending = ins
            continue
        hi_before = dict(hi) if keep_hi else None
        apply(ins, regs)
        update_hi(ins, hi)
        if keep_hi:
            yield ins, snapshot, hi_before
        else:
            yield ins, snapshot


def update_hi(ins, hi):
    if ins.op == "lui":
        hi[ins.dest] = (ins.imm << 16) & 0xffffffff
    elif ins.dest is not None:
        hi.pop(ins.dest, None)


def apply(ins, regs):
    op = ins.op
    v = None
    if op == "lui":
        v = (ins.imm << 16) & 0xffffffff
    elif op in ("addiu", "daddiu"):
        if ins.rs in regs:
            v = (regs[ins.rs] + s16(ins.imm)) & 0xffffffff
    elif op == "ori":
        if ins.rs in regs:
            v = regs[ins.rs] | ins.imm
    elif op == "move":
        if ins.rs in regs:
            v = regs[ins.rs]
    elif op == "move_rt":
        if ins.rt in regs:
            v = regs[ins.rt]
    if ins.dest is not None:
        if v is None:
            regs.pop(ins.dest, None)
        else:
            regs[ins.dest] = v


def mem_address(ins, regs):
    """Effective address of a load or store when the base register is known."""
    if ins.op in LOAD_OPS.values() or ins.op in STORE_OPS.values():
        if ins.rs in regs:
            return (regs[ins.rs] + s16(ins.imm)) & 0xffffffff
    return None
