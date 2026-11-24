#!/usr/bin/env bash
# Runs a built Linux kit headless, letting its first start build the game library.
#   test_kit.sh KIT_DIR [ISO] [SECONDS]
set -euo pipefail
kit=${1:-/out/linux-kit}
iso=${2:-/disc/Cold Winter (USA).iso}
seconds=${3:-30}
ln -sf "$iso" /tmp/cw-disc.iso
cd "$kit"
# lavapipe aborts on its own worker mutex with more than one rasterizer thread.
export LP_NUM_THREADS=${LP_NUM_THREADS:-1}
set +e
xvfb-run -a ./coldwinter --disc /tmp/cw-disc.iso --seconds "$seconds" > /out/linux-kit-run.log 2>&1
rc=$?
set -e
echo "kit host rc=$rc, log at /out/linux-kit-run.log"
