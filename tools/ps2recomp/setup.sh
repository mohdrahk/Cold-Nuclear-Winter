#!/usr/bin/env bash
# Check out PS2Recomp, put Burnout Dominator Reversed's copy of it on top,
# apply our patches and build the recompiler (ps2_recomp). Everything lands in
# refs/PS2Recomp, which is not committed.
#
# The base is the PS2Recomp copy from literalynn/BurnoutDominatorReversed
# (GPL-3.0, like PS2Recomp and this project): upstream at the commit it was
# taken from, plus its runtime and IOP work (SPU2 emulation, SIF commands both
# ways, a faster IOP interpreter, IOP diagnostics; see its docs/CHANGES.md).
# Only the PS2Recomp directories are taken, not the game-specific parts.
#
#   tools/ps2recomp/setup.sh            # clone if needed, patch, build
#   tools/ps2recomp/setup.sh --runtime  # also build the stock runtime library
#
# The runtime's GS backend comes from the PS2X_GS_BACKEND environment variable:
# PARALLEL_GS (the default on Linux: paraLLEl-GS on Vulkan, with the CPU
# rasterizer kept as the run-time fallback) or CPU (CPU rasterizer only, no
# Vulkan code). For example:
#
#   PS2X_GS_BACKEND=CPU tools/ps2recomp/setup.sh --runtime
#
# PARALLEL_GS also downloads parallel-gs and its Granite submodules from GitHub
# at the commit pinned in ps2xRuntime/cmake/ParallelGS.cmake.
#
# Needs git, CMake 3.21+, Ninja, Clang and Python 3, and an x86-64-v2 CPU
# (SSE4.1: the base runtime uses it, like the game library and host). FetchContent downloads ELFIO,
# toml11, fmt, libdwarf and rabbitizer (and raylib for --runtime) from GitHub.
set -euo pipefail

PS2RECOMP_URL=https://github.com/ran-j/PS2Recomp
# Pinned commit: the upstream commit Burnout Dominator Reversed took its copy
# from ("Dispatch syscalls 0x79/0x7A to the existing SIF register handlers
# (#274)").
PS2RECOMP_COMMIT=2c5fbb9389e11dd95693385969490c9e8e6f57b4
DOMINATOR_URL=https://github.com/literalynn/BurnoutDominatorReversed
DOMINATOR_COMMIT=49f5ff6b137aebecab842d1b07294c49dcb232dc
DOMINATOR_DIRS=(ps2xAnalyzer ps2xIOP ps2xRecomp ps2xRuntime ps2xStudio ps2xTest android vita)
BRANCH=coldwinter

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
src=$root/refs/PS2Recomp
build=$src/out/recomp
runtime=0
[[ ${1:-} == --runtime ]] && runtime=1
if [[ -z ${PS2X_GS_BACKEND:-} ]]; then
    [[ $(uname -s) == Linux ]] && PS2X_GS_BACKEND=PARALLEL_GS || PS2X_GS_BACKEND=CPU
fi
PS2X_GS_BACKEND=${PS2X_GS_BACKEND^^}
case $PS2X_GS_BACKEND in
    CPU|PARALLEL_GS) ;;
    *) echo "PS2X_GS_BACKEND must be CPU or PARALLEL_GS, not $PS2X_GS_BACKEND" >&2; exit 1 ;;
esac

if [[ ! -d $src/.git ]]; then
    mkdir -p "$root/refs"
    git clone "$PS2RECOMP_URL" "$src"
fi

