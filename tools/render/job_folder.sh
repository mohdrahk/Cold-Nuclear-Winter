#!/usr/bin/env bash
# One game folder per parallel job (docs/HARNESS.md, "Several game instances at once").
#
#   tools/render/job_folder.sh GAME_DIR JOB_DIR
#
# JOB_DIR gets hard links to GAME_DIR's coldwinter.exe, DLLs and game.elf (the linked image the
# exe must load, or the boot stops after NETGAME.REL) and to its resources, D3D12 and compiler
# folders, so a job folder costs almost no disk. What an instance writes beside the exe is its
# own: gpu-data (PCSX2's shader cache and logs, seeded from GAME_DIR's cache), mc0, mc1 and
# coldwinter.toml. The toml is GAME_DIR's with pause_on_focus_loss and check_for_updates off: an
# instance pauses whenever the foreground window is not a Cold Winter one, which in a sweep
# would stop every job the moment the owner clicks elsewhere. Hard links need GAME_DIR and
# JOB_DIR on one volume; across volumes the files are copied. Running it again refreshes the links.

set -eu
SRC=$1
DST=$2
[ -f "$SRC/coldwinter.exe" ] || { echo "job_folder: no coldwinter.exe in $SRC" >&2; exit 1; }
[ -f "$SRC/game.elf" ] || echo "job_folder: warning: no game.elf in $SRC; the game stops at boot" >&2
mkdir -p "$DST"
link() { ln -f "$1" "$2" 2>/dev/null || cp -f "$1" "$2"; }
for f in "$SRC"/*.exe "$SRC"/*.dll "$SRC"/game.elf "$SRC"/game.stamp; do
    [ -f "$f" ] && link "$f" "$DST/$(basename "$f")"
done
for d in resources D3D12 compiler textures; do
    [ -d "$SRC/$d" ] || continue
    rm -rf "${DST:?}/$d"
    cp -al "$SRC/$d" "$DST/$d" 2>/dev/null || cp -a "$SRC/$d" "$DST/$d"
done
mkdir -p "$DST/gpu-data" "$DST/mc0" "$DST/mc1"
if [ -d "$SRC/gpu-data/cache" ] && [ ! -d "$DST/gpu-data/cache" ]; then
    cp -a "$SRC/gpu-data/cache" "$DST/gpu-data/cache"
fi
if [ -f "$SRC/coldwinter.toml" ]; then
    sed -e 's/^pause_on_focus_loss *=.*/pause_on_focus_loss = false/' \
        -e 's/^check_for_updates *=.*/check_for_updates = false/' "$SRC/coldwinter.toml" > "$DST/coldwinter.toml"
else
    printf '[general]\npause_on_focus_loss = false\ncheck_for_updates = false\n' > "$DST/coldwinter.toml"
fi
grep -q '^pause_on_focus_loss' "$DST/coldwinter.toml" ||
    sed -i 's/^\[general\]$/[general]\npause_on_focus_loss = false/' "$DST/coldwinter.toml"
