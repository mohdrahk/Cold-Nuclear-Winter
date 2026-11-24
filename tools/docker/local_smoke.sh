#!/usr/bin/env bash
# Build everything and run the smoke test against a disc, inside the
# tools/docker image. The repository is cloned from the read-only mount into
# the container's own volume, so line endings are Linux ones and the build
# does not run on a slow Windows bind mount.
#
# From the repository root on Windows (Git Bash):
#   docker build -t coldwinter-build tools/docker
#   docker run --rm -v coldwinter-work:/work -v "$PWD:/src:ro" \
#     -v "C:/path/to/iso/folder:/disc:ro" coldwinter-build \
#     bash /src/tools/docker/local_smoke.sh "/disc/Cold Winter (USA).iso" 120
#
# The work volume keeps the PS2Recomp build, the generated code and the game
# library between runs, so only changed steps redo work. The log ends up in
# /work/repo/build/smoke/smoke.log; copy it out with
#   docker run --rm -v coldwinter-work:/work -v "$PWD/build:/out" coldwinter-build \
#     cp /work/repo/build/smoke/smoke.log /out/
set -euo pipefail

disc=${1:?usage: local_smoke.sh DISC [SECONDS [HOST OPTIONS...]]}
seconds=${2:-120}
repo=/work/repo
# lavapipe, the software Vulkan driver here, aborts on a mutex in its own worker
# threads as soon as paraLLEl-GS scans out; one rasterizer thread avoids it. It
# affects only this driver, not a real GPU.
export LP_NUM_THREADS=${LP_NUM_THREADS:-1}

# The checked-out commit of the source, fetched into the work clone. The
# source defaults to /src and its HEAD. A worktree checkout's .git is a file
# pointing at a host path the container cannot read, so the caller can set
# GIT_SRC to the shared object store (the main checkout, whose .git holds all
# worktree branches) and GIT_REF to the worktree's branch.
git_src=${GIT_SRC:-/src}
git_ref=${GIT_REF:-HEAD}
if [[ ! -d $repo/.git ]]; then
    git clone --no-hardlinks "$git_src" "$repo"
fi
cd "$repo"
git fetch -q "$git_src" "$git_ref"
git checkout -q --detach FETCH_HEAD
echo "== repo at $(git log --oneline -1)"

step() { echo; echo "== $1 ($(date +%T))"; }

step "PS2Recomp and runtime"
tools/ps2recomp/setup.sh --runtime

if [[ ! -d build/recomp/out ]] || [[ config/coldwinter.toml -nt build/recomp/out ]] \
   || [[ config/coldwinter_functions.csv -nt build/recomp/out ]] \
   || [[ refs/PS2Recomp/out/recomp/ps2xRecomp/ps2_recomp -nt build/recomp/out ]] \
   || [[ tools/netgame/link_netgame.py -nt build/recomp/out ]] \
   || [[ tools/netgame/iso9660.py -nt build/recomp/out ]]; then
    step "link netgame.rel and recompile"
    tools/recomp/recompile.sh "$disc"
    touch build/recomp/out
fi

step "game library"
time python3 tools/recomp/build_game.py

step "host"
cmake -S . -B build/host -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_C_COMPILER=clang > /dev/null
ninja -C build/host
ctest --test-dir build/host --output-on-failure

step "smoke run on $disc for ${seconds}s"
tools/runtime/smoke_run.sh "$disc" "$seconds" "${@:3}"
