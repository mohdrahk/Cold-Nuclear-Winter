# cw-gs: PCSX2's GS as a DLL

`cw-gs.dll` is PCSX2's GS (the PS2 graphics chip, drawn by the video card) packed as a
Windows DLL for the Cold Winter PC port. The game sends it everything the PS2 GS received
(GIF packets and the display registers at each vsync), and PCSX2's hardware renderer draws
it inside the game's window with DirectX 11, DirectX 12 or Vulkan. It is modelled on Shadow
of Rome's `sor-gs` (Korvonordico/shadow-of-rome-recompiled, GPL-3.0).

The DLL exports only plain C functions, so the game side never shares a C++ type with
PCSX2's build:

```
int  cwgs_open(void* parent, float upscale, int renderer); // 0 auto, 1 DX11, 2 DX12, 3 Vulkan, 4 OpenGL, 5 software
void* cwgs_regs();                 // the 0x2000-byte privileged register block
void cwgs_gif(const void* data, unsigned int qwc);
void cwgs_vsync(unsigned int field);
long long cwgs_pace(unsigned int game_us);
void cwgs_wide(int on);
void cwgs_snapshot(const char* path);
void cwgs_close();
```

## What is in this folder

| File | What it is |
| --- | --- |
| `CwGS.cpp` | The DLL. Reuses PCSX2's own `pcsx2-gsrunner/Main.cpp` for the host stubs. |
| `CMakeLists.txt` | The `cw-gs` shared-library target. |
| `cw-gs-in-pcsx2.patch` | Adds `add_subdirectory(cw-gs)` to PCSX2 and gives `GSTextureReplacements` a `CWGS_SERIAL` fallback. |
| `build-deps-cw.bat` | Builds PCSX2's Windows dependencies into `build\pcsx2-gs\deps`. Based on Shadow of Rome's `build-deps-sor.bat`. |
| `test/CwGsTest.cpp` | The 30-line load / open / close test from package G0. |

## Tested with (2026-11-07, this PC)

