#!/usr/bin/env python3
"""Build the recompiled game code into its own shared library.

This is what a release does on the player's PC on first start (see
docs/LAUNCHER.md), done here with the system Clang and LLD:

1. Partition. The generated files (one per function, all including the
   heavy runtime headers) are grouped into N partition files that each
   `#include` a share of them. Files are assigned largest first to the
   partition with the fewest bytes so far, which balances the work.
2. Compile every partition, plus our own sources in src/game, with Clang,
   `--jobs` at a time.
3. Link them with LLD into build/game/libcoldwinter_game.so (a DLL on
   Windows). Runtime symbols stay undefined: the runtime executable that
   loads the library provides them.

Every compile is timed (wall and CPU time, peak memory) and written to
build/game/build_times.csv, so different partition counts can be compared.

    tools/recomp/build_game.py [--parts 64] [--jobs 4] [--opt O2]
"""

import argparse
import csv
import os
import shlex
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))


def partition(files, parts):
    """Greedy balance by size: largest file first into the lightest bin."""
    bins = [[0, i, []] for i in range(parts)]
    for path, size in sorted(files, key=lambda f: -f[1]):
        b = min(bins, key=lambda x: (x[0], x[1]))
        b[0] += size
        b[2].append(path)
    return [(b[0], sorted(b[2])) for b in sorted(bins, key=lambda x: x[1]) if b[2]]


def run_timed(cmd):
    """Run cmd; return (returncode, wall s, cpu s, peak RSS MB, stderr)."""
    start = time.monotonic()
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    err = proc.stderr.read()
    _, status, usage = os.wait4(proc.pid, 0)
    proc.returncode = os.waitstatus_to_exitcode(status)
    wall = time.monotonic() - start
    cpu = usage.ru_utime + usage.ru_stime
    return proc.returncode, wall, cpu, usage.ru_maxrss / 1024.0, err.decode(errors="replace")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--generated", default=os.path.join(ROOT, "build/recomp/out"))
    ap.add_argument("--ps2recomp", default=os.path.join(ROOT, "refs/PS2Recomp"))
    ap.add_argument("--out", default=os.path.join(ROOT, "build/game"))
    ap.add_argument("--parts", type=int, default=64, help="number of partitions (0: one TU per file)")
    ap.add_argument("--jobs", type=int, default=os.cpu_count())
    ap.add_argument("--opt", default="O2", help="optimisation level, e.g. O0, O1, O2")
    ap.add_argument("--cxx", default="clang++")
    ap.add_argument("--march", default="x86-64-v2")
    ap.add_argument("--no-link", action="store_true")
    args = ap.parse_args()

    gen = os.path.abspath(args.generated)
    files = [(os.path.join(gen, f), os.path.getsize(os.path.join(gen, f)))
             for f in sorted(os.listdir(gen)) if f.endswith(".cpp")]
    if not files:
        raise SystemExit("no generated sources in %s; run tools/recomp/recompile.sh" % gen)
    own = [os.path.join(ROOT, "src/game", f) for f in sorted(os.listdir(os.path.join(ROOT, "src/game")))
           if f.endswith(".cpp")]

    out = os.path.abspath(args.out)
    parts_dir = os.path.join(out, "parts")
    obj_dir = os.path.join(out, "obj")
    for d in (parts_dir, obj_dir):
        os.makedirs(d, exist_ok=True)
        for f in os.listdir(d):
            os.remove(os.path.join(d, f))

    units = []  # (name, source, bytes)
    if args.parts > 0:
        for i, (size, members) in enumerate(partition(files, args.parts)):
            path = os.path.join(parts_dir, "part_%03d.cpp" % i)
            with open(path, "w") as f:
                f.write("// Partition %d of the generated game code (%d files). Built by tools/recomp/build_game.py.\n"
                        % (i, len(members)))
                for m in members:
                    f.write('#include "%s"\n' % m)
            units.append(("part_%03d" % i, path, size))
    else:
        units += [(os.path.splitext(os.path.basename(p))[0], p, s) for p, s in files]
    units += [("src_" + os.path.splitext(os.path.basename(p))[0], p, os.path.getsize(p)) for p in own]

    rt = args.ps2recomp
    includes = ["-I" + os.path.join(rt, "ps2xRuntime/include"),
                "-I" + os.path.join(rt, "ps2xRuntime/src/lib/Kernel"),
                "-I" + os.path.join(rt, "ps2xIOP/include"),
                "-I" + gen]
    flags = ["-std=c++20", "-" + args.opt, "-fPIC", "-march=" + args.march, "-fvisibility=default",
             "-w", "-DNDEBUG"]

    # Largest first, so the long compiles do not end up last.
    queue = sorted(units, key=lambda u: -u[2])
    results = {}
    t0 = time.monotonic()

    def compile_unit(u):
        name, src, _ = u
        obj = os.path.join(obj_dir, name + ".o")
        cmd = [args.cxx] + flags + includes + ["-c", src, "-o", obj]
        rc, wall, cpu, rss, err = run_timed(cmd)
        if rc != 0:
            sys.stderr.write("FAILED %s\n%s\n%s\n" % (name, " ".join(map(shlex.quote, cmd)), err[-4000:]))
        else:
            print("  %-12s %7.1f s  %6.0f MB" % (name, wall, rss), flush=True)
        results[name] = (rc, wall, cpu, rss, os.path.getsize(obj) if rc == 0 else 0)
        return rc

    print("compiling %d units (%d generated files, %.0f MB) with %d jobs, -%s"
          % (len(units), len(files), sum(s for _, s in files) / 1e6, args.jobs, args.opt), flush=True)
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        failed = sum(1 for rc in pool.map(compile_unit, queue) if rc)
    compile_wall = time.monotonic() - t0
    if failed:
        raise SystemExit("%d units failed to compile" % failed)

    link_wall = 0.0
    lib = os.path.join(out, "libcoldwinter_game.so")
    if not args.no_link:
        objs = [os.path.join(obj_dir, u[0] + ".o") for u in units]
        cmd = [args.cxx, "-shared", "-fuse-ld=lld", "-o", lib] + objs
        rc, link_wall, _, _, err = run_timed(cmd)
        if rc:
            raise SystemExit("link failed:\n" + err[-4000:])

    with open(os.path.join(out, "build_times.csv"), "w", newline="") as f:
        wr = csv.writer(f, lineterminator="\n")
        wr.writerow(["unit", "source_bytes", "wall_s", "cpu_s", "peak_rss_mb", "object_bytes"])
        for name, _, size in units:
            rc, wall, cpu, rss, obj = results[name]
            wr.writerow([name, size, "%.2f" % wall, "%.2f" % cpu, "%.0f" % rss, obj])

    cpu_total = sum(r[2] for r in results.values())
    print("compile: %.0f s wall, %.0f s CPU, peak %.0f MB per job; link: %.1f s"
          % (compile_wall, cpu_total, max(r[3] for r in results.values()), link_wall))
    if not args.no_link:
        print("library: %s (%.0f MB)" % (os.path.relpath(lib, ROOT), os.path.getsize(lib) / 1e6))


if __name__ == "__main__":
    main()
