#!/usr/bin/env bash
# Builds the Linux release kit from a built repo. Run inside the tools/docker image:
#   make_kit.sh /work/repo /out/kit [/out/ColdWinter-linux.tar.gz]
set -euo pipefail
repo=$(readlink -f "${1:?repo}")
out=$(readlink -f "${2:?out}")
archive=${3:-}
rm -rf "$out"
mkdir -p "$out/assets" "$out/compiler/config" "$out/compiler/include/ps2xRuntime/src" \
         "$out/compiler/include/ps2xIOP" "$out/compiler/tools" "$out/compiler/src"
cp "$repo/build/host/coldwinter" "$out/coldwinter"
cp "$repo/refs/PS2Recomp/out/recomp/ps2xRecomp/ps2_recomp" "$out/compiler/ps2_recomp"
cp -r "$repo/refs/PS2Recomp/ps2xRuntime/include" "$out/compiler/include/ps2xRuntime/include"
cp -r "$repo/refs/PS2Recomp/ps2xIOP/include" "$out/compiler/include/ps2xIOP/include"
cp -r "$repo/refs/PS2Recomp/ps2xRuntime/src/lib" "$out/compiler/include/ps2xRuntime/src/lib"
cp "$repo/config/coldwinter.toml" "$repo/config/coldwinter_functions.csv" "$out/compiler/config/"
cp -r "$repo/src/game" "$out/compiler/src/game"
cp -r "$repo/tools/netgame" "$repo/tools/snr2" "$out/compiler/tools/"
cp "$repo/tools/linux/first_start.py" "$repo/tools/linux/first_start.sh" "$out/compiler/"
chmod +x "$out/compiler/first_start.sh"
{
    echo "recompiler_version=ps2_recomp-$(sha256sum "$out/compiler/ps2_recomp" | cut -d' ' -f1)"
    echo "config_version=$(sha256sum "$out/compiler/config/coldwinter.toml" | cut -d' ' -f1)"
} > "$out/compiler/stamp.txt"
echo "Drop the Cold Winter (USA) ISO in this folder." > "$out/assets/PUT THE ISO HERE.txt"
echo "Cold Winter PC port 0.2.0" > "$out/VERSION.txt"
echo "kit: $out, compiler $(du -sm "$out/compiler" | cut -f1) MB"
if [[ -n $archive ]]; then
    rm -f "$archive"
    tar -czf "$archive" -C "$(dirname "$out")" "$(basename "$out")"
    echo "archive: $archive, $(( $(stat -c%s "$archive") / 1024 / 1024 )) MB"
fi
