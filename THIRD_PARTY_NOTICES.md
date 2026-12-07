# Third-party notices

This project is GPL-3.0 (see `LICENSE`). It uses the following third-party
work. None of their source files are copied into this repository; the
reference checkouts live in `refs/`, which is not committed.

## PS2Recomp

https://github.com/ran-j/PS2Recomp, GPL-3.0.

`tools/names/sce_sigscan.py` is a Python port of the SCE symbol matcher in
`ps2xAnalyzer/src/sce_symbol_scanner.cpp`. At run time it reads the symbol
database embedded in `ps2xAnalyzer/include/ps2recomp/sce_symbol_database_data.h`
(a snapshot of the sce-symbol-scanner database) from a `refs/PS2Recomp`
checkout.

`tools/ps2recomp/patches/` holds our changes to PS2Recomp's recompiler, as
patches against the commit pinned in `tools/ps2recomp/setup.sh`. They are
GPL-3.0 like the code they change. The game code is translated by PS2Recomp,
and `src/game/stubs.cpp` and `tools/recomp/link_check/main.cpp` include the
headers of its runtime (`ps2xRuntime/include`) and link against it.

## ghidra-emotionengine-reloaded

https://github.com/chaoticgd/ghidra-emotionengine-reloaded, Apache-2.0.

Built and installed into Ghidra by `tools/ghidra/build_ee_extension.sh`.
`tools/names/ns_sdk.py` reads the syscall names from its
`data/patterns/r5900_LE_patterns.xml` in a `refs/` checkout.

## librw

https://github.com/aap/librw, MIT. Copyright (c) 2014 aap.

Used as a reference for RenderWare plugin and chunk IDs (`src/rwbase.h`).
`tools/names/ns_rw.py` lists those ID values; no librw code is used.
## PCSX2

https://github.com/PCSX2/pcsx2, GPL-3.0+.

The SPU2 Gaussian interpolation coefficients in patch
`tools/ps2recomp/patches/0035-SPU2-Gaussian-interpolation-with-the-hardware-coeffi.patch`
(`spu2_gauss_table.h`) are derived from PCSX2's
`pcsx2/SPU2/interpolate_table.h`. The table generator is by Near, with credit to
nocash and Ryphecha. This project is GPL-3.0 as well.

The SPU2 reverb in patch
`tools/ps2recomp/patches/0048-SPU2-reverb-unit-with-IRQA-on-its-work-area.patch`
(`Spu2::reverb` in `iop_spu2.cpp`) follows PCSX2's `pcsx2/SPU2/Reverb.cpp`
(`V_Core::DoReverb`) and takes its 39-tap halfband filter coefficients from
`pcsx2/SPU2/ReverbResample.cpp`. PCSX2's reverb in turn follows the PS1
algorithm documented by nocash (psx-spx) and Dr. Hell.

## Shadow of Rome Recompiled

https://github.com/Korvonordico/shadow-of-rome-recompiled, GPL-3.0.

`src/gs-dll/CwGS.cpp` (cw-gs.dll) is modelled on its `sor-gs/SorGS.cpp`, and the runtime's
`gs_pcsx2_backend.cpp` (patch 0047) follows its `gs_pcsx2_mirror.cpp`: loading the DLL, the
GIF tag layout for register writes, and the BIOS SMODE1/SYNCV defaults.

## Burnout Dominator Reversed

GPL-3.0. Its PS2Recomp runtime overlay is applied by `tools/ps2recomp/setup.sh`.
`tools/vu/vu_program_manifest.py` and `tools/vu/compile_vu_programs.py` are copied
from its `tools/` folder unchanged (see `docs/VU_MANIFEST.md`).

## SPIRV-Cross

https://github.com/KhronosGroup/SPIRV-Cross, Apache-2.0. Copyright 2015-2021 Arm Limited
and 2016-2021 Robert Konrad (per file headers).

Compiled into `cwreplay.exe` and `cw-native.dll` on Windows from a `refs/SPIRV-Cross` checkout
(`tools/cwreplay/CMakeLists.txt`): its core and HLSL sources translate the native renderer's
shaders to HLSL for the Direct3D 12 fallback (`src/cwreplay/shader_d3d.cpp`). A release that
ships `cw-native.dll` must include SPIRV-Cross's `LICENSE` (the Apache License 2.0 text).
