@echo off
rem Builds the recompiler the release kit ships, ps2_recomp.exe, with MSVC and the static C++
rem runtime (/MT), so a player's PC needs no Visual C++ Redistributable to run the first start.
rem A /MD build imports MSVCP140.dll and VCRUNTIME140.dll, which a clean Windows does not have.
rem
rem   tools\release\build_recomp.cmd [PS2Recomp source] [build folder]
rem
rem libdwarf picks its own runtime, so it gets LIBDWARF_CRT=MT as well. The build folder defaults
rem to %TEMP%\cwrc because a toml11 submodule file path is too long under a deep worktree.
rem The source defaults to refs\PS2Recomp, patched by tools\ps2recomp\setup.sh (only its patch
rem step is needed on Windows); the output is <build folder>\ps2xRecomp\ps2_recomp.exe.
setlocal
set ROOT=%~dp0..\..
set SRC=%~1
if "%SRC%"=="" set SRC=%ROOT%\refs\PS2Recomp
set OUT=%~2
if "%OUT%"=="" set OUT=%TEMP%\cwrc
set VCVARS=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat
if not exist "%VCVARS%" (
    echo vcvars64.bat not found: %VCVARS%
    exit /b 1
)
call "%VCVARS%" >nul || exit /b 1
rem toml11's std::source_location writes its header paths into the exe, and the build folder is
rem under the user's profile, so the folder is trimmed from them (MSVC's /d1trimfile, read from
rem CL). Ninja does not see CL, hence --clean-first.
set CL=/d1trimfile:%OUT%\
cmake -S "%SRC%" -B "%OUT%" -G Ninja -DCMAKE_BUILD_TYPE=Release ^
    -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl ^
    -DCMAKE_POLICY_DEFAULT_CMP0091=NEW -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded ^
    -DPS2X_BUILD_RUNTIME=OFF -DPS2X_BUILD_ANALYZER=OFF -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF ^
    -DLIBDWARF_CRT=MT -DPS2X_ENABLE_SCCACHE=OFF || exit /b 1
cmake --build "%OUT%" --target ps2_recomp --clean-first || exit /b 1
echo recompiler: %OUT%\ps2xRecomp\ps2_recomp.exe
