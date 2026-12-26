# First-start build, end to end, on this PC: link netgame.rel, recompile the player's ELF,
# compile the generated C++ with the bundled llvm-mingw clang in unity batches, make the
# import library, link game.dll, and lay out the release folder. No CMake at run time.
#
#   powershell -ExecutionPolicy Bypass -File tools\windows\first_start.ps1 -Disc "<extracted disc folder>"
#
# -Disc is the extracted disc folder (with SLUS_208.45) for now; ISO extraction is done by
# the host, not here. Output: build/firststart/release (coldwinter.exe, game.dll, toml).
# -LinkedElf is the ELF already linked with NETGAME.REL: the release host links it in C++
# (src/host/netgame_link.cpp) and passes it here, so the Python linker does not run. (PowerShell
# names are case-insensitive, so it cannot be called -Linked: $linked is the work copy below.)
param(
    [string]$Disc = "",
    [string]$Elf = "",
    [string]$LinkedElf = "",
    [string]$Base = "",
    [string]$IncludeRoot = "",
    [string]$OutDir = "build\firststart",
    [string]$ReleaseDir = "",
    [switch]$NoHostCopy,
    [string]$CompilerDir = "build\toolchain\llvm-mingw-20261020-ucrt-x86_64\bin",
    [string]$Recomp = "build\win\recomp\ps2xRecomp\ps2_recomp.exe",
    [string]$Python = "$env:LOCALAPPDATA\Programs\Python\Python312\python.exe",
    # [string]$Ninja = "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe",
    [string]$Ninja = "",
    [int]$Jobs = 8,
    [int]$Batch = 64
)
$ErrorActionPreference = "Stop"
# Dev layout: the repo root. Release layout: -Base points at the compiler/ folder, whose
# config/, include/, src/game/ and tools/ mirror the repo's.
$Base = $Base.TrimEnd('\')
$root = if ($Base) { (Resolve-Path $Base).Path } else { (Resolve-Path "$PSScriptRoot\..\..").Path }
# Resolve Ninja executable (bundled next to this script)
$Ninja = Join-Path $PSScriptRoot "ninja.exe"
if (-not (Test-Path $Ninja -PathType Leaf)) { throw "Ninja executable not found: $Ninja" }
# The recompiler resolves the config's relative paths against its working directory; run from
# the root so `config/coldwinter_functions.csv` is found even when the caller is elsewhere.
Set-Location $root
function Abs([string]$p) { if ([IO.Path]::IsPathRooted($p)) { return $p } return (Join-Path $root $p) }
if ($Disc) { $disc = (Resolve-Path $Disc).Path } else { $disc = "" }
$out = Abs $OutDir
$release = if ($ReleaseDir) { Abs $ReleaseDir } else { Join-Path $out "release" }
$gen = Join-Path $out "recomp"
$elf = if ($Elf) { (Resolve-Path $Elf).Path } else { Join-Path $disc "SLUS_208.45" }
if (-not (Test-Path $elf)) { throw "no ELF at $elf" }
if (-not $Disc -and -not $Elf) { throw "pass -Disc or -Elf" }
if (-not $Disc -and -not $LinkedElf) { throw "pass -Disc (Python links netgame.rel) or -LinkedElf" }
$linkedInput = if ($LinkedElf) { (Resolve-Path $LinkedElf).Path } else { "" }
$compilerDirAbs = Abs $CompilerDir
foreach ($p in $compilerDirAbs, (Abs $Recomp), (Abs $Ninja)) {
    if (-not (Test-Path $p)) { throw "missing $p" }
}
$clang = Join-Path $compilerDirAbs "x86_64-w64-mingw32-clang++.exe"
$dlltool = Join-Path $compilerDirAbs "llvm-dlltool.exe"
if (Test-Path $out) { Remove-Item -Recurse -Force $out }
New-Item -ItemType Directory -Force $out, $release | Out-Null
$sw = [Diagnostics.Stopwatch]::StartNew()
function Stage($name) { Write-Host ("[{0,6:N1} s] {1}" -f $sw.Elapsed.TotalSeconds, $name) }

# 1. Link netgame.rel into the ELF (the game's own loader would do this at run time).
$linked = Join-Path $out "SLUS_208.45.linked"
if ($linkedInput) {
    Copy-Item $linkedInput $linked
} else {
    & $Python -I (Join-Path $root "tools\netgame\link_netgame.py") $elf --disc $disc --base 0x00800000 -o $linked
    if ($LASTEXITCODE -ne 0) { throw "link_netgame failed" }
}
Stage "netgame linked"

# 2. Recompile with the committed config, rewritten to this work folder.
$cfgText = Get-Content (Join-Path $root "config\coldwinter.toml") -Raw
$cfgText = $cfgText -replace '(?m)^input = ".*"', ('input = "' + ($linked -replace '\\', '/') + '"')
$cfgText = $cfgText -replace '(?m)^output = ".*"', ('output = "' + ($gen -replace '\\', '/') + '"')
$cfg = Join-Path $out "coldwinter.toml"
Set-Content -Path $cfg -Value $cfgText -Encoding ASCII
& (Abs $Recomp) $cfg | Out-Null
if ($LASTEXITCODE -ne 0) { throw "ps2_recomp failed" }
# The 5 MB function keeps its own object; its name depends on the map, so take the largest.
$allCpp = Get-ChildItem $gen -Filter *.cpp
$hugeFile = $allCpp | Where-Object Name -ne "register_functions.cpp" | Sort-Object Length -Descending | Select-Object -First 1
$cpp = $allCpp | Where-Object { $_.FullName -ne $hugeFile.FullName -and $_.Name -ne "register_functions.cpp" }
$huge = $hugeFile.FullName
Stage ("recompiled: {0} cpp files, largest {1} ({2:N1} MB)" -f $allCpp.Count, $hugeFile.Name, ($hugeFile.Length / 1MB))

# 3. Unity batches and build.ninja.
$baseInclude = if ($IncludeRoot) { Join-Path $root $IncludeRoot } else { Join-Path $root "refs\PS2Recomp" }
$inc = @(
    (Join-Path $gen ""),
    (Join-Path $baseInclude "ps2xRuntime\include"),
    (Join-Path $baseInclude "ps2xIOP\include"),
    (Join-Path $baseInclude "ps2xRuntime\src\lib"),
    (Join-Path $baseInclude "ps2xRuntime\src\lib\Kernel")
) | ForEach-Object { $_.TrimEnd('\') -replace '\\', '/' }
$incFlags = ($inc | ForEach-Object { '-I"' + $_ + '"'}) -join " "
$objDir = Join-Path $out "obj"
New-Item -ItemType Directory -Force $objDir | Out-Null
$ninjaLines = @(
    'ninja_required_version = 1.5',
    "cxx = `"$($clang -replace '\\','/')`"",
    "flags = -std=c++20 -O2 -w -march=x86-64-v2 $incFlags",
    'rule cc',
    '  command = $cxx $flags $extra -c $in -o $out',
    'rule link',
    '  command = $cxx -shared -o $out $in $libs -static -Wl,--export-all-symbols -Wl,--stack,33554432'
)
$objects = @()
$batchIndex = 0
for ($i = 0; $i -lt $cpp.Count; $i += $Batch) {
    $chunk = $cpp[$i..([Math]::Min($i + $Batch - 1, $cpp.Count - 1))]
    $unity = Join-Path $out ("unity_{0:d4}.cxx" -f $batchIndex)
    $chunk | ForEach-Object { '#include "' + ($_.FullName -replace '\\','/') + '"' } | Set-Content $unity -Encoding ASCII
    # Ninja runs with the work folder as its directory; relative paths avoid the drive-letter
    # colon, which ninja would read as the end of the output list.
    $ninjaLines += ("build obj/unity_{0:d4}.obj: cc unity_{0:d4}.cxx" -f $batchIndex)
    $objects += ("obj/unity_{0:d4}.obj" -f $batchIndex)
    $batchIndex++
}
$ninjaLines += "build obj/FUN_002d3648.obj: cc recomp/$($hugeFile.Name)"
$ninjaLines += "  extra = -O1"
$objects += "obj/FUN_002d3648.obj"
$ninjaLines += "build obj/register_functions.obj: cc recomp/register_functions.cpp"
$ninjaLines += "  extra = -O0"
$objects += "obj/register_functions.obj"
# The stubs are copied into the work folder: the ninja file only uses relative paths.
$stubDir = Join-Path $out "src\game"
New-Item -ItemType Directory -Force $stubDir | Out-Null
foreach ($stub in (Get-ChildItem (Join-Path $root "src\game") -Filter *.cpp)) {
    Copy-Item $stub.FullName (Join-Path $stubDir $stub.Name) -Force
    $ninjaLines += "build obj/$($stub.BaseName).obj: cc src/game/$($stub.Name)"
    $objects += "obj/$($stub.BaseName).obj"
}
# VU programs: rebuild the microcode images from the player's ELF with the committed manifest
# (no game data in it), compile them to C++ and link them into game.dll, whose cw_vu_entries
# table the host hands to the runtime. Without them every VU program runs interpreted.
$manifest = Join-Path $root "tools\vu\vu_programs.manifest"
if (Test-Path $manifest) {
    $vuRoot = Join-Path $out "vu-root"
    New-Item -ItemType Directory -Force $vuRoot | Out-Null
    Copy-Item $elf (Join-Path $vuRoot "SLUS_208.45")
    $vuProfile = Join-Path $out "vu-profile"
    & $Python -I (Join-Path $root "tools\vu\vu_program_manifest.py") expand --manifest $manifest --game-root $vuRoot --output $vuProfile
    if ($LASTEXITCODE -ne 0) { throw "vu_program_manifest expand failed" }
    $vuGen = Join-Path $out "vu"
    New-Item -ItemType Directory -Force $vuGen | Out-Null
    & $Python -I (Join-Path $root "tools\vu\compile_vu_programs.py") --output (Join-Path $vuGen "vu_programs.inc") --shards 8 --max-routine-pairs 256 $vuProfile
    if ($LASTEXITCODE -ne 0) { throw "compile_vu_programs failed" }
    Remove-Item -Recurse -Force $vuRoot
    @(
        '// The compiled VU programs of this game library; the host passes them to the runtime.',
        '#include "ps2_vu1_program.h"',
        '#include "vu_programs_extern.inc"',
        'namespace ps2_vu_program',
        '{',
        'extern "C" __declspec(dllexport) const Entry cw_vu_entries[] = {',
        '#include "vu_programs.inc"',
        '};',
        'extern "C" __declspec(dllexport) const unsigned cw_vu_entry_count = sizeof(cw_vu_entries) / sizeof(cw_vu_entries[0]);',
        '}'
    ) | Set-Content (Join-Path $vuGen "vu_table.cpp") -Encoding ASCII
    $vuInclude = (Join-Path $baseInclude "ps2xRuntime\src\lib\vu") -replace '\\', '/'
    foreach ($src in (Get-ChildItem $vuGen -Filter *.cpp)) {
        $ninjaLines += "build obj/vu_$($src.BaseName).obj: cc vu/$($src.Name)"
        $ninjaLines += "  extra = -I`"$vuInclude`" -Ivu -ffp-contract=off"
        $objects += "obj/vu_$($src.BaseName).obj"
    }
    Stage "VU programs compiled to C++"
}
$implib = Join-Path $out "libcoldwinter.dll.a"
& $dlltool -m i386:x86-64 -d (Join-Path $root "config\runtime_exports.def") -l $implib
if ($LASTEXITCODE -ne 0) { throw "llvm-dlltool failed" }
$dll = Join-Path $out "game.dll"
$objList = ($objects -join " ")
$ninjaLines += "build game.dll: link $objList"
$ninjaLines += "  libs = libcoldwinter.dll.a"
Set-Content (Join-Path $out "build.ninja") -Value $ninjaLines -Encoding ASCII
Stage ("ninja file: {0} unity batches" -f $batchIndex)

# 4. Compile and link.
# Ninja's "[n/m] ..." status lines become "[compile] n/m", which the host's progress window reads.
$ninjaLog = Join-Path $out "build.log"
& $Ninja -C $out -j $Jobs 2>&1 | ForEach-Object {
    $line = "$_"
    Add-Content -Path $ninjaLog -Value $line
    if ($line -match '^\[(\d+)/(\d+)\]') { Write-Host ("[compile] {0}/{1}" -f $Matches[1], $Matches[2]) }
    elseif ($line -notmatch '^\[') { Write-Host $line }
}
if ($LASTEXITCODE -ne 0) { throw "ninja failed" }
Stage "game.dll linked"

# 5. Release layout: the prebuilt host (dev only), the game, and the stamp.
Copy-Item $dll (Join-Path $release "game.dll")
# The runtime must load the linked image, not the retail ELF: the netgame code and data live
# at and above 0x800000. The host looks for game.elf beside the executable.
Copy-Item $linked (Join-Path $release "game.elf")
if (-not $NoHostCopy) {
    $hostExe = Abs "build\mingw\clang-pgs\coldwinter.exe"
    if (-not (Test-Path $hostExe)) { throw "no split host at $hostExe; build tools/mingw with CW_GAME_DLL=ON" }
    Copy-Item $hostExe (Join-Path $release "coldwinter.exe")
}
$hash = (Get-FileHash $elf -Algorithm SHA256).Hash.ToLower()
@(
    "elf_sha256=$hash",
    "recompiler_version=ps2_recomp-$(Get-FileHash (Abs $Recomp) -Algorithm SHA256 | Select-Object -ExpandProperty Hash)",
    "config_version=$(Get-FileHash (Join-Path $root 'config\coldwinter.toml') -Algorithm SHA256 | Select-Object -ExpandProperty Hash)"
) | Set-Content (Join-Path $release "game.stamp") -Encoding ASCII
Stage "release laid out"
$total = [int]((Get-ChildItem $out -Recurse -File | Measure-Object Length -Sum).Sum / 1MB)
$rel = [int]((Get-ChildItem $release -Recurse -File | Measure-Object Length -Sum).Sum / 1MB)
"{0}: done in {1:N1} s; work {2} MB, release {3} MB, game.dll {4:N1} MB" -f $out, $sw.Elapsed.TotalSeconds, $total, $rel, ((Get-Item (Join-Path $release 'game.dll')).Length / 1MB)
