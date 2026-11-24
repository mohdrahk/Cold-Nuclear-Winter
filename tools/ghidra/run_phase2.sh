#!/usr/bin/env bash
# Phase 2 Ghidra pipeline for the retail ELF.
#
#   run_phase2.sh analyze   fresh import with the SNR2 symbols and the non-EE
#                           exclusions applied before auto-analysis, then the
#                           same scripts again as post-scripts, the missing
#                           call targets and vtable slots made functions, then
#                           exports
#   run_phase2.sh apply     apply docs/data/retail_names.csv to the analyzed
#                           project (no re-analysis) and export it again to
#                           build/ghidra/phase2/SLUS_208.45/named/
#
# Full Phase 2 run:
#   run_phase2.sh analyze
#   python3 -I tools/names/build_names.py          # docs/data/retail_names.csv
#   run_phase2.sh apply
#   python3 -I tools/names/export_function_map.py  # docs/data/retail_functions.csv
#
# Needs GHIDRA_HOME (12.2 with ghidra-emotionengine-reloaded) and JAVA_HOME
# (a JDK 25), like run_headless.sh. The project goes to
# ghidra_projects/cold_winter_phase2 and the exports to build/ghidra/phase2/
# (both gitignored).
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
: "${GHIDRA_HOME:?set GHIDRA_HOME to the Ghidra install directory}"
export GHIDRA_HEADLESS_MAXMEM="${GHIDRA_HEADLESS_MAXMEM:-8G}"

elf="$repo/game/retail/SLUS_208.45"
data="$repo/docs/data"
proj_dir="$repo/ghidra_projects"
proj=cold_winter_phase2
out="$repo/build/ghidra/phase2/SLUS_208.45"
mkdir -p "$proj_dir" "$out"

headless=("$GHIDRA_HOME/support/analyzeHeadless" "$proj_dir" "$proj")

case "${1:-}" in
analyze)
	"${headless[@]}" -import "$elf" -overwrite \
		-processor "r5900:LE:32:default" -cspec default \
		-scriptPath "$repo/tools/ghidra" \
		-preScript MarkNonEECode.java "$data/retail_exclusions.csv" \
		-preScript ImportSnr2Symbols.java "$data/retail_snr2_symbols.csv" "$data/retail_snr2_relocs.csv" \
		-postScript ImportSnr2Symbols.java "$data/retail_snr2_symbols.csv" "$data/retail_snr2_relocs.csv" \
		-postScript MarkNonEECode.java "$data/retail_exclusions.csv" \
		-postScript CreateMissingFunctions.java \
		-postScript ExportAnalysis.java "$out" \
		-postScript ExportNamingInputs.java "$out" \
		-log "$out/ghidra.log" -scriptlog "$out/script.log"
	;;
apply)
	"${headless[@]}" -process "$(basename "$elf")" -noanalysis \
		-scriptPath "$repo/tools/ghidra" \
		-postScript ApplyNames.java "$data/retail_names.csv" \
		-postScript ExportAnalysis.java "$out/named" \
		-postScript ExportNamingInputs.java "$out/named" \
		-log "$out/ghidra_apply.log" -scriptlog "$out/script_apply.log"
	;;
*)
	echo "usage: $0 analyze|apply" >&2
	exit 2
	;;
esac
