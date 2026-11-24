# Builds build\win\coldwinter.exe with Visual Studio's MSVC, from generated code
# in build\win\data\recomp and refs\PS2Recomp as tools\ps2recomp\setup.sh left it.
#
#   powershell -ExecutionPolicy Bypass -File tools\windows\build.ps1 [target]
param([string]$Target = "coldwinter")
$ErrorActionPreference = "Stop"
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
$out = "$root\build\win\obj"
# paraLLEl-GS submodules hold paths past the Windows limit; for this build only.
$env:GIT_CONFIG_COUNT = "1"
$env:GIT_CONFIG_KEY_0 = "core.longpaths"
$env:GIT_CONFIG_VALUE_0 = "true"
$cmd = "call `"$vcvars`" >nul && set CC=cl&& set CXX=cl&& " +
       "cmake -S `"$root\tools\windows`" -B `"$out`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl && " +
       "cmake --build `"$out`" --target $Target"
cmd /c $cmd
if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
