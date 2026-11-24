#!/usr/bin/env bash
# Link netgame.rel into the main ELF and translate the combined image to C++
# with the patched PS2Recomp.
#
#   tools/recomp/recompile.sh DISC
#
# DISC is an ISO image or an extracted disc folder; it can also come from the
# DISC environment variable. tools/netgame/link_netgame.py reads
# MODULES\NETGAME.REL from it, checks the REL against its USA retail SHA-256
# (like the ELF check below), and writes build/netgame/SLUS_208.45.linked.
# PS2Recomp then translates that image (config/coldwinter.toml, input).
#
# Inputs: game/retail/SLUS_208.45 (checked against its SHA-256), the REL on
# the disc, the committed config/coldwinter.toml and
# config/coldwinter_functions.csv. Output: build/recomp/out (gitignored;
# never commit it). Run tools/ps2recomp/setup.sh first.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
elf=game/retail/SLUS_208.45
expected=ef329eac3ebd9f34eebeac4a4b4defe6f8a62a8e4a3a75aeed313a552d4b0c51
recomp=${PS2RECOMP:-refs/PS2Recomp/out/recomp/ps2xRecomp/ps2_recomp}
out=build/recomp/out
disc=${1:-${DISC:-}}

if [[ -z $disc ]]; then
    echo "usage: tools/recomp/recompile.sh DISC" >&2
    echo "error: no disc; pass an ISO or extracted folder, or set DISC" >&2
    exit 1
fi
[[ -e $disc ]] || { echo "error: disc not found: $disc" >&2; exit 1; }

actual=$(sha256sum "$elf" | cut -d' ' -f1)
if [[ $actual != "$expected" ]]; then
    echo "error: $elf has SHA-256 $actual, expected $expected (USA retail)" >&2
    exit 1
fi

# Link netgame.rel into the main ELF. The linker also checks the REL's
# SHA-256 and moves the heap bottom above the module.
mkdir -p build/netgame
python3 -I tools/netgame/link_netgame.py "$elf" --disc "$disc" \
    --base 0x00800000 -o build/netgame/SLUS_208.45.linked

# Stale files from an earlier run would be compiled too.
rm -rf "$out"
mkdir -p build/recomp
start=$(date +%s.%N)
"$recomp" config/coldwinter.toml > build/recomp/recompile.log 2>&1 || {
    tail -40 build/recomp/recompile.log >&2
    exit 1
}
end=$(date +%s.%N)
sed -n '/========== PS2Recomp report/,/^Warnings/p' build/recomp/recompile.log
printf 'recompile: %.1f s, %s files, %s\n' "$(echo "$end - $start" | bc)" \
    "$(find "$out" -type f | wc -l)" "$(du -sh "$out" | cut -f1)"
