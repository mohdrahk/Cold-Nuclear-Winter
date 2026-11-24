#!/usr/bin/env bash
# The public source of a release (GPL-3.0: whoever gets coldwinter.exe can get its source).
#
#   tools/release/export_source.sh OUT_DIR [COMMIT] [VERSION]
#
# Writes OUT_DIR as a plain tree (no history) of COMMIT (default HEAD): what builds coldwinter.exe
# and the first-start kit (src, tools with the PS2Recomp patches, config, tests, the root
# CMakeLists, LICENSE, THIRD_PARTY_NOTICES) and a README that says which release it is. Left out:
# game/ (the retail executable), docs/ (development notes), tasks/ and CLAUDE.md (instructions for
# the coding agents). The game is never in it: the first start builds the game code on the
# player's PC from their own disc.
#
# Then it checks OUT_DIR and fails if it finds an ELF or ISO, a file over 4 MB, the retail
# executable's name, or one of the strings in CW_EXPORT_FORBID (a |-separated list of personal
# strings to refuse, such as a user name or an e-mail address; pass it from the environment so
# the list itself is not in the repository).
set -eu
OUT=$1
COMMIT=${2:-HEAD}
VERSION=${3:-}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
SHA=$(git rev-parse "$COMMIT")
PATHS=(src tools config tests CMakeLists.txt LICENSE THIRD_PARTY_NOTICES.md .gitignore .gitattributes)

rm -rf "$OUT"
mkdir -p "$OUT"
git archive --format=tar "$SHA" -- "${PATHS[@]}" | tar -x -C "$OUT"

cat > "$OUT/README.md" <<EOF
# Cold Nuclear Winter

The Cold Winter PC port: a native Windows build of Cold Winter (PS2, 2005) made by statically
recompiling the game's own executable. This repository holds the release builds (Releases) and
their source (this tree).

**No game code or data is here, in the source or in the releases.** You need your own copy of
the game, the USA disc (SLUS-20845), as an ISO or an extracted folder. The first start builds the
game code on your PC from your own disc.

## Playing

Download \`ColdWinter.zip\` from the latest release, unzip it anywhere writable, put your ISO in
the \`assets\` folder and run \`coldwinter.exe\`. Each release's notes list what changed and what
is known not to work yet. The game checks this repository's releases for updates
(\`coldwinter.exe --update-check\`); updates keep your saves, settings and \`assets\` folder.

## Source

Licence: GPL-3.0 (LICENSE), because it builds on PS2Recomp (https://github.com/ran-j/PS2Recomp).
Other components and their licences: THIRD_PARTY_NOTICES.md. This tree is the source of
everything in the release zip${VERSION:+ $VERSION} (snapshot of commit \`$SHA\`; each release has a
matching \`source-v<version>\` tag here).

### Layout

- \`src/host\`: the executable (settings, first start, the F10 overlay, the updater, the hooks).
- \`src/game\`, \`config\`: what the first start feeds the recompiler (stubs, function list,
  recompiler configuration).
- \`tools/ps2recomp\`: PS2Recomp's pinned upstream commit and the patches applied to it.
- \`tools/release\`: the release build (\`build_recomp.cmd\`, \`make_kit.ps1\`) and this export.
- \`tools/mingw\`, \`tools/windows\`: the host's CMake project and the first-start script.
- \`src/cwreplay\`, \`src/cwasset\`: the native renderer (in progress).
- \`tests\`: settings, overlay, update logic and the updater end to end.

### Building the release

1. PS2Recomp: clone it at the commit in \`tools/ps2recomp\` into \`refs/PS2Recomp\` and apply the
   patches in \`tools/ps2recomp/patches\` in order (\`tools/ps2recomp/setup.sh\` does both).
2. The recompiler with the static runtime: \`tools\\release\\build_recomp.cmd\` (MSVC).
3. The host with llvm-mingw (x86_64, UCRT):
   \`\`\`
   cmake -S tools/mingw -B build/host -G Ninja -DCMAKE_BUILD_TYPE=Release
         -DCMAKE_C_COMPILER=<llvm-mingw>/bin/x86_64-w64-mingw32-clang.exe
         -DCMAKE_CXX_COMPILER=<llvm-mingw>/bin/x86_64-w64-mingw32-clang++.exe
         -DCMAKE_C_FLAGS=-march=x86-64-v2 -DCMAKE_CXX_FLAGS=-march=x86-64-v2
         -DCW_GAME_DLL=ON -DPS2X_GS_BACKEND=PARALLEL_GS
         -DCW_VU_PROGRAMS=<a folder that does not exist> -DPS2X_VU_PROGRAM_PROFILES=
   ninja -C build/host coldwinter
   \`\`\`
4. The kit and zip: \`tools\\release\\make_kit.ps1 -Out build\\kit -Zip build\\ColdWinter.zip
   -HostExe build\\host\\coldwinter.exe\` (it needs the llvm-mingw tree in \`build\\toolchain\`, the
   embeddable Python zip and ninja).
EOF

# Checks.
fail=0
while IFS= read -r -d '' f; do
    size=$(stat -c %s "$f")
    if [ "$size" -gt 4194304 ]; then echo "export: too large: $f ($size bytes)" >&2; fail=1; fi
    if [ "$(head -c 4 "$f" | od -An -tx1 | tr -d ' ')" = "7f454c46" ]; then echo "export: ELF: $f" >&2; fail=1; fi
    case "$f" in *.iso|*.ISO|*SLUS_208*|*.elf|*.ELF) echo "export: game file: $f" >&2; fail=1 ;; esac
done < <(find "$OUT" -type f -print0)
if [ -n "${CW_EXPORT_FORBID:-}" ]; then
    if grep -rIl -iE "$CW_EXPORT_FORBID" "$OUT" >/dev/null 2>&1; then
        echo "export: personal strings in:" >&2
        grep -rIl -iE "$CW_EXPORT_FORBID" "$OUT" >&2
        fail=1
    fi
fi
[ "$fail" -eq 0 ] || { echo "export: refused" >&2; exit 1; }
echo "export: $(find "$OUT" -type f | wc -l) files, $(du -sh "$OUT" | cut -f1), commit $SHA"
