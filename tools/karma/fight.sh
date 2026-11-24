#!/usr/bin/env bash
# Scripted fight with the physics trace on (docs/PHYSICS.md): no player needed.
#
#   tools/karma/fight.sh GAME_DIR DISC OUT_DIR [LEVEL] [SECONDS]
#
# GAME_DIR is a test folder (docs/HARNESS.md; make one with tools/render/job_folder.sh, with
# skip_intros = true in its coldwinter.toml). The game starts LEVEL (default CAR2) and plays
# tools/karma/fight.pad for SECONDS (default 470): Cross every 5 s through menus and movies, then
# walk, turn and fire in a loop. Soldiers and the player die along the way. OUT_DIR gets game.log
# (the [karma] and [karma-q] lines), out.log and frame dumps every 60 frames in gs/. Read the
# ragdolls with: python -I tools/karma/sink.py OUT_DIR/game.log
# Everything written is game output: keep OUT_DIR under build/. Extra environment passes through
# (CW_KARMA_PS2_SOLVER=1 runs the PS2 solver for comparison).
set -u
GAME_DIR=$(cd "$1" && pwd)
DISC=$2
OUT=$3
LEVEL=${4:-CAR2}
SECS=${5:-470}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
rm -rf "$OUT"
mkdir -p "$OUT/gs" "$OUT/userdata"
OUT=$(cd "$OUT" && pwd)
cd "$GAME_DIR" || exit 1
CW_KARMA_TRACE=1 PS2X_DUMP_FRAMES_DIR=$(cygpath -w "$OUT/gs") PS2X_DUMP_FRAMES_EVERY=60 \
    timeout $((SECS + 80)) ./coldwinter.exe --disc "$(cygpath -w "$DISC")" --data "$(cygpath -w "$OUT/userdata")" \
    --start-level "$LEVEL" --pad-file "$(cygpath -w "$ROOT/tools/karma/fight.pad")" --seconds "$SECS" \
    > "$OUT/out.log" 2> "$OUT/game.log"
echo "exit $?"
