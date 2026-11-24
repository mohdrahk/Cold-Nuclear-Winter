#!/usr/bin/env bash
# Headless Ghidra analysis of every ELF in game/retail/ and game/proto/.
#
# Needs:
#   GHIDRA_HOME  Ghidra install (tested with 12.2), with the
#                ghidra-emotionengine-reloaded extension installed so the
#                r5900:LE:32:default language is available
#   JAVA_HOME    a JDK that matches Ghidra's application.java.min (25 for 12.2)
#
# Output goes to build/ghidra/<variant>/<elf>/ (gitignored). The Ghidra
# project lives in ghidra_projects/ (also gitignored) and is recreated on
# every run.
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
: "${GHIDRA_HOME:?set GHIDRA_HOME to the Ghidra install directory}"
export GHIDRA_HEADLESS_MAXMEM="${GHIDRA_HEADLESS_MAXMEM:-8G}"

proj_dir="$repo/ghidra_projects"
mkdir -p "$proj_dir"

shopt -s nullglob
found=0
for variant in retail proto; do
	for elf in "$repo/game/$variant"/*; do
		[ -f "$elf" ] || continue
		# Only ELF files (skip SYSTEM.CNF and anything else)
		if [ "$(head -c 4 "$elf" | od -An -tx1 | tr -d ' \n')" != "7f454c46" ]; then
			continue
		fi
		found=1
		name="$(basename "$elf")"
		out="$repo/build/ghidra/$variant/$name"
		mkdir -p "$out"
		echo "== $variant/$name -> $out"
		"$GHIDRA_HOME/support/analyzeHeadless" "$proj_dir" "cold_winter_$variant" \
			-import "$elf" -overwrite \
			-processor "r5900:LE:32:default" -cspec default \
			-scriptPath "$repo/tools/ghidra" \
			-postScript ExportAnalysis.java "$out" \
			-log "$out/ghidra.log" -scriptlog "$out/script.log"
	done
done

if [ "$found" = 0 ]; then
	echo "no ELF files found under game/retail or game/proto" >&2
	exit 1
fi
