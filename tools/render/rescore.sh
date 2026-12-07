#!/usr/bin/env bash
# R7: render a sweep's captures again with a (newer) viewer and score them on the level's own
# frames (tools/render/pair_frames.py --capture), without running the game again.
#
#   tools/render/rescore.sh SWEEP_DIR DISC [CWREPLAY_EXE]
#
# SWEEP_DIR is a tools/render/sweep.sh output folder (one folder per level with scene.cwsc and
# gs/); each level gets render/ (deleted again), worst/ and pair.txt anew, and SWEEP_DIR/rescores.txt
# one line per level: "LEVEL median p90 frames". CWREPLAY_EXE defaults to build/cwreplay.

set -u
SWEEP=$(cd "$1" && pwd)
DISC=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
REPLAY=${3:-$ROOT/build/cwreplay/cwreplay.exe}
: > "$SWEEP/rescores.txt"
for D in "$SWEEP"/*/; do
    L=$(basename "$D")
    [ -s "$D/scene.cwsc" ] || continue
    rm -rf "$D/render" "$D/worst"
    mkdir -p "$D/render" "$D/worst"
    (
        cd "$(dirname "$REPLAY")" || exit 1
        "./$(basename "$REPLAY")" --disc "$(cygpath -w "$DISC")" --level "" --capture "$(cygpath -w "$D/scene.cwsc")" \
            --frames all --runs --scale 1 --offscreen "$(cygpath -w "$D/render")\\r_%d.bmp" > "$D/render.log" 2>&1
    )
    python -I "$ROOT/tools/render/pair_frames.py" "$D/render" "$D/gs" "$D/worst" --capture "$D/scene.cwsc" > "$D/pair.txt" 2>&1
    frames=$(grep -o "^[0-9]* frames at delay" "$D/pair.txt" | grep -o "^[0-9]*")
    score=$(grep "^score" "$D/pair.txt" | cut -d' ' -f2-)
    echo "$L ${score:-- -} ${frames:-0}" | tee -a "$SWEEP/rescores.txt"
    rm -f "$D"/render/*.bmp
done
