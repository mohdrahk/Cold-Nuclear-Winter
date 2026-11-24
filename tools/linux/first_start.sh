#!/usr/bin/env bash
# First-start build on Linux. The host runs: bash compiler/first_start.sh ELF NETGAME_FOLDER DIR
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
exec python3 -I "$here/first_start.py" "$@"
