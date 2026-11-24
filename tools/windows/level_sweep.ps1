# Package 3, step 1: boot each level with --start-level, play the scripted pad file, and write
# one report line per level (level file opened, pad reads a second after it, problems, exit).
#
#   powershell -ExecutionPolicy Bypass -File tools\windows\level_sweep.ps1 -Run <release folder> -Iso <iso> [-Seconds 120] [LEVEL ...]
#
# -Run is a folder with coldwinter.exe, game.dll, game.elf, coldwinter.toml, session.pad and a
# userdata folder to copy for each level. It must not carry the Low integrity label (see
# docs/HARNESS.md). A window opens for each level.
param(
    [Parameter(Mandatory)] [string]$Run,
    [Parameter(Mandatory)] [string]$Iso,
    [int]$Seconds = 120,
    [Parameter(ValueFromRemainingArguments)] [string[]]$Levels
)
# The game writes to stderr; Windows PowerShell would stop on that under "Stop".
$ErrorActionPreference = "Continue"
if (-not $Levels) {
    $Levels = 'PRBR','PRES','CARE','CAR2','CAR3','FHQ1','FHQA','FHQ2','BIO1','BIO2','BIO3','RIN1','RIN2','WIN1','WIN2','WIN3'
}
$logs = Join-Path $Run "sweep"
New-Item -ItemType Directory -Force $logs | Out-Null
$report = Join-Path $logs "report.txt"
"level  dff_open_s  reads_per_s  problems  exit" | Set-Content $report
foreach ($level in $Levels) {
    $data = Join-Path $logs "userdata-$level"
    Remove-Item -Recurse -Force $data -ErrorAction SilentlyContinue
    Copy-Item (Join-Path $Run "userdata") $data -Recurse
    $log = Join-Path $logs "$level.log"
    Push-Location $Run
    & (Join-Path $Run "coldwinter.exe") --disc $Iso --elf (Join-Path $Run "game.elf") --data $data `
        --pad-file (Join-Path $Run "session.pad") --start-level $level --seconds $Seconds 2>&1 | ForEach-Object { "$_" } | Set-Content $log -Encoding utf8
    $code = $LASTEXITCODE
    Pop-Location
    $lines = Get-Content $log
    $open = $null
    $lastTime = 0.0
    $reads = @()
    foreach ($line in $lines) {
        if ($null -eq $open -and $line -match "LEVELS\\PS2\\$level\.DFF") { $open = $lastTime }
        if ($line -match '\[pad\] port-0 read (\d+) at ([\d.]+) s') {
            $lastTime = [double]$Matches[2]
            if ($null -ne $open) { $reads += ,@([int]$Matches[1], [double]$Matches[2]) }
        }
    }
    $rate = "-"
    if ($reads.Count -ge 4) {
        # From 20 s after the level opened, past its load.
        $late = @($reads | Where-Object { $_[1] -ge $open + 20 })
        if ($late.Count -ge 2) {
            $rate = "{0:N1}" -f (($late[-1][0] - $late[0][0]) / ($late[-1][1] - $late[0][1]))
        }
    }
    $problems = @()
    foreach ($p in 'missing-target', 'cw_null_call', 'did not end', 'FATAL', 'Unhandled exception') {
        $n = @($lines | Where-Object { $_ -match [regex]::Escape($p) }).Count
        if ($n) { $problems += "$p x$n" }
    }
    $last = ($lines | Where-Object { $_ -match 'Game thread returned' } | Select-Object -Last 1)
    $openText = if ($null -ne $open) { "{0:N1}" -f $open } else { "never" }
    $line = "{0,-5}  {1,-10}  {2,-11}  {3}  exit {4} {5}" -f $level, $openText, $rate, ($(if ($problems) { $problems -join ', ' } else { 'none' })), $code, $last
    $line | Add-Content $report
    $line
    Remove-Item -Recurse -Force $data
}
