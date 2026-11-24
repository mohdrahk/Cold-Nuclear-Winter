"""Game and RenderWare Studio classes: factory registrations, constructors,
vtables and virtual methods.

How the names are found:

1. RWS class factory. Every behaviour class has a static initializer
   (GCC 2.x __static_initialization_and_destruction_0, which tests
   priority 0xffff) that calls the registrar at 0x00102320 with
   (&registrar, "ClassName", MakeNew, sizeof, 1). That gives the class name,
   its MakeNew function and its size. MakeNew asks
   RWS::CLinearMemoryManager::RequestMemory for memory, falls back to the
   engine allocator, and calls one function with the memory and the
   attribute packet: the constructor.
2. Constructors store vtable addresses into the object. Cold Winter is
   built with GCC 2.9x, no RTTI and no vtable thunks, so a vtable is an
   array of 8-byte entries {delta, function}, entry 0 is {0, 0}, entry 1 is
   the destructor. The last vtable a constructor stores at the lowest
   offset is the class's primary vtable; one stored at another offset is
   the vtable of a secondary base (RWS::CAttributeHandler at +60 in most
   behaviours).
3. Inheritance from vtable contents: the parent of a vtable is the shorter
   (or equal) vtable that shares the most entries at the same index. A slot
   whose function differs from the parent's is an override, and it takes
   the method name known for that slot anywhere up the chain (from SNR2
   names, or from another override). Slot 1 is always the destructor.
4. Classes without a name (no SNR2 or factory evidence) get a synthetic
   class name vt_<address>, so an override still records which method it
   overrides. Those names are marked confidence "low".
"""

import os
import re
import struct
import sys
from collections import Counter, defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mips  # noqa: E402

REGISTRAR = 0x00102320       # (&registrar, name, MakeNew, size, flag), calls 0x001021d0
REQUEST_MEMORY = 0x00102598  # RWS::CLinearMemoryManager::RequestMemory (SNR2)
DATA_LO, DATA_HI = 0x0058bc80, 0x0071c358

IDENT = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*(::[A-Za-z_][A-Za-z0-9_]*)*$")


def is_delta(v):
    return v is not None and (v >> 16) in (0, 0xffff)


class VTables:
    def __init__(self, elf, funcs, known_starts, is_code):
        self.elf = elf
        self.funcs = funcs
        self.starts = set(known_starts)
        self.slots = {}
        self.is_code = is_code

    def shape_ok(self, v):
        e = self.elf
        if e.u32(v) != 0 or e.u32(v + 4) != 0 or not is_delta(e.u32(v + 8)):
            return False
        return self.is_code(e.u32(v + 12))

    def read(self, v):
        """List of function addresses for slots 1..n (slot 0 is the RTTI slot)."""
        if v in self.slots:
            return self.slots[v]
        out = []
        k = 1
        while True:
            a = v + 8 * k
            if a in self.starts and k > 1:
                break
            d, p = self.elf.u32(a), self.elf.u32(a + 4)
            if d is None or p is None or not is_delta(d):
                break
            if p == 0 and d == 0:
                break
            if p != 0 and not self.is_code(p):
                break
            out.append(p)
            k += 1
        self.slots[v] = out
        return out


def decode_body(elf, entry, funcs, end=None, limit=0x2000):
    """Instructions of a function. Without a Ghidra body, decode until jr ra."""
    if end is not None:
        return mips.decode_range(elf, entry, end)
    insns = []
    a = entry
    while a < entry + limit:
        w = elf.u32(a)
        if w is None:
            break
        ins = mips.Insn(a, w)
        insns.append(ins)
        if ins.op == "jr" and ins.rs == mips.RA:
            insns.append(mips.Insn(a + 4, elf.u32(a + 4)))
            break
        a += 4
        if a in funcs:
            break
    return insns


