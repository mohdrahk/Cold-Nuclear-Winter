#!/usr/bin/env bash
# Link the game library against PS2Recomp's stock runtime and start it.
#
#   tools/ps2recomp/setup.sh --runtime   # once: builds the stock runtime
#   tools/recomp/link_check.sh
#
# Builds build/link_check/link_check from tools/recomp/link_check/main.cpp,
# the stock runtime (whole archive, symbols exported) and
# build/game/libcoldwinter_game.so. lld fails the link if the library needs a
# symbol that the runtime does not define; LD_BIND_NOW=1 then makes the
# loader resolve every symbol at start-up. No game data is needed.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
rt=refs/PS2Recomp
rb=$rt/out/recomp
out=build/link_check
lib=build/game/libcoldwinter_game.so
mkdir -p "$out"

for a in "$rb/ps2xRuntime/libps2_runtime.a" "$rb/ps2xIOP/libps2_iop.a" "$lib"; do
    [[ -f $a ]] || { echo "missing $a (run tools/ps2recomp/setup.sh --runtime and tools/recomp/build_game.py)" >&2; exit 1; }
done
raylib=$(find "$rb/_deps" -name libraylib.a | head -1)

clang++ -std=c++20 -O1 -I"$rt/ps2xRuntime/include" -I"$rt/ps2xIOP/include" \
    -c tools/recomp/link_check/main.cpp -o "$out/main.o"
clang++ -fuse-ld=lld -o "$out/link_check" "$out/main.o" \
    -Wl,--export-dynamic \
    -Wl,--whole-archive "$rb/ps2xRuntime/libps2_runtime.a" -Wl,--no-whole-archive \
    "$rb/ps2xIOP/libps2_iop.a" "$raylib" \
    -L"$(dirname "$lib")" -lcoldwinter_game -Wl,-rpath,"$root/$(dirname "$lib")" \
    -lX11 -lGL -lpthread -ldl -lm
echo "linked $out/link_check"
undefined=$(llvm-nm -D --undefined-only "$lib" | wc -l)
echo "library imports $undefined symbols"
LD_BIND_NOW=1 "$out/link_check"
