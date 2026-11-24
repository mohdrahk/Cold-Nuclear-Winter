#!/usr/bin/env python3
"""VU micro-instruction disassembler (upper and lower), for reading VU1 programs out of N0/N1
captures (tools/render/capture_dump.py keeps each kick's 16 KB of code memory).

    python -I tools/vu/vudis.py CAPTURE ENTRY [END] [--hash CODEHASH]

Prints ENTRY to END (byte addresses in VU1 code memory, default ENTRY + 0x400) from the code of the
first kick with that entry PC (or with that code hash). Branch targets are byte addresses. Written
for reading, not round trips: rare instructions print as their opcode.
"""
import struct
import sys

BC = "xyzw"


def dest(v):
    return "".join(c for c, b in zip("xyzw", (8, 4, 2, 1)) if v & b)


UPPER = {}
for i, n in enumerate(("add", "sub", "madd", "msub", "max", "mini", "mul")):
    for b in range(4):
        UPPER[i * 4 + b] = (n + BC[b], "bc")
UPPER.update({0x1C: ("mulq", "q"), 0x1D: ("maxi", "i"), 0x1E: ("muli", "i"), 0x1F: ("minii", "i"),
              0x20: ("addq", "q"), 0x21: ("maddq", "q"), 0x22: ("addi", "i"), 0x23: ("maddi", "i"),
              0x24: ("subq", "q"), 0x25: ("msubq", "q"), 0x26: ("subi", "i"), 0x27: ("msubi", "i"),
              0x28: ("add", "3"), 0x29: ("madd", "3"), 0x2A: ("mul", "3"), 0x2B: ("max", "3"),
              0x2C: ("sub", "3"), 0x2D: ("msub", "3"), 0x2E: ("opmsub", "3"), 0x2F: ("mini", "3")})
UPPER_EXT = {}
for i, n in enumerate(("adda", "suba", "madda", "msuba")):
    for b in range(4):
        UPPER_EXT[i * 4 + b] = (n + BC[b], "abc")
for i, n in enumerate(("itof0", "itof4", "itof12", "itof15", "ftoi0", "ftoi4", "ftoi12", "ftoi15")):
    UPPER_EXT[0x10 + i] = (n, "2")
for b in range(4):
    UPPER_EXT[0x18 + b] = ("mula" + BC[b], "abc")
UPPER_EXT.update({0x1C: ("mulaq", "aq"), 0x1D: ("abs", "2"), 0x1E: ("mulai", "ai"), 0x1F: ("clipw", "clip"),
                  0x20: ("addaq", "aq"), 0x21: ("maddaq", "aq"), 0x22: ("addai", "ai"), 0x23: ("maddai", "ai"),
                  0x24: ("subaq", "aq"), 0x25: ("msubaq", "aq"), 0x26: ("subai", "ai"), 0x27: ("msubai", "ai"),
                  0x28: ("adda", "a3"), 0x29: ("madda", "a3"), 0x2A: ("mula", "a3"), 0x2C: ("suba", "a3"),
                  0x2D: ("msuba", "a3"), 0x2E: ("opmula", "a3"), 0x2F: ("nop", "nop")})


