#!/usr/bin/env python3
"""Write docs/data/retail_functions.csv, the Phase 2 function map.

One row per EE function in .text, from the Ghidra Phase 2 project after
ApplyNames.java (build/ghidra/phase2/SLUS_208.45/named/func_bodies.csv, or
the analyze export when apply has not run).

Columns:
  name       C identifier for code generation: the Phase 2 name with every
             character outside [A-Za-z0-9_] turned into "_", made unique with
             an address suffix when two functions share it; FUN_<address>
             when the function has no name
  start      entry address
  end        first address after the body (Ghidra bodies are contiguous here)
  size       end - start
  component  from docs/data/retail_text_layout.csv
  source     source of the name in docs/data/retail_names.csv (empty when
             unnamed)
  module     RenderWare source file (rwsdk/ path) when tools/names/ns_rw.py
             could place the function, from build/names/rw_files.csv

The first four columns are the layout PS2Recomp reads as its Ghidra function
map (general.ghidra_output, "Name,Start,End,Size"); it ignores the rest.
Functions inside docs/data/retail_exclusions.csv ranges are left out.

Usage:
    export_function_map.py [--repo DIR]
"""

import argparse
import csv
import os
import re
from collections import Counter


def load_ranges(path, kind):
    out = []
    with open(path) as f:
        for row in csv.DictReader(f):
            out.append((int(row["start"], 16), int(row["end"], 16), row[kind]))
    return sorted(out)


def lookup(ranges, a):
    for s, e, v in ranges:
        if s <= a < e:
            return v
    return ""


def ident(name):
    s = name.replace("::~", "::dtor_").replace("::", "__")
    s = re.sub(r"[^A-Za-z0-9_]", "_", s)
    if not s or s[0].isdigit():
        s = "_" + s
    return s


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", default=os.path.normpath(os.path.join(here, "..", "..")))
    args = ap.parse_args()
    repo = args.repo
    gh = os.path.join(repo, "build", "ghidra", "phase2", "SLUS_208.45")
    bodies = os.path.join(gh, "named", "func_bodies.csv")
    if not os.path.exists(bodies):
        bodies = os.path.join(gh, "func_bodies.csv")
    data = os.path.join(repo, "docs", "data")
    layout = load_ranges(os.path.join(data, "retail_text_layout.csv"), "component")
    excl = load_ranges(os.path.join(data, "retail_exclusions.csv"), "name")
    names = {}
    with open(os.path.join(data, "retail_names.csv")) as f:
        for row in csv.DictReader(f):
            if row["kind"] == "function":
                names[int(row["address"], 16)] = (row["name"], row["source"])

    rw_files = {}
    rw_path = os.path.join(repo, "build", "names", "rw_files.csv")
    if os.path.exists(rw_path):
        with open(rw_path) as f:
            for row in csv.DictReader(f):
                rw_files[int(row["address"], 16)] = row["file"]

    rows = []
    with open(bodies) as f:
        for row in csv.DictReader(f):
            start = int(row["entry"], 16)
            end = int(row["max"], 16) + 1
            if not (0x00100000 <= start < 0x005820d0) or lookup(excl, start):
                continue
            name, source = names.get(start, (None, ""))
            rows.append([start, end, name, source])
    rows.sort()
    base = Counter(ident(n) for _, _, n, _ in rows if n)
    out = []
    for start, end, name, source in rows:
        if name:
            nm = ident(name)
            if base[nm] > 1:
                nm = f"{nm}_{start:08x}"
        else:
            nm = f"FUN_{start:08x}"
        out.append([nm, f"0x{start:08x}", f"0x{end:08x}", end - start,
                    lookup(layout, start), source, rw_files.get(start, "")])
    path = os.path.join(data, "retail_functions.csv")
    with open(path, "w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["name", "start", "end", "size", "component", "source", "module"])
        w.writerows(out)
    named = sum(1 for r in out if r[5])
    print(f"{path}: {len(out)} functions, {named} named, from {bodies}")


if __name__ == "__main__":
    main()
