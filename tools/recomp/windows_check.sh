#!/usr/bin/env bash
# Build the game library for Windows (MinGW-w64 target) as a DLL that
# imports the runtime from the executable, to check that model links.
#
#   tools/recomp/windows_check.sh [opt]     # default O0, the quick check
#
# Needs clang, lld, llvm-dlltool and the MinGW-w64 headers and libraries
# (Ubuntu: g++-mingw-w64-x86-64-posix mingw-w64-x86-64-dev). Uses the
# partitions written by tools/recomp/build_game.py. No runtime is built:
# the import library is made from the symbols the DLL leaves undefined,
# which on Windows is exactly what ColdWinter.exe has to export.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
opt=${1:-O0}
rt=refs/PS2Recomp
out=build/windows_check
target=x86_64-w64-mingw32
mkdir -p "$out/obj"
rm -f "$out"/obj/*.o
parts=(build/game/parts/part_*.cpp src/game/*.cpp)
[[ -f ${parts[0]} ]] || { echo "run tools/recomp/build_game.py first" >&2; exit 1; }

start=$(date +%s)
printf '%s\n' "${parts[@]}" | xargs -P "$(nproc)" -I{} sh -c '
    clang++ --target='"$target"' -std=c++20 -'"$opt"' -march=x86-64-v2 -w -DNDEBUG \
        -I'"$rt"'/ps2xRuntime/include -I'"$rt"'/ps2xRuntime/src/lib/Kernel -I'"$rt"'/ps2xIOP/include \
        -Ibuild/recomp/out -c "$1" -o '"$out"'/obj/$(basename "$1" .cpp).o' _ {}
echo "compiled ${#parts[@]} units for $target -$opt in $(( $(date +%s) - start )) s"

# Symbols the game code needs from the runtime: everything undefined that
# the MinGW runtime libraries do not provide.
llvm-nm --undefined-only --format=just-symbols "$out"/obj/*.o | sort -u > "$out/undefined.txt"
llvm-nm --defined-only --format=just-symbols "$out"/obj/*.o | sort -u > "$out/defined.txt"
comm -23 "$out/undefined.txt" "$out/defined.txt" |
    grep -E '^_ZN(K?10PS2Runtime|9ps2_stubs|12ps2_syscalls)' > "$out/runtime_imports.txt"
{ echo "LIBRARY ColdWinter.exe"; echo "EXPORTS"; cat "$out/runtime_imports.txt"; } > "$out/ColdWinter.def"
llvm-dlltool -m i386:x86-64 -d "$out/ColdWinter.def" -l "$out/libColdWinter.a"
echo "runtime imports: $(wc -l < "$out/runtime_imports.txt")"

clang++ --target=$target -shared -fuse-ld=lld -static-libgcc -static-libstdc++ \
    -o "$out/coldwinter_game.dll" "$out"/obj/*.o "$out/libColdWinter.a" \
    -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic \
    -Wl,--out-implib,"$out/libcoldwinter_game.dll.a"
ls -l "$out/coldwinter_game.dll"
llvm-objdump -p "$out/coldwinter_game.dll" | grep -E "DLL Name" | sort -u
