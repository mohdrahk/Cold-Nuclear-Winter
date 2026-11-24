#!/usr/bin/env python3
"""N1: list the VU1 programs a set of N0 captures uses (file version 2).

For every capture, each kick is keyed by the FNV-1a hash of VU1 code memory (the
microcode image) and its entry PC. Per key the table gives the kicks, the MSCNT
share, the triangles its XGKICK packets produce, the GS primitive types and
flags, and the range of TOP and ITOP.

    python tools/render/classify_vu1.py build/n1/*/capture_*.bin [--images DIR] [--sdk DIR]

--sdk names each image after the RenderWare SDK pipeline it holds (vu1_names.py);
DIR is the SDK's lib folder, for example refs/rwsdk-3.5-ps2/rwsdk/lib/sky2/release.

--images writes each distinct code image to DIR/<hash>.bin (game microcode: keep
it under build/).
"""
import argparse
import collections
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import capture_dump  # noqa: E402
import vu1_names  # noqa: E402


def code_extent(code):
    """Bytes of the image up to its last non-zero word."""
    end = len(code)
    while end >= 4 and code[end - 4:end] == b"\0\0\0\0":
        end -= 4
    return end


def summarize(path):
    cap = capture_dump.load(path)
    if cap["version"] < 2:
        raise SystemExit(f"{path}: version {cap['version']} capture has no VU1 code; recapture it")
    draws = capture_dump.parse_packets(cap)
    per_kick = collections.defaultdict(list)
    for d in draws:
        per_kick[d["kick"]].append(d)
    rows = collections.OrderedDict()
    images = {}
    for index, kick in enumerate(cap["kicks"]):
        key = (kick["codeHash"], kick["entryPc"])
        images.setdefault(kick["codeHash"], kick["code"])
        row = rows.setdefault(key, {"kicks": 0, "mscnt": 0, "tris": 0, "prims": collections.Counter(),
                                    "flags": collections.Counter(), "tops": set(), "itops": set(),
                                    "max_tris": 0, "empty": 0})
        row["kicks"] += 1
        row["mscnt"] += kick["continued"]
        row["tops"].add(kick["top"])
        row["itops"].add(kick["itop"])
        mine = per_kick.get(index, [])
        row["tris"] += len(mine)
        row["max_tris"] = max(row["max_tris"], len(mine))
        if not mine:
            row["empty"] += 1
        for d in mine:
            prim = d["prim"]
            row["prims"][capture_dump.prim_name(prim)] += 1
            row["flags"]["".join(name for name, bit in capture_dump.PRIM_FLAGS if (prim >> bit) & 1)] += 1
    no_kick = sum(1 for d in draws if d["kick"] >= len(cap["kicks"]))
    return cap, draws, rows, images, no_kick


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("captures", nargs="+")
    ap.add_argument("--images", help="folder for the distinct code images")
    ap.add_argument("--sdk", help="RenderWare SDK lib folder, to name the images")
    args = ap.parse_args()
    blobs = vu1_names.load_blobs(args.sdk) if args.sdk else []
    names = {}

    def family(code_hash, code, pcs):
        """The SDK pipeline an image holds, judged at the PC its kicks continue at."""
        if code_hash not in names:
            if not blobs:
                names[code_hash] = "-"
            else:
                later = sorted(pc for pc in pcs if pc)
                ranked = vu1_names.identify(code, blobs, later[0] if later else None)
                if not ranked:
                    names[code_hash] = "unknown"
                else:
                    share, holds, blob = ranked[0]
                    if holds or not later:
                        names[code_hash] = f"{blob['name']} {share:.2f}"
                    else:
                        # The code its kicks continue at is in no SDK pipeline: a short
                        # program loaded over what a longer one left behind.
                        names[code_hash] = f"unknown@{later[0]:#x} (over {blob['name']} {share:.2f})"
        return names[code_hash]

    total = collections.OrderedDict()
    all_images = {}
    for path in args.captures:
        cap, draws, rows, images, no_kick = summarize(path)
        all_images.update(images)
        scene = os.path.basename(os.path.dirname(os.path.abspath(path)))
        print(f"\n{scene}: {len(cap['kicks'])} kicks, {len(draws)} triangles, {no_kick} outside any kick")
        print("  image             pc     kicks mscnt  empty   tris   max  prims / flags / top / itop")
        pcs_of = collections.defaultdict(set)
        for code_hash, pc in rows:
            pcs_of[code_hash].add(pc)
        for (code_hash, pc), row in rows.items():
            prims = ",".join(f"{k}:{v}" for k, v in row["prims"].most_common())
            flags = ",".join(f"{k or '-'}:{v}" for k, v in row["flags"].most_common(3))
            tops = sorted(row["tops"])
            itops = sorted(row["itops"])
            print(f"  {code_hash:016x}  {pc:#06x} {row['kicks']:5d} {row['mscnt']:5d} {row['empty']:6d} "
                  f"{row['tris']:6d} {row['max_tris']:5d}  {prims} / {flags} / "
                  f"top {tops[0]:#x}..{tops[-1]:#x} / itop {itops[0]:#x}..{itops[-1]:#x}"
                  f"  [{family(code_hash, images[code_hash], pcs_of[code_hash])}]")
            agg = total.setdefault((code_hash, pc), {"kicks": 0, "tris": 0, "scenes": []})
            agg["kicks"] += row["kicks"]
            agg["tris"] += row["tris"]
            agg["scenes"].append(scene)

    grand = sum(a["tris"] for a in total.values()) or 1
    print("\nall captures, by triangles:")
    print("  image             pc     kicks   tris  share  scenes")
    for (code_hash, pc), agg in sorted(total.items(), key=lambda item: -item[1]["tris"]):
        print(f"  {code_hash:016x}  {pc:#06x} {agg['kicks']:5d} {agg['tris']:6d} {100.0 * agg['tris'] / grand:5.1f}%  "
              f"{','.join(agg['scenes'])}")
    if blobs:
        by_family = collections.OrderedDict()
        for (code_hash, pc), agg in total.items():
            name = names.get(code_hash, "unknown").split(" ")[0]
            item = by_family.setdefault(name, {"kicks": 0, "tris": 0, "scenes": set(), "images": set()})
            item["kicks"] += agg["kicks"]
            item["tris"] += agg["tris"]
            item["scenes"].update(agg["scenes"])
            item["images"].add(code_hash)
        print("\nfamilies:")
        print("  family                        images kicks   tris  share  scenes")
        for name, item in sorted(by_family.items(), key=lambda kv: -kv[1]["tris"]):
            print(f"  {name:30s} {len(item['images']):5d} {item['kicks']:5d} {item['tris']:6d} "
                  f"{100.0 * item['tris'] / grand:5.1f}%  {','.join(sorted(item['scenes']))}")
    print(f"\n{len(all_images)} distinct code images:")
    for code_hash, code in all_images.items():
        print(f"  {code_hash:016x}  {code_extent(code)} bytes used  {names.get(code_hash, '')}")
        if args.images:
            os.makedirs(args.images, exist_ok=True)
            with open(os.path.join(args.images, f"{code_hash:016x}.bin"), "wb") as f:
                f.write(code)


if __name__ == "__main__":
    main()