def this_events(elf, entry, funcs):
    """Ordered events relative to the incoming this pointer (a0):
    ("store", offset, value) for sw of a constant through this, and
    ("call", target) for a jal whose a0 is still this. Also returns all
    jal targets. `this` follows register moves and is dropped when the
    register is written with anything else."""
    fn = funcs.get(entry)
    insns = decode_body(elf, entry, funcs, fn.end if fn else None)
    this = {mips.A0}
    events, calls = [], []
    for ins, regs in mips.track(insns, gp=0x00719ff0):
        if ins.op == "sw" and ins.rs in this and ins.rt in regs and ins.rt != 0:
            events.append(("store", mips.s16(ins.imm), regs[ins.rt]))
        if ins.op in ("jal", "jalr"):
            if ins.op == "jal":
                calls.append(ins.target)
                if mips.A0 in this:
                    events.append(("call", ins.target))
            # a0..a3, v0, v1, t* are clobbered by the call
            this -= {2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 24, 25}
            continue
        if ins.op in ("move", "move_rt"):
            src = ins.rs if ins.op == "move" else ins.rt
            if src in this:
                this.add(ins.dest)
                continue
        if ins.dest is not None:
            this.discard(ins.dest)
    return events, calls


def run(ctx):
    elf, funcs, reg = ctx.elf, ctx.funcs, ctx.reg
    text = elf.by_name[".text"]
    counts = Counter()

    def is_code(a):
        return a is not None and text.addr <= a < text.end and a % 4 == 0

    # 1. Factory registrations
    regs = []
    for f in funcs.values():
        for site, target, args in f.calls:
            if target != REGISTRAR or 5 not in args or 6 not in args:
                continue
            cls = elf.cstring(args[5])
            if not cls or not IDENT.match(cls):
                continue
            regs.append((f.entry, site, cls, args[6], args.get(7), args[5]))
    by_init = defaultdict(list)
    makes = {}
    for init, site, cls, make, size, name_addr in regs:
        by_init[init].append(cls)
        size_txt = f", sizeof {size:#x}" if size else ""
        if reg.add(make, f"{cls}::MakeNew", "function", "rws-factory", "medium",
                   evidence=f"registered as \"{cls}\" at {site:#010x}{size_txt}"):
            counts["MakeNew"] += 1
        makes[make] = cls
    for init, classes in by_init.items():
        shown = ", ".join(classes[:3]) + (f" and {len(classes) - 3} more" if len(classes) > 3 else "")
        if reg.add(init, "__static_initialization_and_destruction_0", "function", "rws-factory",
                   "medium", evidence=f"static initializer (priority 0xffff), registers {shown}"):
            counts["static_init"] += 1
    reg.add(REGISTRAR, "RWS_RegisterClass_ctor", "function", "rws-factory", "low",
            evidence=f"descriptive name: called {len(regs)} times with (&registrar, class name, "
                     "MakeNew, sizeof, 1); real RWS name unknown")
    class_strings = {name_addr: cls for _, _, cls, _, _, name_addr in regs}
    for sec in (".sdata", ".data"):
        sct = elf.by_name[sec]
        raw = elf.data[sct.offset:sct.offset + sct.size]
        for i in range(0, len(raw) - 3, 4):
            v = struct.unpack_from("<I", raw, i)[0]
            cls = class_strings.get(v)
            if cls and reg.get(sct.addr + i) is None:
                if reg.add(sct.addr + i, f"{cls}::p{cls}ClassID", "data", "rws-factory", "medium",
                           mangled=f"_{len(cls)}{cls}$p{cls}ClassID",
                           evidence=f"pointer to the class ID string \"{cls}\""):
                    counts["pClassID"] += 1

    # 2. Constructors from MakeNew
    ctor_of = {}   # constructor address -> class
    imported_ctor = []
    ctor_users = defaultdict(list)
    for make, cls in makes.items():
        _, calls = this_events(elf, make, funcs)
        targets = {t for t in calls if t != REQUEST_MEMORY}
        if len(targets) != 1:
            continue
        ctor = targets.pop()
        if not is_code(ctor):
            imported_ctor.append(cls)   # jal 0: constructor lives in netgame.rel
            continue
        ctor_users[ctor].append(cls)
    for ctor, classes in ctor_users.items():
        if len(classes) > 1:
            # One constructor behind several registered classes (the Prop_*
            # grenade and weapon factories): it belongs to a shared base or
            # template, not to any one of them.
            counts["shared_ctor"] += 1
            continue
        cls = classes[0]
        ctor_of[ctor] = cls
        if reg.add(ctor, f"{cls}::{cls.split('::')[-1]}", "function", "rws-factory", "medium",
                   evidence=f"called by {cls}::MakeNew with the new memory"):
            counts["ctor"] += 1
    ctx.imported_ctor_classes = imported_ctor
    for e in list(reg.entries.values()):
        if e.kind != "function" or "::" not in e.name:
            continue
        cls, member = e.name.rsplit("::", 1)
        if member == cls.split("::")[-1]:
            ctor_of.setdefault(e.address, cls)

    # 3. vtables: every constant a function stores through this that has the
    #    vtable shape
    vt = VTables(elf, funcs, [], is_code)
    events = {}
    candidates = set()
    for f in funcs.values():
        ev, _ = this_events(elf, f.entry, funcs)
        if any(k == "store" and DATA_LO <= v < DATA_HI for k, *rest in ev for v in rest[1:2]):
            events[f.entry] = ev
            for k, *rest in ev:
                if k == "store" and DATA_LO <= rest[1] < DATA_HI and vt.shape_ok(rest[1]):
                    candidates.add(rest[1])
    for make in makes:
        if make not in funcs and make not in events:
            ev, _ = this_events(elf, make, funcs)
            events[make] = ev
            for k, *rest in ev:
                if k == "store" and DATA_LO <= rest[1] < DATA_HI and vt.shape_ok(rest[1]):
                    candidates.add(rest[1])
    vt.starts = set(candidates)
    vtables = sorted(candidates)
    counts["vtables"] = len(vtables)
    dtor_of_vt = {v: (vt.read(v) or [None])[0] for v in vtables}
    vt_dtors = {d: v for v, d in dtor_of_vt.items() if d}

    def own_and_parent(fn):
        """For a vtable storer: {offset: (own vtable, parent vtable or None)}."""
        ev = events.get(fn, [])
        is_dtor = fn in vt_dtors
        stores = defaultdict(list)
        for idx, e in enumerate(ev):
            if e[0] == "store" and e[2] in vt.starts:
                stores[e[1]].append((idx, e[2]))
        calls = [(idx, e[1]) for idx, e in enumerate(ev) if e[0] == "call"]
        out = {}
        for off, lst in stores.items():
            own = lst[0][1] if is_dtor else lst[-1][1]
            par = None
            inline = [v for _, v in lst if v != own]
            if inline:
                par = inline[-1] if is_dtor else inline[0]
            else:
                # base constructor: first this-call before the own store (last
                # this-call after it for a destructor) that stores at off
                own_idx = lst[0][0] if is_dtor else lst[-1][0]
                order = [c for c in calls if (c[0] > own_idx if is_dtor else c[0] < own_idx)]
                if is_dtor:
                    order = list(reversed(order))
                for _, g in order:
                    sub = own_and_parent_cached(g) if g in events else {}
                    if off in sub:
                        par = sub[off][0]
                        break
            out[off] = (own, par)
        return out

    cache = {}

    def own_and_parent_cached(fn):
        if fn not in cache:
            cache[fn] = {}
            cache[fn] = own_and_parent(fn)
        return cache[fn]

    class_vt = {}
    parent_votes = defaultdict(Counter)
    for fn in events:
        res = own_and_parent_cached(fn)
        if not res:
            continue
        cls = ctor_of.get(fn)
        if cls is None:
            n = reg.name_of(fn)
            if n and "::~" in n:
                cls = n.split("::~")[0]
        lowest = min(res)
        for off, (own, par) in res.items():
            if par is not None and par != own:
                parent_votes[own][par] += 1
            if cls is not None:
                suffix = "" if off == lowest else f"${off}"
                class_vt.setdefault(own, (cls, suffix))
    # own vtables per storer with their offsets: suffix "" for the lowest
    own_offsets = defaultdict(set)
    storers = defaultdict(set)
    for fn in events:
        res = own_and_parent_cached(fn)
        if not res:
            continue
        lowest = min(res)
        for off, (own, _) in res.items():
            own_offsets[own].add("" if off == lowest else f"${off}")
            storers[own].add(fn)

    # Classes from the class ID an overriding method uses: a HandleAttributes
    # override iterates the attributes of its own class, through the static
    # p<Class>ClassID pointer.
    pclass = {}
    for e in reg.entries.values():
        if e.kind == "data" and e.name.endswith("ClassID") and "::p" in e.name:
            pclass[e.address] = e.name.split("::p")[0]
    by_class = defaultdict(set)
    for v, (c, _) in class_vt.items():
        by_class[c].add(v)
    for v in sorted(own_offsets):
        if v in class_vt:
            continue
        slots = vt.read(v)
        found = set()
        for i in range(1, len(slots)):
            fn = slots[i]
            f = funcs.get(fn)
            if f is None:
                continue
            uses = {pclass[a] for _, a in f.addrs if a in pclass}
            if len(uses) == 1:
                found |= uses
        if len(found) == 1:
            c = found.pop()
            suffixes = own_offsets[v]
            suffix = "" if "" in suffixes or not suffixes else sorted(suffixes)[0]
            if any(class_vt.get(u, (None, None))[1] == suffix for u in by_class[c]):
                continue  # that class already has this vtable
            class_vt[v] = (c, suffix)
            by_class[c].add(v)
            counts["vtable_from_classid"] += 1
            if not suffix:
                for fn in storers[v]:
                    if fn != (slots[0] if slots else None) and reg.get(fn) is None:
                        if reg.add(fn, f"{c}::{c.split('::')[-1]}", "function", "ctor", "medium",
                                   evidence=f"stores {c}::vtable {v:#010x} through this"):
                            counts["ctor_from_vtable"] += 1

    parent = {}
    for v, votes in parent_votes.items():
        p, _ = votes.most_common(1)[0]
        parent[v] = p
    # break cycles defensively
    for v in list(parent):
        seen = {v}
        p = parent.get(v)
        while p is not None:
            if p in seen:
                parent.pop(v, None)
                break
            seen.add(p)
            p = parent.get(p)
    counts["vtables_with_parent"] = len(parent)

    # vtable labels and destructors
    for v in vtables:
        if v not in class_vt:
            continue
        cls, suffix = class_vt[v]
        mangled_cls = "".join(f"{len(p)}{p}" for p in cls.split("::"))
        if "::" in cls:
            mangled_cls = f"Q{len(cls.split('::'))}" + mangled_cls
        if reg.add(v, f"{cls}::vtable{suffix}", "vtable", "ctor", "medium",
                   mangled=f"_vt${mangled_cls}" if not suffix else "",
                   evidence=f"stored through this by the constructor or destructor of {cls}"
                            + (f", at offset {suffix[1:]}" if suffix else "")):
            counts["named_vtables"] += 1
        slots = vt.read(v)
        if not suffix and slots and is_code(slots[0]):
            if reg.add(slots[0], f"{cls}::~{cls.split('::')[-1]}", "function", "vtable", "medium",
                       evidence=f"slot 1 (destructor) of {cls}::vtable {v:#010x}"):
                counts["dtor"] += 1

    # 4. Slot names along the inheritance chain
    lengths = {v: len(vt.read(v)) for v in vtables}
    named_slot = defaultdict(dict)

    def refresh(v):
        for i, p in enumerate(vt.read(v)):
            n = reg.name_of(p)
            if n and "::" in n and i > 0:
                m = n.rsplit("::", 1)[1]
                if not m.startswith("~") and not m.startswith("vtable"):
                    named_slot[v].setdefault(i, m)

    for v in vtables:
        refresh(v)
    # a name known in a child for an inherited slot also names the parent's slot
    for v in vtables:
        p = parent.get(v)
        while p is not None:
            for i, m in named_slot[v].items():
                if i < lengths[p] and vt.read(p)[i] == vt.read(v)[i]:
                    named_slot[p].setdefault(i, m)
            v, p = p, parent.get(p)

    def slot_member(v, i, depth=0):
        while v is not None and depth < 60:
            m = named_slot[v].get(i)
            if m:
                return m
            v = parent.get(v)
            if v is not None and i >= lengths[v]:
                return None
            depth += 1
        return None

    def label(v):
        if v in class_vt:
            cls, suffix = class_vt[v]
            return cls, suffix, True
        return f"vt_{v:08x}", "", False

    for _round in range(6):
        added = 0
        for v in vtables:
            s = vt.read(v)
            p = parent.get(v)
            cls, suffix, real = label(v)
            for i in range(1, len(s)):
                fn = s[i]
                if not is_code(fn) or reg.get(fn) is not None:
                    continue
                if p is not None and i < lengths[p] and vt.read(p)[i] == fn:
                    continue
                member = slot_member(v, i)
                if member is None:
                    continue
                where = f"{cls}::vtable{suffix}" if real else "vtable"
                if reg.add(fn, f"{cls}::{member}", "function", "vtable", "medium" if real else "low",
                           evidence=f"slot {i + 1} of {where} {v:#010x}, overrides {member}"):
                    counts["virtual_methods"] += 1
                    added += 1
                    named_slot[v][i] = member
        if not added:
            break
    ctx.vtables = (vt, vtables, class_vt, parent)
    return {f"classes:{k}": v for k, v in counts.items()}
