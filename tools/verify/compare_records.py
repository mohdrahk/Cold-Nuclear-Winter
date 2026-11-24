#!/usr/bin/env python3
"""Compare two V0 records (coldwinter --record), item by item (docs/NATIVE_PORT.md, lane V).

    python -I tools/verify/compare_records.py A.rec B.rec

Prints PASS when every RAM hash and event both records reach is equal, else the first
difference and how many hash checkpoints matched. Exit code 0 on PASS, 1 otherwise.
"""
import sys


BLOCK = 64 * 1024


def read(path, blocks=None):
    hashes, events, end = {}, [], None
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            parts = line.rstrip("\n").split(" ", 2)
            if parts[0] == "b" and len(parts) == 3 and blocks is not None:
                blocks[int(parts[1])] = parts[2].split(" ")
            elif parts[0] == "h" and len(parts) == 3:
                hashes[int(parts[1])] = parts[2]
            elif parts[0] == "e" and len(parts) == 3:
                events.append((int(parts[1]), parts[2]))
            elif parts[0] == "end" and len(parts) >= 2:
                end = int(parts[1])
    return hashes, events, end


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    ba, bb = {}, {}
    (ha, ea, enda), (hb, eb, endb) = read(sys.argv[1], ba), read(sys.argv[2], bb)
    both = sorted(set(ba) & set(bb))
    if both:
        # Per 64 KB block: at how many checkpoints the two runs differ.
        differs = {}
        for f in both:
            for i, (x, y) in enumerate(zip(ba[f], bb[f])):
                if x != y:
                    differs[i] = differs.get(i, 0) + 1
        print(f"block checkpoints: {len(both)}; blocks that ever differ: {len(differs)} of {len(ba[both[0]])}")
        runs = []
        for i in sorted(differs):
            if runs and runs[-1][1] == i - 1:
                runs[-1][1] = i
            else:
                runs.append([i, i])
        for lo, hi in runs:
            worst = max(differs[i] for i in range(lo, hi + 1))
            print(f"  0x{lo * BLOCK:08x}-0x{(hi + 1) * BLOCK - 1:08x}: differs at up to {worst} of {len(both)} checkpoints")
    common = sorted(set(ha) & set(hb))
    same = [f for f in common if ha[f] == hb[f]]
    first_diff = next((f for f in common if ha[f] != hb[f]), None)
    print(f"A: {len(ha)} hashes, {len(ea)} events, end {enda}")
    print(f"B: {len(hb)} hashes, {len(eb)} events, end {endb}")
    print(f"hash checkpoints in both: {len(common)}, equal: {len(same)}")
    if first_diff is not None:
        print(f"first different hash at frame {first_diff}")
        last_equal = max((f for f in same if f < first_diff), default=None)
        print(f"last equal hash before it: frame {last_equal}")
    n = min(len(ea), len(eb))
    event_diff = next((i for i in range(n) if ea[i] != eb[i]), None)
    for i in range(n):
        if ea[i][1] != eb[i][1]:
            print(f"event {i} differs: A {ea[i]}  B {eb[i]}")
            break
    else:
        if event_diff is not None:
            print(f"events in the same order; first frame difference: A {ea[event_diff]}  B {eb[event_diff]}")
    for (fa, ta), (fb, tb) in zip(ea, eb):
        print(f"  event {ta!r}: A frame {fa}, B frame {fb}" + ("" if fa == fb else "  <- differs"))
    ok = first_diff is None and event_diff is None and len(common) > 0
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