def upper(w):
    d = dest((w >> 21) & 15)
    ft, fs, fd = (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
    op = w & 0x3F
    flags = "".join(f for f, b in (("[I]", 31), ("[E]", 30), ("[M]", 29), ("[D]", 28), ("[T]", 27)) if w >> b & 1)
    if op >= 0x3C:
        e = (((w >> 6) & 31) << 2) | (w & 3)
        n, k = UPPER_EXT.get(e, (f"upper_ext_{e:#x}", "?"))
        if k == "nop":
            s = "nop"
        elif k == "2":
            s = f"{n}.{d} vf{ft}, vf{fs}"
        elif k == "abc":
            s = f"{n}.{d} acc, vf{fs}, vf{ft}"
        elif k in ("aq", "ai"):
            s = f"{n}.{d} acc, vf{fs}, {'q' if k == 'aq' else 'i'}"
        elif k == "a3":
            s = f"{n}.{d} acc, vf{fs}, vf{ft}"
        elif k == "clip":
            s = f"clipw.xyz vf{fs}, vf{ft}w"
        else:
            s = n
    else:
        n, k = UPPER.get(op, (f"upper_{op:#x}", "?"))
        if k == "bc":
            s = f"{n}.{d} vf{fd}, vf{fs}, vf{ft}{BC[op & 3]}"
        elif k in ("q", "i"):
            s = f"{n}.{d} vf{fd}, vf{fs}, {k}"
        else:
            s = f"{n}.{d} vf{fd}, vf{fs}, vf{ft}"
    return s + (" " + flags if flags else "")


LOWER_EXT = {0x30: "move", 0x31: "mr32", 0x34: "lqi", 0x35: "sqi", 0x36: "lqd", 0x37: "sqd", 0x38: "div",
             0x39: "sqrt", 0x3A: "rsqrt", 0x3B: "waitq", 0x3C: "mtir", 0x3D: "mfir", 0x3E: "ilwr", 0x3F: "iswr",
             0x40: "rnext", 0x41: "rget", 0x42: "rinit", 0x43: "rxor", 0x64: "mfp", 0x68: "xtop", 0x69: "xitop",
             0x6C: "xgkick", 0x70: "esadd", 0x71: "ersadd", 0x72: "eleng", 0x73: "erleng", 0x74: "eatanxy",
             0x75: "eatanxz", 0x76: "esum", 0x78: "esqrt", 0x79: "ersqrt", 0x7A: "ercpr", 0x7B: "waitp",
             0x7C: "esin", 0x7D: "eatan", 0x7E: "eexp"}
BRANCH = {0x20: "b", 0x21: "bal", 0x28: "ibeq", 0x29: "ibne", 0x2C: "ibltz", 0x2D: "ibgtz", 0x2E: "iblez", 0x2F: "ibgez"}


def imm11(w):
    v = w & 0x7FF
    return v - 0x800 if v & 0x400 else v


def lower(w, pc):
    top = w >> 25
    ft, fs, fd = (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
    d = dest((w >> 21) & 15)
    if top == 0x40:
        op = w & 0x3F
        if op == 0x30:
            return f"iadd vi{fd}, vi{fs}, vi{ft}"
        if op == 0x31:
            return f"isub vi{fd}, vi{fs}, vi{ft}"
        if op == 0x32:
            v = (w >> 6) & 31
            return f"iaddi vi{ft}, vi{fs}, {v - 32 if v & 16 else v}"
        if op == 0x34:
            return f"iand vi{fd}, vi{fs}, vi{ft}"
        if op == 0x35:
            return f"ior vi{fd}, vi{fs}, vi{ft}"
        if op >= 0x3C:
            e = (((w >> 6) & 31) << 2) | (w & 3)
            n = LOWER_EXT.get(e, f"lower_ext_{e:#x}")
            fsf, ftf = BC[(w >> 21) & 3], BC[(w >> 23) & 3]
            if n in ("move", "mr32"):
                return f"{n}.{d} vf{ft}, vf{fs}"
            if n in ("lqi", "lqd"):
                return f"{n}.{d} vf{ft}, (vi{fs}{'++' if n == 'lqi' else '--'})"
            if n in ("sqi", "sqd"):
                return f"{n}.{d} vf{fs}, (vi{ft}{'++' if n == 'sqi' else '--'})"
            if n in ("div", "rsqrt"):
                return f"{n} q, vf{fs}{fsf}, vf{ft}{ftf}"
            if n == "sqrt":
                return f"sqrt q, vf{ft}{ftf}"
            if n == "mtir":
                return f"mtir vi{ft}, vf{fs}{fsf}"
            if n == "mfir":
                return f"mfir.{d} vf{ft}, vi{fs}"
            if n in ("ilwr", "iswr"):
                return f"{n}.{d} vi{ft}, (vi{fs})"
            if n in ("xtop", "xitop"):
                return f"{n} vi{ft}"
            if n == "xgkick":
                return f"xgkick vi{fs}"
            if n in ("mfp", "rget", "rnext"):
                return f"{n}.{d} vf{ft}"
            if n in ("esadd", "ersadd", "eleng", "erleng", "esum"):
                return f"{n} p, vf{fs}"
            if n in ("esqrt", "ersqrt", "ercpr", "esin", "eatan", "eexp"):
                return f"{n} p, vf{fs}{fsf}"
            return n
        return f"lower40_{op:#x}"
    if top == 0x00:
        return f"lq.{d} vf{ft}, {imm11(w):#x}(vi{fs})"
    if top == 0x01:
        return f"sq.{d} vf{fs}, {imm11(w):#x}(vi{ft})"
    if top == 0x04:
        return f"ilw.{d} vi{ft}, {imm11(w):#x}(vi{fs})"
    if top == 0x05:
        return f"isw.{d} vi{ft}, {imm11(w):#x}(vi{fs})"
    if top in (0x08, 0x09):
        v = ((w >> 21) & 15) << 11 | (w & 0x7FF)
        return f"{'iaddiu' if top == 8 else 'isubiu'} vi{ft}, vi{fs}, {v:#x}"
    if top == 0x11:
        return f"fcset {w & 0xFFFFFF:#x}"
    if top in (0x10, 0x12, 0x13):
        return f"{ {0x10: 'fceq', 0x12: 'fcand', 0x13: 'fcor'}[top]} vi1, {w & 0xFFFFFF:#x}"
    if top in (0x14, 0x15, 0x16, 0x17):
        v = ((w >> 21) & 1) << 11 | (w & 0x7FF)
        return f"{ {0x14: 'fseq', 0x15: 'fsset', 0x16: 'fsand', 0x17: 'fsor'}[top]} vi{ft}, {v:#x}"
    if top in (0x18, 0x1A, 0x1B):
        return f"{ {0x18: 'fmeq', 0x1A: 'fmand', 0x1B: 'fmor'}[top]} vi{ft}, vi{fs}"
    if top == 0x1C:
        return f"fcget vi{ft}"
    if top in BRANCH:
        target = pc + 8 + imm11(w) * 8
        n = BRANCH[top]
        if n == "b":
            return f"b {target:#06x}"
        if n == "bal":
            return f"bal vi{ft}, {target:#06x}"
        if n in ("ibeq", "ibne"):
            return f"{n} vi{ft}, vi{fs}, {target:#06x}"
        return f"{n} vi{fs}, {target:#06x}"
    if top in (0x24, 0x25):
        return f"{'jr' if top == 0x24 else 'jalr'} vi{fs}" + (f", vi{ft}" if top == 0x25 else "")
    return f"lower_{top:#x}"


def disassemble(code, start, end):
    for pc in range(start, end, 8):
        lo, up = struct.unpack_from("<II", code, pc)
        if up >> 31:  # I bit: the lower word is a float for the I register
            low = f"loi {struct.unpack('<f', struct.pack('<I', lo))[0]:g}"
        else:
            low = lower(lo, pc)
        print(f"{pc:#06x}  {upper(up):40s} {low}")


def main():
    sys.path.insert(0, "tools/render")
    import capture_dump
    args = sys.argv[1:]
    want_hash = None
    if "--hash" in args:
        i = args.index("--hash")
        want_hash = int(args[i + 1], 16)
        del args[i:i + 2]
    cap = capture_dump.load(args[0])
    entry = int(args[1], 16)
    end = int(args[2], 16) if len(args) > 2 else entry + 0x400
    for k in cap["kicks"]:
        if (want_hash is not None and k.get("codeHash") == want_hash) or (want_hash is None and k["entryPc"] == entry):
            disassemble(k["code"], entry, end)
            return
    raise SystemExit("no kick with that entry or hash")


if __name__ == "__main__":
    main()
