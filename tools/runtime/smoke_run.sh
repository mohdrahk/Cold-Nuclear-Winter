#!/usr/bin/env bash
# Headless smoke run: boot the game from _start with the disc layer and the
# call trace, and stop at the first disc file the disc lacks.
#
#   tools/runtime/smoke_run.sh [DISC] [SECONDS] [HOST OPTIONS...]
#
# DISC defaults to an empty folder (build/smoke/empty_disc), which is what
# the cloud sessions use since they have no game data. Locally, pass the
# ISO or the extracted disc. The ELF is the combined image
# build/netgame/SLUS_208.45.linked (main ELF plus netgame.rel), so the disc
# must supply NETGAME.REL; an empty disc cannot boot it. Needs
# tools/recomp/build_game.py's library and the host (cmake -S . -B
# build/host; ninja -C build/host). Without a display it runs under
# xvfb-run. The log is build/smoke/smoke.log.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
out=build/smoke
mkdir -p "$out"
disc=${1:-$out/empty_disc}
seconds=${2:-120}
[[ -n ${1:-} ]] || { rm -rf "$disc"; mkdir -p "$disc"; }

host=build/host/coldwinter
lib=build/game/libcoldwinter_game.so
elf=build/netgame/SLUS_208.45.linked
for f in "$host" "$lib" "$elf"; do
    [[ -f $f ]] || { echo "missing $f (see docs/RUNTIME.md, \"Running the host\")" >&2; exit 1; }
done

cmd=("$host" --game "$lib" --disc "$disc" --elf "$elf"
     --data "$out/userdata" --repo "$root" --trace --stop-on-disc-miss --seconds "$seconds" "${@:3}")
if [[ -z ${DISPLAY:-} ]]; then
    cmd=(xvfb-run -a -s "-screen 0 1280x720x24" "${cmd[@]}")
fi
export LIBGL_ALWAYS_SOFTWARE=${LIBGL_ALWAYS_SOFTWARE:-1}
set +e
"${cmd[@]}" > "$out/smoke.log" 2>&1
rc=$?
set -e
echo "exit code $rc, log $out/smoke.log ($(wc -l < "$out/smoke.log") lines)"
grep -E '^\[disc\]|^\[trace\] summary|stopping|Unimplemented|Missing|missing function|unhandled' "$out/smoke.log" | head -40 || true