# Burnout Dominator Reversed's PS2Recomp directories over the upstream ones, as
# one commit. Its repository stores CRLF line endings; they become LF so our
# patches apply.
overlay() {
    local dom=$root/refs/BurnoutDominator
    if [[ ! -d $dom/.git ]]; then
        git -c core.autocrlf=false clone -q --no-checkout "$DOMINATOR_URL" "$dom"
    fi
    git -C "$dom" cat-file -e "$DOMINATOR_COMMIT^{commit}" 2>/dev/null || git -C "$dom" fetch -q origin
    git -C "$dom" -c core.autocrlf=false checkout -q -f "$DOMINATOR_COMMIT"
    local dir
    for dir in "${DOMINATOR_DIRS[@]}"; do
        rm -rf "${1:?}/$dir"
        cp -r "$dom/$dir" "$1/$dir"
    done
    cp "$dom/CMakeSettings.json" "$1/"
    # The runtime compiles recorded VU programs with this (PS2X_VU_PROGRAM_PROFILES).
    mkdir -p "$1/tools"
    cp "$dom/tools/compile_vu_programs.py" "$1/tools/"
    grep -v 'cmake/Burnout.cmake' "$dom/CMakeLists.txt" > "$1/CMakeLists.txt"
    python3 - "$1" "${DOMINATOR_DIRS[@]}" CMakeLists.txt CMakeSettings.json tools/compile_vu_programs.py <<'PY'
import os, sys
os.chdir(sys.argv[1])
for top in sys.argv[2:]:
    paths = [top] if os.path.isfile(top) else [
        os.path.join(r, f) for r, _, fs in os.walk(top) for f in fs]
    for path in paths:
        data = open(path, "rb").read()
        if b"\0" not in data[:8000] and b"\r\n" in data:
            open(path, "wb").write(data.replace(b"\r\n", b"\n"))
PY
    git -C "$1" add -A
    git -C "$1" -c user.name=Fleet -c user.email=fleet@localhost commit -q \
        -m "Burnout Dominator Reversed's PS2Recomp (${DOMINATOR_COMMIT:0:7})"
}

cd "$src"
git config core.autocrlf false
if ! git cat-file -e "$PS2RECOMP_COMMIT^{commit}" 2>/dev/null; then
    git fetch origin
fi

# Rebuild the patched branch from the pinned commits whenever the base or the
# patches differ from what is applied.
want=$( (echo "$DOMINATOR_COMMIT"; cat "$here"/patches/*.patch) | sha256sum | cut -d' ' -f1)
have=$(git config --get coldwinter.patches || true)
if [[ $(git rev-parse --abbrev-ref HEAD) != "$BRANCH" || $want != "$have" ]] ||
   [[ $(git merge-base HEAD "$PS2RECOMP_COMMIT") != "$PS2RECOMP_COMMIT" ]]; then
    git checkout -q -f -B "$BRANCH" "$PS2RECOMP_COMMIT"
    overlay "$src"
    git -c user.name=Fleet -c user.email=fleet@localhost am -q --committer-date-is-author-date "$here"/patches/*.patch
    git config coldwinter.patches "$want"
fi
echo "PS2Recomp $(git rev-parse --short "$PS2RECOMP_COMMIT") + Burnout Dominator ${DOMINATOR_COMMIT:0:7} + $(ls "$here"/patches/*.patch | wc -l) patches"

cmake -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_C_FLAGS=-march=x86-64-v2 -DCMAKE_CXX_FLAGS=-march=x86-64-v2 \
    -DPS2X_BUILD_RUNTIME=$([[ $runtime == 1 ]] && echo ON || echo OFF) \
    -DPS2X_GS_BACKEND="$PS2X_GS_BACKEND" \
    -DPS2X_ENABLE_AGRESSIVE_LOGS=OFF -DPS2X_ENABLE_IOP_RPC_TRACE=OFF \
    -DPS2X_BUILD_ANALYZER=OFF -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF \
    -DPS2X_ENABLE_FFMPEG=OFF -DPS2X_ENABLE_DEBUG_UI=OFF -DPS2X_ENABLE_SCCACHE=OFF >/dev/null
targets=(ps2_recomp)
[[ $runtime == 1 ]] && targets+=(ps2_runtime ps2_iop raylib)
ninja -C "$build" "${targets[@]}"
echo "recompiler: $build/ps2xRecomp/ps2_recomp"
[[ $runtime == 1 ]] && echo "runtime: $build/ps2xRuntime/libps2_runtime.a (GS backend $PS2X_GS_BACKEND)"
true
