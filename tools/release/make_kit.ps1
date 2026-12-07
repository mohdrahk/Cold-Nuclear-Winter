# Builds the release kit: coldwinter.exe, assets/ (empty), and compiler/ holding everything
# the first start needs (llvm-mingw subset, PS2Recomp, ninja, embeddable Python, headers,
# config). Optionally zips it. The host links netgame.rel itself (src/host/netgame_link.cpp)
# and passes the linked ELF as the builder's second argument; Python is only for the VU tools.
#
#   powershell -ExecutionPolicy Bypass -File tools\release\make_kit.ps1 -Out build\kit [-Zip build\ColdWinter.zip]
#
# Run tools\mingw with CW_GAME_DLL=ON and no VU recordings first (coldwinter.exe, see
# docs/RELEASE.md) and build the recompiler with tools\release\build_recomp.cmd (static runtime).
param(
    [string]$Out = "build\kit",
    [string]$HostExe = "build\mingw\clang-pgs\coldwinter.exe",
    [string]$Recomp = "$env:TEMP\cwrc\ps2xRecomp\ps2_recomp.exe",
    [string]$Toolchain = "build\toolchain\llvm-mingw-20261020-ucrt-x86_64",
    [string]$Ninja = "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe",
    [string]$PythonZip = "build\toolchain\python-embed.zip",
    [string]$Zip = ""
)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
function Abs([string]$p) { if ([IO.Path]::IsPathRooted($p)) { return $p } return (Join-Path $root $p) }
$out = Abs $Out

# Two mistakes a kit must not ship. The 0.1.1 exe was built with recorded VU programs, which are
# game microcode: refuse a host whose CMake cache compiled recordings in. And a recompiler built
# with the DLL C++ runtime (/MD) needs the Visual C++ Redistributable, which a clean Windows lacks.
$hostCache = Join-Path (Split-Path (Abs $HostExe) -Parent) "CMakeCache.txt"
if (-not (Test-Path $hostCache)) { throw "no CMakeCache.txt beside ${HostExe}, so how it was built cannot be checked" }
$profiles = Select-String -Path $hostCache -Pattern '^PS2X_VU_PROGRAM_PROFILES:[A-Z]*=(.+)$' | Select-Object -First 1
if ($profiles) { throw "$HostExe was built with VU recordings ($($profiles.Matches[0].Groups[1].Value)); rebuild with -DCW_VU_PROGRAMS= set to a missing folder and -DPS2X_VU_PROGRAM_PROFILES=" }
$recompText = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes((Abs $Recomp)))
foreach ($dll in 'MSVCP140', 'VCRUNTIME140') {
    if ($recompText.IndexOf("$dll.dll", [StringComparison]::OrdinalIgnoreCase) -ge 0) {
        throw "$Recomp imports $dll.dll; build it with tools\release\build_recomp.cmd (static runtime)"
    }
}

