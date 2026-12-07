# Cold Nuclear Winter

The Cold Winter PC port: a native Windows build of Cold Winter (PS2, 2005) made by statically
recompiling the game's own executable. This repository holds the release builds (Releases) and
their source (this tree).

**No game code or data is here, in the source or in the releases.** You need your own copy of
the game, the USA disc (SLUS-20845), as an ISO or an extracted folder. The first start builds the
game code on your PC from your own disc.

## Playing

Download `ColdWinter.zip` from the latest release, unzip it anywhere writable, put your ISO in
the `assets` folder and run `coldwinter.exe`. Each release's notes list what changed and what
is known not to work yet. The game checks this repository's releases for updates
(`coldwinter.exe --update-check`); updates keep your saves, settings and `assets` folder.

## Source

Licence: GPL-3.0 (LICENSE), because it builds on PS2Recomp (https://github.com/ran-j/PS2Recomp).
Other components and their licences: THIRD_PARTY_NOTICES.md. This tree is the source of
everything in the release zip 0.3.0 (snapshot of commit `cf5f695a1cc4b7ac1a9acb66910f5ee2df80409e`; each release has a
matching `source-v<version>` tag here).

### Layout

- `src/host`: the executable (settings, first start, the F10 overlay, the updater, the hooks).
- `src/game`, `config`: what the first start feeds the recompiler (stubs, function list,
  recompiler configuration).
- `tools/ps2recomp`: PS2Recomp's pinned upstream commit and the patches applied to it.
- `tools/release`: the release build (`build_recomp.cmd`, `make_kit.ps1`) and this export.
- `tools/mingw`, `tools/windows`: the host's CMake project and the first-start script.
- `src/cwreplay`, `src/cwasset`: the native renderer (in progress).
- `tests`: settings, overlay, update logic and the updater end to end.

### Building the release

1. PS2Recomp: clone it at the commit in `tools/ps2recomp` into `refs/PS2Recomp` and apply the
   patches in `tools/ps2recomp/patches` in order (`tools/ps2recomp/setup.sh` does both).
2. The recompiler with the static runtime: `tools\release\build_recomp.cmd` (MSVC).
3. The host with llvm-mingw (x86_64, UCRT):
   ```
   cmake -S tools/mingw -B build/host -G Ninja -DCMAKE_BUILD_TYPE=Release
         -DCMAKE_C_COMPILER=<llvm-mingw>/bin/x86_64-w64-mingw32-clang.exe
         -DCMAKE_CXX_COMPILER=<llvm-mingw>/bin/x86_64-w64-mingw32-clang++.exe
         -DCMAKE_C_FLAGS=-march=x86-64-v2 -DCMAKE_CXX_FLAGS=-march=x86-64-v2
         -DCW_GAME_DLL=ON -DPS2X_GS_BACKEND=PARALLEL_GS
         -DCW_VU_PROGRAMS=<a folder that does not exist> -DPS2X_VU_PROGRAM_PROFILES=
   ninja -C build/host coldwinter
   ```
4. The kit and zip: `tools\release\make_kit.ps1 -Out build\kit -Zip build\ColdWinter.zip
   -HostExe build\host\coldwinter.exe` (it needs the llvm-mingw tree in `build\toolchain`, the
   embeddable Python zip and ninja).
