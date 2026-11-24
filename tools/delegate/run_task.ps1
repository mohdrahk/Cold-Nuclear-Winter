# Runs one task file with Claude Code on DeepSeek, headless, on its own branch.
#
#   powershell -File tools\delegate\run_task.ps1 tasks\001-engine-trial.md [-Model deepseek-v4-pro] [-MaxTurns 200]
#       [-Base main] [-AddDir C:\path\one,C:\path\two]
#
# The API key comes from the DEEPSEEK_API_KEY user environment variable, which
# the user sets; this script never prints it. Work happens in a git worktree
# at ..\cw-task-<id> on branch task/<id>, cut from -Base (default main). -AddDir
# gives the worker read access to folders outside its worktree (refs/, say). The transcript goes to
# tasks\logs\<id>.jsonl and the worker's final report to tasks\logs\<id>.md.
# The manager (the main Claude session) reviews the branch and merges or
# writes a follow-up task.
param(
    [Parameter(Mandatory)] [string]$Task,
    [string]$Model = "deepseek-v4-pro",
    [int]$MaxTurns = 200,
    [string]$Base = "main",
    [string[]]$AddDir = @()
)
$ErrorActionPreference = "Stop"
$key = [Environment]::GetEnvironmentVariable("DEEPSEEK_API_KEY", "User")
if (-not $key) { $key = $env:DEEPSEEK_API_KEY }
if (-not $key) { throw "DEEPSEEK_API_KEY is not set (see tasks\README.md)" }

$repo = (git rev-parse --show-toplevel).Trim()
$id = [IO.Path]::GetFileNameWithoutExtension($Task)
$tree = Join-Path (Split-Path $repo) "cw-task-$id"
$logs = Join-Path $repo "tasks\logs"
New-Item -ItemType Directory -Force $logs | Out-Null
if (-not (Test-Path $tree)) { git -C $repo worktree add -B "task/$id" $tree $Base | Out-Null }

$claude = (Get-Command claude -ErrorAction SilentlyContinue).Source
if (-not $claude) { $claude = Join-Path $env:USERPROFILE ".local\bin\claude.exe" }
if (-not (Test-Path $claude)) { throw "Claude Code CLI not found (see tasks\README.md)" }

$env:ANTHROPIC_BASE_URL = "https://api.deepseek.com/anthropic"
$env:ANTHROPIC_API_KEY = $key
$env:ANTHROPIC_MODEL = $Model
$env:ANTHROPIC_DEFAULT_HAIKU_MODEL = "deepseek-flash"
$env:API_TIMEOUT_MS = "600000"
$env:CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC = "1"

$brief = Get-Content -Raw (Join-Path $repo $Task)
$extra = @()
foreach ($dir in $AddDir) { $extra += @("--add-dir", $dir) }
$prompt = @"
You are a worker on the Cold Winter PC port. Read CLAUDE.md and tasks/README.md first.
Do exactly this task, nothing more. Commit your work on the current branch in small commits.
When done or blocked, write your report as the last message: what you did, the check's result, and anything blocked.

$brief
"@
Push-Location $tree
try {
    & $claude -p $prompt --output-format stream-json --verbose --max-turns $MaxTurns `
        --permission-mode acceptEdits @extra `
        --allowedTools "Read,Edit,Write,Glob,Grep,Bash(git *),Bash(python *),Bash(py *),Bash(cmake *),Bash(ninja *),Bash(docker *),Bash(ls *),Bash(cat *)" |
        Tee-Object -FilePath (Join-Path $logs "$id.jsonl") | Out-Null
} finally { Pop-Location }

# Final report: the last result message of the stream.
$result = Get-Content (Join-Path $logs "$id.jsonl") | Where-Object { $_ -match '"type":"result"' } | Select-Object -Last 1
if ($result) { ($result | ConvertFrom-Json).result | Set-Content (Join-Path $logs "$id.md") -Encoding utf8 }
"task $id done; branch task/$id, report tasks\logs\$id.md"
