#!/usr/bin/env python3
"""Build the PS2Recomp function map and the generated parts of the config.

Input is the Phase 2 function map (`docs/data/retail_functions.csv`), which
is exact for every function Ghidra created, plus the ELF. Ghidra left code
outside any function, and PS2Recomp only recompiles what the map lists, so a
call or jump into that code would find nothing at run time. This tool closes
those gaps without Ghidra:

1. Switch case blocks. A jump table whose case targets lie past the end of
   the function that owns the `jr` gets the function extended over them.
   A `jr` that is itself outside any function is a whole switch function
   Ghidra missed; it becomes a function from the first code word of its gap.
2. Code reached from data. Every word in a data section that holds the
   address of code in a gap (vtable slots of empty virtual methods, callback
   tables, exception landing pads) starts a function there. So do the branch
   targets and code-built constants (lui/addiu) that point into a gap.
3. The rest of each gap that is not zero padding becomes `FUN_` functions
   too. It is unreferenced, probably dead, and costs little to compile.

New functions end at the next function start, entry or gap end, with
trailing zero words trimmed. Nothing moves the start or shrinks the range of
a Phase 2 function, and nothing enters the excluded ranges.

Outputs:
- `config/coldwinter_functions.csv`: the map PS2Recomp reads
  (`general.ghidra_output`). The first four columns are PS2Recomp's layout;
  `fix` says what this tool changed.
- The `[jump_tables]` and `entry_points` sections of `config/coldwinter.toml`,
  rewritten between their marker comments. Every jump table found is listed,
  so PS2Recomp does not have to size tables itself (it needs a bounds check
  it can find, and several tables have none).
- `build/recomp/recomp_map_report.txt`.
"""

import argparse
import bisect
import csv
import os
import re
import struct
import sys
from collections import Counter

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(HERE, "..", "names"))
sys.path.insert(0, HERE)

import mips  # noqa: E402
import make_module_map  # noqa: E402
from elfimage import ElfImage  # noqa: E402
from jump_tables import analyze_jr, fields, is_jr, RA  # noqa: E402

GP = 0x00719FF0
MAX_TABLE = 1024


def hx(v):
    return "0x%08x" % v


def load_csv(path):
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


class Map:
    def __init__(self, rows):
        self.rows = rows
        self.rows.sort(key=lambda r: r["_start"])
        self.starts = [r["_start"] for r in self.rows]

    def owner(self, addr):
        i = bisect.bisect_right(self.starts, addr) - 1
        if i >= 0 and self.rows[i]["_start"] <= addr < self.rows[i]["_end"]:
            return self.rows[i]
        return None


