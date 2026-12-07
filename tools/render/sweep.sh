#!/usr/bin/env bash
# R7 sweep (docs/NATIVE_PORT.md): for each level, run the game from the level's start with the scene
# capture and the paired GS frame dumps, render every captured frame natively, and score the
# renders against the game's own pictures (tools/render/pair_frames.py).
#
#   tools/render/sweep.sh GAME_DIR DISC OUT_DIR [LEVEL ...]
#
# GAME_DIR holds coldwinter.exe (a test folder, docs/HARNESS.md); DISC is the disc image or folder;
# OUT_DIR gets one folder per level (scene.cwsc, gs/, render/, worst/, pair.txt, game.log) and
# scores.txt, one line per level: "LEVEL median p90 frames". Everything it writes is game data:
# keep OUT_DIR under build/. Without levels: every story level on the disc.
#
# Paths are passed to the game as Windows paths (cygpath -w); the run length is SWEEP_SECONDS
# (default 250) with tools/render/sweep.pad (or the pad file SWEEP_PAD names), a capture every
# 30 game frames, each with the SWEEP_RUN - 1 frames before it (default 8: a run of 8) so the
# native render builds the game's post-pass blur from the frames before (cwreplay --runs).
#
# SWEEP_JOBS=N (or -j N before GAME_DIR) runs N levels at once. Each job runs the game from its own
# hard-linked copy of GAME_DIR under OUT_DIR/jobs/<n> (tools/render/job_folder.sh): instances in one
# folder share PCSX2's shader cache in gpu-data, and pause_on_focus_loss would stop every job when
# another window has the focus. GAME_DIR must hold game.elf. scores.txt keeps the level order.
# SWEEP_REPLAY names the cwreplay.exe (default build/cwreplay/cwreplay.exe under the checkout).

set -u
JOBS=${SWEEP_JOBS:-1}
if [ "${1:-}" = "-j" ]; then
    JOBS=$2
    shift 2
fi
GAME_DIR=$(cd "$1" && pwd)
DISC=$2
OUT=$3
shift 3
LEVELS=("$@")
if [ ${#LEVELS[@]} -eq 0 ]; then
    LEVELS=(PRBR CAR2 CAR3 CARE BIO1 BIO2 BIO3 FHQ1 FHQ2 FHQA PRES RIN1 RIN2 WIN1 WIN2 WIN3)
fi
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SECONDS_RUN=${SWEEP_SECONDS:-250}
RUN=${SWEEP_RUN:-8}
PAD=$(cygpath -w "${SWEEP_PAD:-$ROOT/tools/render/sweep.pad}")
REPLAY=${SWEEP_REPLAY:-$ROOT/build/cwreplay/cwreplay.exe}
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)

# One level: game run in folder $2, native render, score into $D/score.txt.
sweep_level() {
    local L=$1 G=$2 D="$OUT/$1"
    rm -rf "$D"
    mkdir -p "$D/gs" "$D/render" "$D/worst" "$D/userdata"
    echo "== $L: game run (${SECONDS_RUN} s) in $G"
    (
        cd "$G" || exit 1
        PS2X_DUMP_FRAMES_DIR=$(cygpath -w "$D/gs") PS2X_DUMP_FRAMES_EVERY=0 \
            timeout $((SECONDS_RUN + 80)) ./coldwinter.exe --disc "$(cygpath -w "$DISC")" \
            --data "$(cygpath -w "$D/userdata")" --start-level "$L" --pad-file "$PAD" \
            --capture-scene "$(cygpath -w "$D/scene.cwsc")" --capture-every 30 --capture-run "$RUN" \
            --seconds "$SECONDS_RUN" > "$D/game.log" 2>&1
    )
    grep -a "\[scene\] [0-9]" "$D/game.log" | head -1 | sed "s/^/$L /"
    if [ ! -s "$D/scene.cwsc" ]; then
        echo "$L - - 0 (no capture)" > "$D/score.txt"
        cat "$D/score.txt"
        return
    fi
    echo "== $L: native render"
    (
        cd "$(dirname "$REPLAY")" || exit 1
        "./$(basename "$REPLAY")" --disc "$(cygpath -w "$DISC")" --level "" --capture "$(cygpath -w "$D/scene.cwsc")" \
            --frames all --runs --scale 1 --offscreen "$(cygpath -w "$D/render")\\r_%d.bmp" > "$D/render.log" 2>&1
    )
    python -I "$ROOT/tools/render/pair_frames.py" "$D/render" "$D/gs" "$D/worst" > "$D/pair.txt" 2>&1
    local frames score
    frames=$(grep -o "^[0-9]* frames at delay" "$D/pair.txt" | grep -o "^[0-9]*")
    score=$(grep "^score" "$D/pair.txt" | cut -d' ' -f2-)
    echo "$L ${score:-- -} ${frames:-0}" > "$D/score.txt"
    cat "$D/score.txt"
    # The render BMPs are large and can be made again from scene.cwsc.
    rm -f "$D"/render/*.bmp
}

if [ "$JOBS" -le 1 ]; then
    for L in "${LEVELS[@]}"; do
        sweep_level "$L" "$GAME_DIR"
        cat "$OUT/$L/score.txt" >> "$OUT/scores.txt"
    done
    exit 0
fi

# N workers, each with its own game folder, take the levels in turn from a shared queue (a
# counter file under a mkdir lock).
echo 0 > "$OUT/.next"
rm -rf "$OUT/.lock"
next_level() {
    until mkdir "$OUT/.lock" 2>/dev/null; do sleep 0.2; done
    local i
    i=$(cat "$OUT/.next")
    echo $((i + 1)) > "$OUT/.next"
    rmdir "$OUT/.lock"
    echo "$i"
}
for n in $(seq 1 "$JOBS"); do
    bash "$ROOT/tools/render/job_folder.sh" "$GAME_DIR" "$OUT/jobs/$n" || exit 1
done
for n in $(seq 1 "$JOBS"); do
    (
        # Stagger the starts: boots at the same moment compete for the disc and the shader cache.
        sleep $(((n - 1) * 5))
        while :; do
            i=$(next_level)
            [ "$i" -lt ${#LEVELS[@]} ] || break
            sweep_level "${LEVELS[$i]}" "$OUT/jobs/$n"
        done
    ) &
done
wait
rm -f "$OUT/.next"
for L in "${LEVELS[@]}"; do
    [ -f "$OUT/$L/score.txt" ] && cat "$OUT/$L/score.txt" >> "$OUT/scores.txt"
done