Remove-Item -Recurse -Force $out -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $out, "$out\assets", "$out\compiler" | Out-Null
# Empty folders do not survive zipping; the placeholder keeps assets/ in the release.
Set-Content "$out\assets\PUT THE ISO HERE.txt" -Encoding ASCII `
    -Value "Drop the Cold Winter (USA) ISO in this folder, or an extracted disc here."

Copy-Item (Abs $HostExe) "$out\coldwinter.exe"
Copy-Item (Abs $Recomp) "$out\compiler\ps2_recomp.exe"
Copy-Item (Abs $Ninja) "$out\compiler\ninja.exe"
Copy-Item (Join-Path $root "tools\windows\first_start.ps1") "$out\compiler\first_start.ps1"
New-Item -ItemType Directory -Force "$out\compiler\config" | Out-Null
Copy-Item (Join-Path $root "config\coldwinter.toml"), (Join-Path $root "config\coldwinter_functions.csv"),
          (Join-Path $root "config\runtime_exports.def") "$out\compiler\config"
Copy-Item (Join-Path $root "src\game") "$out\compiler\src\game" -Recurse
# The VU program manifest and its tools: first start compiles the VU programs from the ELF.
Copy-Item (Join-Path $root "tools\vu") "$out\compiler\tools\vu" -Recurse
New-Item -ItemType Directory -Force "$out\compiler\include" | Out-Null
# The runtime headers live in the PS2Recomp checkout, not in the toolchain.
Copy-Item (Join-Path $root "refs\PS2Recomp\ps2xRuntime\include") "$out\compiler\include\ps2xRuntime\include" -Recurse
Copy-Item (Join-Path $root "refs\PS2Recomp\ps2xIOP\include") "$out\compiler\include\ps2xIOP\include" -Recurse
Copy-Item (Join-Path $root "refs\PS2Recomp\ps2xRuntime\src\lib") "$out\compiler\include\ps2xRuntime\src\lib" -Recurse
Expand-Archive -LiteralPath (Abs $PythonZip) -DestinationPath "$out\compiler\python" -Force

# The toolchain subset clang needs: the drivers and their DLLs, the target cfg files, the
# builtin/libc++ headers and the MinGW sysroot's libraries.
$tc = Abs $Toolchain
$bin = "$out\compiler\toolchain\bin"
New-Item -ItemType Directory -Force $bin, "$out\compiler\toolchain\lib\clang", "$out\compiler\toolchain\x86_64-w64-mingw32" | Out-Null
foreach ($f in 'x86_64-w64-mingw32-clang++.exe', 'clang-23.exe', 'ld.lld.exe', 'llvm-dlltool.exe',
               'libLLVM-23.dll', 'libclang-cpp.dll', 'libc++.dll', 'libunwind.dll', 'libwinpthread-1.dll',
               'LICENSE.TXT') {
    $p = Join-Path "$tc\bin" $f
    if (Test-Path $p) { Copy-Item $p $bin }
}
Copy-Item "$tc\bin\*.cfg" $bin
Copy-Item "$tc\include" "$out\compiler\toolchain\include" -Recurse
Copy-Item "$tc\lib\clang\23" "$out\compiler\toolchain\lib\clang\23" -Recurse
Copy-Item "$tc\x86_64-w64-mingw32\lib" "$out\compiler\toolchain\x86_64-w64-mingw32\lib" -Recurse
Copy-Item "$tc\x86_64-w64-mingw32\share" "$out\compiler\toolchain\x86_64-w64-mingw32\share" -Recurse -ErrorAction SilentlyContinue

$recompHash = (Get-FileHash (Abs $Recomp) -Algorithm SHA256).Hash
$cfgHash = (Get-FileHash (Join-Path $root "config\coldwinter.toml") -Algorithm SHA256).Hash
# game.dll is built from more than the recompiler and the config: the runtime headers, src/game,
# the VU tools and the export list in compiler/ too, and a release whose runtime changed a header
# must not run an installed game.dll built against the old one. Their hash joins the recompiler
# version (the host only compares the values), so an update that changes any of them rebuilds.
$inputDir = (Resolve-Path "$out\compiler").Path
$lines = Get-ChildItem "$inputDir\include", "$inputDir\src", "$inputDir\tools", "$inputDir\config" -Recurse -File |
    ForEach-Object { $_.FullName.Substring($inputDir.Length + 1).Replace('\', '/') + " " + (Get-FileHash $_.FullName -Algorithm SHA256).Hash }
$sorted = [string[]]$lines
[Array]::Sort($sorted, [StringComparer]::Ordinal)
$sha = [Security.Cryptography.SHA256]::Create()
$inputsHash = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes(($sorted -join "`n")))).Replace("-", "")
@("recompiler_version=ps2_recomp-$recompHash-inputs-$inputsHash", "config_version=$cfgHash") |
    Set-Content "$out\compiler\stamp.txt" -Encoding ASCII
# The version the updater compares against release tags: the one compiled into the exe
# (CW_VERSION in src/host/updater.h), so VERSION.txt and --version cannot disagree.
$versionLine = Select-String -Path (Join-Path $root "src\host\updater.h") -Pattern '^#define CW_VERSION "([0-9.]+)"' |
    Select-Object -First 1
if (-not $versionLine) { throw "CW_VERSION not found in src\host\updater.h" }
$version = $versionLine.Matches[0].Groups[1].Value
Set-Content "$out\VERSION.txt" -Value "Cold Winter PC port $version" -Encoding ASCII
$cmd = @(
    '@echo off',
    'powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0first_start.ps1" -Base "%~dp0." -IncludeRoot include -LinkedElf "%~2" -Elf "%~1" -ReleaseDir "%~3" -NoHostCopy -OutDir "%TEMP%\cw-firststart" -CompilerDir toolchain\bin -Recomp ps2_recomp.exe -Ninja ninja.exe -Python python\python.exe'
) -join "`r`n"
Set-Content "$out\compiler\first_start.cmd" -Value $cmd -Encoding ASCII

$compilerMB = [int](((Get-ChildItem "$out\compiler" -Recurse -File | Measure-Object Length -Sum).Sum) / 1MB)
"kit: $out, compiler $compilerMB MB"
if ($Zip) {
    $zipPath = Abs $Zip
    Remove-Item $zipPath -ErrorAction SilentlyContinue
    Compress-Archive -Path "$out\*" -DestinationPath $zipPath -CompressionLevel Optimal
    "zip: $zipPath, $([int]((Get-Item $zipPath).Length / 1MB)) MB"
    # The updater installs only a zip whose SHA-256 SHA256SUMS lists (sha256sum format, LF), so
    # SHA256SUMS goes up beside it. The updater looks for the name ColdWinter.zip.
    $zipName = Split-Path $zipPath -Leaf
    $zipHash = (Get-FileHash $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $sumsPath = Join-Path (Split-Path $zipPath -Parent) "SHA256SUMS"
    [IO.File]::WriteAllText($sumsPath, "$zipHash  $zipName`n", (New-Object Text.ASCIIEncoding))
    "sums: $sumsPath ($zipHash  $zipName)"
}