def compute_gaps(text, rows):
    gaps = []
    prev = text.addr
    for r in rows:
        if r["_start"] > prev:
            gaps.append([prev, r["_start"]])
        prev = max(prev, r["_end"])
    if prev < text.end:
        gaps.append([prev, text.end])
    return gaps


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--elf", default=os.path.join(ROOT, "game/retail/SLUS_208.45"))
    ap.add_argument("--functions", default=os.path.join(ROOT, "docs/data/retail_functions.csv"))
    ap.add_argument("--exclusions", default=os.path.join(ROOT, "docs/data/retail_exclusions.csv"))
    ap.add_argument("--layout", default=os.path.join(ROOT, "docs/data/retail_text_layout.csv"))
    ap.add_argument("--map-out", default=os.path.join(ROOT, "config/coldwinter_functions.csv"))
    ap.add_argument("--config", default=os.path.join(ROOT, "config/coldwinter.toml"))
    ap.add_argument("--report", default=os.path.join(ROOT, "build/recomp/recomp_map_report.txt"))
    ap.add_argument("--linked", default=os.path.join(ROOT, "build/netgame/SLUS_208.45.linked"),
                    help="combined image; when present its netgame.rel module is mapped too")
    ap.add_argument("--module-base", default=make_module_map.MODULE_BASE, type=lambda x: int(x, 0))
    args = ap.parse_args()

    elf = ElfImage(args.elf)
    text = elf.by_name[".text"]
    report = []

    rows = load_csv(args.functions)
    fieldnames = list(rows[0].keys())
    for r in rows:
        r["_start"] = int(r["start"], 16)
        r["_end"] = int(r["end"], 16)
        r["fix"] = ""
    exclusions = [(int(x["start"], 16), int(x["end"], 16), x["name"]) for x in load_csv(args.exclusions)]
    layout = [(int(x["start"], 16), int(x["end"], 16), x["component"]) for x in load_csv(args.layout)]

    def component_at(a):
        for s, e, c in layout:
            if s <= a < e:
                return c
        return ""

    for r in rows:
        for s, e, n in exclusions:
            if r["_start"] < e and s < r["_end"]:
                raise SystemExit("map entry %s overlaps exclusion %s" % (r["name"], n))
    fmap = Map(rows)
    starts = set(fmap.starts)

    # Jump tables: every jr on a register other than ra.
    tables = []
    for a in range(text.addr, text.end, 4):
        w = elf.u32(a)
        if not is_jr(w) or (w >> 21) & 31 == RA:
            continue
        res = analyze_jr(elf, text, a)
        tables.append({"jr": a, "res": res})
    table_words = set()
    for t in tables:
        if t["res"]:
            table, count, _ = t["res"]
            table_words.update(table + 4 * i for i in range(count))

    # Gaps and the entries that point into them.
    gaps = compute_gaps(text, fmap.rows)
    gap_starts = [g[0] for g in gaps]

    def gap_of(a):
        i = bisect.bisect_right(gap_starts, a) - 1
        if i >= 0 and gaps[i][0] <= a < gaps[i][1]:
            return i
        return None

    entries = {}  # address -> reason
    for sec in elf.loaded:
        if sec.name in (".text", ".vutext") or not sec.has_bits or sec.flags & 0x4 and sec.name == ".text":
            continue
        d = elf.data[sec.offset:sec.offset + sec.size]
        for o in range(0, len(d) - 3, 4):
            v = struct.unpack_from("<I", d, o)[0]
            if v & 3 or not (text.addr <= v < text.end):
                continue
            if sec.addr + o in table_words or gap_of(v) is None:
                continue
            entries.setdefault(v, "data " + sec.name)
    for r in fmap.rows:
        ins = mips.decode_range(elf, r["_start"], r["_end"])
        for x in ins:
            if (x.is_call or x.is_jump or x.is_branch) and x.target is not None \
                    and not (r["_start"] <= x.target < r["_end"]) and gap_of(x.target) is not None:
                entries.setdefault(x.target, "%s from %s" % (x.op, r["name"]))
        for x, regs, hi in mips.track(ins, gp=GP, keep_hi=True):
            if x.op in ("addiu", "ori") and x.rs in hi and x.rs != mips.GP:
                v = (hi[x.rs] + (mips.s16(x.imm) if x.op == "addiu" else x.imm)) & 0xffffffff
                if not v & 3 and text.addr <= v < text.end and gap_of(v) is not None:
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
    covered = []  # ranges taken from gaps by extensions and switch functions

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
        if any(x is None or not (text.addr <= x < text.end) for x in targets):
            t["res"] = None
            unsized.append(t)
            continue
        owner = fmap.owner(t["jr"])
        outside = sorted({x for x in targets if not owner or not (owner["_start"] <= x < owner["_end"])})
        t["targets"] = targets
        if not outside:
            continue
        gi = gap_of(outside[0])
        if gi is None or any(gap_of(x) != gi for x in outside):
            report.append("UNHANDLED table at %s (jr %s): targets in several places" % (hx(table), hx(t["jr"])))
            continue
        g = gaps[gi]
        tset = set(targets)
        end = trim_end(g[0], next_boundary(max(outside), g[1], tset))
        if owner and owner["_end"] == g[0]:
            report.append("extend %s %s..%s -> %s: %d case targets of the table at %s" % (
                owner["name"], hx(owner["_start"]), hx(owner["_end"]), hx(end), len(outside), hx(table)))
            owner["_end"] = end
            owner["fix"] = "extended over switch case blocks (table %s)" % hx(table)
            covered.append((g[0], end))
        elif owner is None and g[0] <= t["jr"] < g[1]:
            start = first_code(g[0], t["jr"])
            prior = [e for e in entries if g[0] <= e <= t["jr"] and e not in tset]
            if prior:
                start = max(prior)
            row = {"name": "FUN_%08x" % start, "_start": start, "_end": end,
                   "fix": "switch function outside the Phase 2 map (table %s)" % hx(table)}
            new_rows.append(row)
            covered.append((start, end))
            report.append("new switch function %s..%s (jr %s, table %s)" % (hx(start), hx(end), hx(t["jr"]), hx(table)))
        else:
            report.append("UNHANDLED table at %s (jr %s): owner does not end where its cases start" % (
                hx(table), hx(t["jr"])))

    # 2 and 3. The rest of each gap.
    def is_covered(a):
        return any(s <= a < e for s, e in covered)

    for g in gaps:
        lo, hi = g
        points = sorted(e for e in entries if lo <= e < hi and not is_covered(e))
        # leading unreferenced code, then one function per entry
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

    for r in new_rows:
        r.update({"start": hx(r["_start"]), "end": hx(r["_end"]),
                  "component": component_at(r["_start"]), "source": "recomp", "module": ""})
    all_rows = sorted(fmap.rows + new_rows, key=lambda r: r["_start"])
    for a, b in zip(all_rows, all_rows[1:]):
        if a["_end"] > b["_start"]:
            raise SystemExit("overlap after fixes: %s %s" % (a["name"], b["name"]))
    for r in all_rows:
        r["start"], r["end"] = hx(r["_start"]), hx(r["_end"])
        r["size"] = str(r["_end"] - r["_start"])
    fmap = Map(all_rows)

    # Size the tables that have no bounds check now that owners are final.
    known_tables = sorted(t["res"][0] for t in tables if t["res"])
    for t in unsized:
        owner = fmap.owner(t["jr"])
        table = table_address_without_bound(elf, text, t["jr"])
        if owner is None or table is None:
            report.append("dynamic jr %s in %s: not a jump table (stays a runtime dispatch)" % (
                hx(t["jr"]), owner["name"] if owner else "?"))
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
            report.append("dynamic jr %s in %s: table at %s did not size" % (hx(t["jr"]), owner["name"], hx(table)))
            continue
        t["res"] = (table, len(targets), None)
        t["targets"] = targets
        known_tables = sorted(known_tables + [table])
        report.append("table without a bounds check at %s (jr %s in %s): %d entries, sized by the owner's range" % (
            hx(table), hx(t["jr"]), owner["name"], len(targets)))

    # Every table must now point inside the function that owns its jr.
    jt = []
    for t in tables:
        if not t["res"]:
            continue
        owner = fmap.owner(t["jr"])
        targets = t["targets"]
        bad = [x for x in targets if not owner or not (owner["_start"] <= x < owner["_end"])]
        if bad:
            report.append("UNHANDLED table at %s: %d targets outside %s" % (hx(t["res"][0]), len(bad), owner and owner["name"]))
            continue
        jt.append((t["res"][0], t["jr"], owner["name"], targets))
    jt.sort()
    main_code_bytes = sum(r["_end"] - r["_start"] for r in all_rows)

    # Module (netgame.rel): append its functions and jump tables. The module
    # rows sort after the main ELF's (they start at 0x00800000 and up).
    module_rows = module_jt = module_report = None
    module = make_module_map.build(args.linked, args.module_base) if os.path.exists(args.linked) else None
    if module is None:
        report.append("module map skipped: %s not built (run the netgame linker first)" % args.linked)
    else:
        module_rows, module_jt, module_report = module
        for r in module_rows:
            r["start"], r["end"] = hx(r["_start"]), hx(r["_end"])
            r["size"] = str(r["_end"] - r["_start"])
        all_rows = sorted(all_rows + module_rows, key=lambda r: r["_start"])
        for a, b in zip(all_rows, all_rows[1:]):
            if a["_end"] > b["_start"]:
                raise SystemExit("overlap after module merge: %s %s" % (a["name"], b["name"]))
        jt += module_jt
        jt.sort()
        report += module_report
        fmap = Map(all_rows)

    # Exception landing pads: the unwinder jumps to them, so they need entries.
    exc = elf.by_name.get(".gcc_except_table")
    landing = set()
    if exc:
        d = elf.data[exc.offset:exc.offset + exc.size]
        for o in range(0, len(d) - 3, 4):
            v = struct.unpack_from("<I", d, o)[0]
            if not v & 3 and text.addr <= v < text.end and v not in set(fmap.starts) and fmap.owner(v):
                landing.add(v)

    # Write the map.
    os.makedirs(os.path.dirname(args.map_out), exist_ok=True)
    out_fields = fieldnames + ["fix"]
    with open(args.map_out, "w", newline="") as f:
        wr = csv.DictWriter(f, fieldnames=out_fields, extrasaction="ignore", lineterminator="\n")
        wr.writeheader()
        wr.writerows(all_rows)

    # Rewrite the generated config sections.
    jt_lines = ["[jump_tables]"]
    for table, jr, owner, targets in jt:
        jt_lines.append("")
        jt_lines.append("[[jump_tables.table]]  # jr %s in %s" % (hx(jr), owner))
        jt_lines.append('address = "%s"' % hx(table))
        jt_lines.append("entries = [")
        cells = ['{ index = %d, target = "%s" }' % (i, hx(x)) for i, x in enumerate(targets)]
        for i in range(0, len(cells), 3):
            jt_lines.append("  " + ", ".join(cells[i:i + 3]) + ",")
        jt_lines.append("]")
    ep_lines = ["entry_points = ["]
    ep_lines += ['  "%s",' % hx(v) for v in sorted(landing)]
    ep_lines.append("]")
    replace_section(args.config, "jump_tables", "\n".join(jt_lines))
    replace_section(args.config, "entry_points", "\n".join(ep_lines))

    report += check_bindings(args.config, fmap)

    fixes = Counter(r["fix"].split(" (")[0].split(":")[0] for r in all_rows if r["fix"])
    module_count = len(module_rows) if module_rows else 0
    module_bytes = sum(r["_end"] - r["_start"] for r in module_rows) if module_rows else 0
    summary = [
        "functions: %d (Phase 2 map %d, main new %d, module %d)" % (len(all_rows), len(rows), len(new_rows), module_count),
        "changes: %s" % dict(fixes),
        "code bytes in functions: %d of %d in .text" % (main_code_bytes, text.size),
        "module code bytes in functions: %d" % module_bytes,
        "jump tables: %d (%d entries); exception landing pads: %d" % (len(jt), sum(len(t[3]) for t in jt), len(landing)),
    ]
    os.makedirs(os.path.dirname(args.report), exist_ok=True)
    with open(args.report, "w") as f:
        f.write("\n".join(summary + [""] + report) + "\n")
    print("\n".join(summary))
    print("details: %s" % os.path.relpath(args.report, ROOT))


