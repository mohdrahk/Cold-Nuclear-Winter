#!/usr/bin/env bash
# Build and install ghidra-emotionengine-reloaded (R5900 / PS2 support) for a
# Ghidra release that the extension has no prebuilt zip for, without Gradle.
#
# Ghidra 12.2 needs Gradle 9.1+ for buildExtension, and downloads.gradle.org is
# not reachable from the cloud sessions, so this compiles the Java sources with
# javac against the Ghidra jars and the SLEIGH spec with Ghidra's own compiler.
# The extension's STABS analyzer also wants a stdump binary in os/; Cold Winter
# has no .mdebug section, so it is not fetched.
#
# Usage: build_ee_extension.sh <ghidra_install_dir> <extension_source_dir>
# Example source: git clone --depth 1 --branch v2.1.38 \
#     https://github.com/chaoticgd/ghidra-emotionengine-reloaded
set -euo pipefail

ghidra="${1:?ghidra install dir}"
src="${2:?extension source dir}"
: "${JAVA_HOME:?set JAVA_HOME to a JDK matching Ghidra (25 for 12.2)}"

name=ghidra-emotionengine-reloaded
version="$(sed -n 's/^application.version=//p' "$ghidra/Ghidra/application.properties")"
release="$(sed -n 's/^application.java.compiler=//p' "$ghidra/Ghidra/application.properties")"
dest="$ghidra/Ghidra/Extensions/$name"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

cp="$(find "$ghidra/Ghidra/Framework" "$ghidra/Ghidra/Features" "$ghidra/Ghidra/Debug" \
	"$ghidra/Ghidra/Processors" -name '*.jar' | tr '\n' ':')"
mkdir -p "$work/classes"
"$JAVA_HOME/bin/javac" --release "$release" -nowarn -encoding UTF-8 -cp "$cp" \
	-d "$work/classes" $(find "$src/src/main/java" -name '*.java')

rm -rf "$dest"
mkdir -p "$dest/lib"
"$JAVA_HOME/bin/jar" cf "$dest/lib/$name.jar" -C "$work/classes" .
cp -r "$src/data" "$src/ghidra_scripts" "$src/os" "$src/Module.manifest" "$src/LICENSE" \
	"$src/README.md" "$dest/"
sed -e "s/@extname@/$name/" -e "s/@extversion@/$version/" \
	"$src/extension.properties" > "$dest/extension.properties"
"$ghidra/support/sleigh" "$dest/data/languages/r5900.slaspec"
echo "source commit $(git -C "$src" rev-parse HEAD 2>/dev/null || echo unknown)" \
	> "$dest/BUILD_INFO.txt"
echo "installed $name for Ghidra $version into $dest"
