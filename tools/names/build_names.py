#!/usr/bin/env python3
"""Build docs/data/retail_names.csv from every Phase 2 naming source.

Inputs:
  - the retail ELF;
  - the Ghidra Phase 2 exports (tools/ghidra/run_phase2.sh analyze, or the
    named/ exports after run_phase2.sh apply when they exist):
    func_bodies.csv, refs.csv, strings.csv;
  - docs/data/retail_snr2_symbols.csv and docs/data/retail_text_layout.csv;
  - refs/PS2Recomp (SCE symbol DB) and refs/ghidra-emotionengine-reloaded
    (syscall table), both cloned into the gitignored refs/ directory.

Writes the names CSV and a plain text report with coverage per component
and the conflicts between sources.

Usage:
    build_names.py [--repo DIR]
"""

import argparse
import csv
import os
import sys
from collections import Counter, defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

from elfimage import ElfImage  # noqa: E402
import facts  # noqa: E402
import ns_classes  # noqa: E402
import ns_netgame  # noqa: E402
import ns_rw  # noqa: E402
import ns_sdk  # noqa: E402
import ns_strings  # noqa: E402
import rwsdk_match  # noqa: E402
import sce_sigscan  # noqa: E402
from registry import Registry  # noqa: E402


def load_layout(path):
    rows = []
    with open(path) as f:
        for row in csv.DictReader(f):
            rows.append((int(row["start"], 16), int(row["end"], 16), row["component"]))
    rows.sort()
    return rows


def component_of(layout, a):
    for s, e, c in layout:
        if s <= a < e:
            return c
    return ""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", default=os.path.normpath(os.path.join(HERE, "..", "..")))
    args = ap.parse_args()
    repo = args.repo
    gh = os.path.join(repo, "build", "ghidra", "phase2", "SLUS_208.45")
    if os.path.exists(os.path.join(gh, "named", "func_bodies.csv")):
        # after run_phase2.sh apply: same program plus the functions
        # ApplyNames.java created, so the coverage counts include them
        gh = os.path.join(gh, "named")
    data = os.path.join(repo, "docs", "data")
    build = os.path.join(repo, "build", "names")
    os.makedirs(build, exist_ok=True)

    elf = ElfImage(os.path.join(repo, "game", "retail", "SLUS_208.45"))
    funcs = facts.load_functions(os.path.join(gh, "func_bodies.csv"))
    facts.analyze(elf, funcs, os.path.join(gh, "refs.csv"))
    addr_idx = facts.addr_index(funcs)
    strings = ns_strings.load_strings(os.path.join(gh, "strings.csv"))
    layout = load_layout(os.path.join(data, "retail_text_layout.csv"))

    sce_csv = os.path.join(build, "sce_matches.csv")
    if not os.path.exists(sce_csv):
        header = os.path.join(repo, "refs", "PS2Recomp", "ps2xAnalyzer", "include", "ps2recomp",
                              "sce_symbol_database_data.h")
        symbols, tree = sce_sigscan.load_db(header)
        results = sce_sigscan.scan(elf, symbols, tree)
        sce_sigscan.write_results(results, sce_csv)

    reg = Registry()
    counts = {}
    counts["snr2"] = ns_sdk.add_snr2(reg, os.path.join(data, "retail_snr2_symbols.csv"))
    entry = int.from_bytes(elf.data[0x18:0x1c], "little")
    reg.add(entry, "_start", "function", "elf", "high", component="crt0",
            evidence="ELF entry point (e_entry); crt0 start-up")
    counts["sce-sig"] = ns_sdk.add_sce(reg, sce_csv)
    counts["syscall"] = ns_sdk.add_syscalls(
        reg, elf, funcs, os.path.join(repo, "refs", "ghidra-emotionengine-reloaded", "data",
                                      "patterns", "r5900_LE_patterns.xml"))
    counts["newlib"] = ns_sdk.add_newlib_workers(reg, funcs)
    counts["rwsdk"] = rwsdk_match.add_names(
        reg, os.path.join(data, "retail_rwsdk_matches.csv"))
    ctx = ns_rw.Context(elf, funcs, addr_idx, strings, reg, layout)
    counts.update(ns_rw.run(ctx))
    counts["string"] = ns_strings.add_self_named(reg, funcs, strings, addr_idx)
    counts.update(ns_classes.run(ctx))
    netgame = ns_netgame.run(ctx, os.path.join(data, "retail_snr2_relocs.csv"),
                             os.path.join(data, "retail_netgame_sites.csv"))

    # Component for every entry from the layout when the namer gave none
    for e in reg.entries.values():
        c = component_of(layout, e.address)
        keep = e.source in ("sce-sig", "syscall") and e.component.startswith("lib")
        if c and not keep:
            e.component = c
        elif not e.component:
            e.component = "data" if e.kind != "function" else "?"

    reg.write(os.path.join(data, "retail_names.csv"))
    rw_files = getattr(ctx, "rw_files", {})
    with open(os.path.join(build, "rw_files.csv"), "w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["address", "file"])
        for a in sorted(rw_files):
            w.writerow([f"0x{a:08x}", rw_files[a]])
    counts["rw_files"] = dict(sorted(Counter(rw_files.values()).items(), key=lambda kv: kv[0]))
    write_report(os.path.join(build, "names_report.txt"), reg, funcs, layout, counts, netgame)


def write_report(path, reg, funcs, layout, counts, netgame):
    by_comp_total = Counter()
    by_comp_named = Counter()
    by_comp_source = defaultdict(Counter)
    for entry in funcs:
        c = component_of(layout, entry) or "?"
        by_comp_total[c] += 1
        e = reg.get(entry)
        if e is not None and e.kind == "function" and e.source != "rw-module":
            by_comp_named[c] += 1
            by_comp_source[c][e.source] += 1
    srcs = Counter(e.source for e in reg.entries.values())
    with open(path, "w") as f:
        f.write("names per source (all kinds): %s\n" % dict(srcs))
        f.write("namer counts: %s\n\n" % counts)
        tot = sum(by_comp_total.values())
        named = sum(by_comp_named.values())
        f.write(f"functions named: {named} of {tot} ({100.0 * named / tot:.1f}%)\n\n")
        f.write("component,functions,named,percent,by source\n")
        order = []
        for s, e, c in layout:
            if c not in order:
                order.append(c)
        for c in order + [c for c in by_comp_total if c not in order]:
            t = by_comp_total[c]
            if not t:
                continue
            nm = by_comp_named[c]
            f.write(f"{c},{t},{nm},{100.0 * nm / t:.1f},{dict(by_comp_source[c])}\n")
        f.write("\nconflicts (address, kept/old, old source, other, other source, action):\n")
        for c in reg.conflicts:
            f.write("  0x%08x %s [%s] vs %s [%s] %s\n" % c)
        f.write("\nrejected:\n")
        for r in reg.rejected:
            f.write("  0x%08x %r [%s] %s\n" % r)
        dup = {n: a for n, a in reg.names().items() if len(a) > 1}
        f.write("\nnames used at more than one address: %d\n" % len(dup))
        for n, a in sorted(dup.items()):
            f.write("  %s: %s\n" % (n, " ".join("0x%08x" % x for x in sorted(a))))
        if netgame:
            f.write("\nnetgame.rel imports:\n")
            for line in netgame:
                f.write("  " + line + "\n")
    print(open(path).read().split("\nconflicts")[0])


if __name__ == "__main__":
    main()