- Windows 11, Visual Studio Community 2026 18.11.3 (MSVC 14.51.36231, Windows SDK 10.0.26100)
- clang-cl 22.1.3, from `VC\Tools\Llvm\x64\bin` (the VS Installer's "C++ Clang Compiler for Windows")
- CMake 4.4.4, Ninja 1.13.2, Git 2.54.0, 7-Zip 26.01
- PCSX2 at `1ccd6a8dc3574771c138849039d71951a3a1c175`
- Python 3.14 (HarfBuzz, Shaderc and SPIRV-Tools configure with it)

## Build

All commands are `cmd.exe`. Steps 3 and 4 must run in an **x64 Native Tools Command Prompt
for VS 2026**, so `clang-cl`, `cl` and `dumpbin` are on `PATH`. Set the worktree root first:

```
set WT=%USERPROFILE%\Dev\cold-winter-recomp\build\wt-pcsx2-gs
```

### 1. PCSX2 at the pinned commit

```
if not exist "%WT%\refs" mkdir "%WT%\refs"
git init "%WT%\refs\pcsx2-gs"
git -C "%WT%\refs\pcsx2-gs" remote add origin https://github.com/PCSX2/pcsx2.git
git -C "%WT%\refs\pcsx2-gs" fetch --depth 1 origin 1ccd6a8dc3574771c138849039d71951a3a1c175
git -C "%WT%\refs\pcsx2-gs" checkout --detach FETCH_HEAD
```

### 2. Dependencies (about 20 to 30 minutes, about 200 MB of downloads)

The script runs `vcvars64.bat` itself, so any `cmd.exe` works. It keeps compiler temporaries
inside `build\pcsx2-gs\tmp` because this worktree carries the Low integrity label.

```
copy /Y "%WT%\src\gs-dll\build-deps-cw.bat" "%WT%\refs\pcsx2-gs\.github\workflows\scripts\windows\"
set CWGS_DEPS_ROOT=%WT%\build\pcsx2-gs
"%WT%\refs\pcsx2-gs\.github\workflows\scripts\windows\build-deps-cw.bat"
```

It ends with `Exiting with success.` and installs into
`build\pcsx2-gs\deps\{bin,lib,include,cmake}`.

### 3. The DLL

```
git -C "%WT%\refs\pcsx2-gs" apply "%WT%\src\gs-dll\cw-gs-in-pcsx2.patch"
if not exist "%WT%\refs\pcsx2-gs\cw-gs" mkdir "%WT%\refs\pcsx2-gs\cw-gs"
copy /Y "%WT%\src\gs-dll\CwGS.cpp" "%WT%\refs\pcsx2-gs\cw-gs\"
copy /Y "%WT%\src\gs-dll\CMakeLists.txt" "%WT%\refs\pcsx2-gs\cw-gs\"
if not exist "%WT%\build\pcsx2-gs\tmp" mkdir "%WT%\build\pcsx2-gs\tmp"
set TMP=%WT%\build\pcsx2-gs\tmp
set TEMP=%TMP%
cmake -S "%WT%\refs\pcsx2-gs" -B "%WT%\build\pcsx2-gs\build" -G Ninja ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl ^
  -DCMAKE_PREFIX_PATH="%WT%\build\pcsx2-gs\deps" ^
  -DENABLE_QT_UI=OFF -DENABLE_TESTS=OFF -DDISABLE_ADVANCE_SIMD=ON
cmake --build "%WT%\build\pcsx2-gs\build" --target cw-gs --parallel
```

If the `git apply` line reports that the patch is already applied, skip it.

The result is `build\pcsx2-gs\build\cw-gs\cw-gs.dll` (10,274,816 bytes here). It exports
`cwgs_open`, `cwgs_regs`, `cwgs_gif`, `cwgs_vsync`, `cwgs_pace`, `cwgs_wide`,
`cwgs_snapshot` and `cwgs_close`.

### 4. The test

```
set TDIR=%WT%\build\pcsx2-gs\test
if not exist "%TDIR%\D3D12" mkdir "%TDIR%\D3D12"
copy /Y "%WT%\build\pcsx2-gs\build\cw-gs\cw-gs.dll" "%TDIR%\"
copy /Y "%WT%\build\pcsx2-gs\deps\bin\*.dll" "%TDIR%\"
if exist "%WT%\build\pcsx2-gs\deps\bin\D3D12\D3D12Core.dll" copy /Y "%WT%\build\pcsx2-gs\deps\bin\D3D12\D3D12Core.dll" "%TDIR%\D3D12\"
if not exist "%TDIR%\resources" xcopy /E /I /Y "%WT%\refs\pcsx2-gs\bin\resources" "%TDIR%\resources"
cd /d "%TDIR%"
clang-cl /nologo /std:c++17 /EHsc /Fe:CwGsTest.exe "%WT%\src\gs-dll\test\CwGsTest.cpp" user32.lib
CwGsTest.exe
```

A window appears for about two seconds. The expected output is:

```
cwgs_open -> 1
cwgs_close done
```

Exit code 0. `CWGS_OSD=1` shows PCSX2's statistics in the window, `CWGS_LOG=1` writes
PCSX2's messages to `gpu-data\logs\cw-gs.log` beside the exe, and `CWGS_VSYNC=1` /
`CWGS_PACING=1` enable the pacing paths.

## Files needed beside coldwinter.exe

From `build\pcsx2-gs\deps\bin`, copy every DLL (the test above uses this exact set):

- SDL3.dll
- freetype.dll, harfbuzz.dll, harfbuzz-raster.dll, harfbuzz-subset.dll, harfbuzz-vector.dll
- jpeg62.dll, libpng16.dll, libwebp.dll, libwebpdecoder.dll, libwebpdemux.dll,
  libwebpmux.dll, libsharpyuv.dll
- lz4.dll, z.dll, zstd.dll
- plutovg.dll, plutosvg.dll, ryml.dll
- shaderc_shared.dll (Vulkan), dxcompiler.dll (DirectX 12)
- avcodec-63.dll, avformat-63.dll, avutil-61.dll, swresample-7.dll, swscale-10.dll,
  turbojpeg.dll (PCSX2's movie/capture side; unused until capture starts)

For DirectX 12 also copy `deps\bin\D3D12\D3D12Core.dll` into a `D3D12` folder beside the exe.
The Microsoft Visual C++ 2015-2022 Redistributable (x64) supplies `MSVCP140.dll`,
`VCRUNTIME140.dll` and `VCRUNTIME140_1.dll`.

Copy PCSX2's `resources` folder (from `refs\pcsx2-gs\bin\resources`) next to the exe. The
DLL needs at least `resources\shaders` and `resources\fonts`; it writes its shader cache and
log under `gpu-data\` beside the exe, never in the user's Documents.

## Differences from Shadow of Rome's build script

Four environment fixes were needed on this PC, all in `build-deps-cw.bat`:

1. `TMP`/`TEMP` point inside `build\pcsx2-gs`. The worktree has the Low integrity label, so
   MSVC cannot write to the normal `%TEMP%`; without this, `cl` fails with
   `D8050: failed to get command line into debug records`.
2. libjpeg-turbo is configured with `-DWITH_SIMD=0`. CMake 4.4 rejects
   `MSVC_RUNTIME_LIBRARY` for the ASM_NASM assembler; the GS DLL does not need JPEG SIMD.
3. HarfBuzz's and RapidYAML's archives contain symbolic links. 7-Zip needs Developer Mode
   to recreate them, so those two are extracted with `Expand-Archive`, which writes the
   links as ordinary files.
4. GNU make and FFmpeg are built here: make comes from ezwinports, FFmpeg is a minimal
   9.0.1 with only avcodec, avformat, avutil, swresample and swscale. FFmpeg's dependency
   files are skipped (`CCDEP=true` and friends) because native make plus Git's awk mangles
   the generated awk program.

The Cold Winter DLL also drops Shadow of Rome's game-specific parts: the half-pixel offset
and native-scaling hacks (PCSX2's `SLUS-20845` GameIndex entry only sets `vuClampMode`), the
widescreen-by-game-state environment variable (the runtime calls `cwgs_wide` instead) and the
sharpness settings.

## Licence

`CwGS.cpp` and `CMakeLists.txt` are GPL-3.0, like PCSX2 and Shadow of Rome's `sor-gs`.
The patch to PCSX2 is GPL-3.0. `build-deps-cw.bat` is derived from Shadow of Rome's
`build-deps-sor.bat` (GPL-3.0), itself derived from PCSX2's build scripts. Credits belong in
`THIRD_PARTY_NOTICES.md`.
