#!/usr/bin/env bash
# R7: which captured frame a sweep's GS pictures match. For every fourth paired frame N of a level
# folder (a sweep.sh output with --capture-run, so the capture holds N and the frames before it),
# renders N, N-1 ... N-MAX natively and scores each against the GS picture g<N>_0.png at 160x112.
# Prints, over the frames where the lags differ by more than 1 (the camera moves), how often each
# lag matched best, and the median difference by lag. Lag 0 best means the dumps are paired.
#
#   tools/render/lag_check.sh LEVEL_DIR DISC [MAX]   (MAX default 4, at most the run length - 1)
#
# Renders go to a temporary folder under LEVEL_DIR and are deleted after.

set -u
D=$(cd "$1" && pwd)
DISC=$2
MAX=${3:-4}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
REPLAY=${LAG_REPLAY:-$ROOT/build/cwreplay/cwreplay.exe}
OUT="$D/lag_check"
rm -rf "$OUT"
mkdir -p "$OUT"
FRAMES=$(ls "$D/gs" | sed -n 's/^g\([0-9]*\)_0\.png$/\1/p' | sort -n | awk 'NR % 4 == 0')
LIST=""
for f in $FRAMES; do
    for k in $(seq 0 "$MAX"); do
        LIST="$LIST,$((f - k))"
    done
done
(
    cd "$(dirname "$REPLAY")" || exit 1
    "./$(basename "$REPLAY")" --disc "$(cygpath -w "$DISC")" --level "" --capture "$(cygpath -w "$D/scene.cwsc")" \
        --frames "${LIST#,}" --scale 1 --offscreen "$(cygpath -w "$OUT")\\r_%d.bmp" > "$OUT/render.log" 2>&1
)
python -I - "$OUT" "$D/gs" "$MAX" $FRAMES <<'EOF'
import os, sys
import numpy as np
from PIL import Image
out, gs, top = sys.argv[1], sys.argv[2], int(sys.argv[3])
wins = {k: 0 for k in range(top + 1)}
by_lag = {k: [] for k in range(top + 1)}
moving = 0
for f in map(int, sys.argv[4:]):
    picture = os.path.join(gs, f"g{f}_0.png")
    if not os.path.exists(picture):
        continue
    g = np.asarray(Image.open(picture).convert("L").resize((160, 112))).astype(float)
    d = {}
    for k in range(top + 1):
        render = os.path.join(out, f"r_{f - k}.bmp")
        if os.path.exists(render):
            a = np.asarray(Image.open(render).convert("L").resize((160, 112))).astype(float)
            d[k] = float(np.abs(a - g).mean())
    if len(d) <= top:
        continue
    for k, v in d.items():
        by_lag[k].append(v)
    if max(d.values()) - min(d.values()) > 1.0:
        moving += 1
        wins[min(d, key=d.get)] += 1
print(f"{moving} moving frames; best lag counts: " + ", ".join(f"{k}: {v}" for k, v in wins.items()))
print("median by lag: " + ", ".join(f"{k}: {np.median(v):.2f}" for k, v in by_lag.items() if v))
EOF
rm -rf "$OUT"