def table_address_without_bound(elf, text, jr_addr, window=40):
    """Table address for lui/addiu/addu/lw/jr when there is no bounds check."""
    w = elf.u32(jr_addr)
    jreg = (w >> 21) & 31
    lo = max(text.addr, jr_addr - window * 4)
    from jump_tables import writes, resolve_constant
    a = jr_addr - 4
    while a >= lo:
        x = elf.u32(a)
        if writes(x) == jreg:
            op, rs, rt, rd, sa, fn, imm = fields(x)
            if op not in (0x23, 0x27):
                return None
            ptr, off = rs, (imm - 0x10000 if imm & 0x8000 else imm)
            b = a - 4
            while b >= lo:
                y = elf.u32(b)
                if writes(y) == ptr:
                    op2, rs2, rt2, rd2, _, fn2, _ = fields(y)
                    if op2 != 0 or fn2 not in (0x21, 0x2d):
                        return None
                    for base_reg in (rs2, rt2):
                        base = resolve_constant(elf, lo, b, base_reg)
                        if base is not None:
                            return (base + off) & 0xffffffff
                    return None
                b -= 4
            return None
        a -= 4
    return None


def check_bindings(path, fmap):
    """Every handler binding in the config must name a function start."""
    with open(path) as f:
        s = f.read()
    out = []
    starts = set(fmap.starts)
    n = 0
    for key in ("stubs", "extern_stubs"):
        m = re.search(r"^%s = \[(.*?)^\]" % key, s, re.S | re.M)
        for name, addr in re.findall(r'"(\w+)@(0x[0-9a-fA-F]+)"', m.group(1) if m else ""):
            a = int(addr, 16)
            n += 1
            if key == "extern_stubs" and a == 0:
                continue
            if a not in starts:
                raise SystemExit("%s: %s@%s is not a function start in the map" % (key, name, addr))
    out.append("handler bindings checked: %d" % n)
    return out


def replace_section(path, key, body):
    begin = "# BEGIN GENERATED %s (tools/recomp/make_recomp_map.py)" % key
    end = "# END GENERATED %s" % key
    with open(path) as f:
        s = f.read()
    pat = re.compile(re.escape(begin) + r"\n.*?" + re.escape(end), re.S)
    if not pat.search(s):
        raise SystemExit("%s: markers for %s not found" % (path, key))
    s = pat.sub(lambda m: begin + "\n" + body + "\n" + end, s)
    with open(path, "w") as f:
        f.write(s)


if __name__ == "__main__":
    main()
