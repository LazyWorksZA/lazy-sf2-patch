<#
.SYNOPSIS
  Builds this checkout and runs the gates. Exit code 1 at the first problem: a failed build, a build warning or a failed gate.

.DESCRIPTION
  The last line is "build and gates ok" or "FAILED: <reason>, see <log>". The logs are build\check-build.log and
  build\check-gates.log. After a pass, the lines before the last give the commit and the time of the net tests. On a PC that several agents share, run it under the machine lease. tools\land.ps1 uses it too.

.EXAMPLE
  .\tools\test\check.ps1
#>
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$pwsh = (Get-Process -Id $PID).Path
[void](New-Item -ItemType Directory -Force (Join-Path $repo 'build'))

function Stop-Failed([string]$Why, [string]$Log) { Write-Host "FAILED: $Why, see $Log"; exit 1 }
# The build enters a VS dev shell, which changes the environment: it gets its own process, and so do the gates.
function Invoke-Step([string]$Script, [string]$Log) {
    $global:LASTEXITCODE = $null   # a step that never ran, for example because its log is locked, must not count as passed
    try { & $pwsh -NoProfile -File (Join-Path $repo $Script) *> $Log } catch { Write-Host "$_"; return $false }
    if ($LASTEXITCODE -eq 0) { return $true }
    Get-Content -LiteralPath $Log -Tail 30 | Out-Host
    $false
}

function Get-Checkout { (git -C $repo rev-parse --short HEAD), "$(git -C $repo status --porcelain)" }
$commit, $changes = Get-Checkout
$log = Join-Path $repo 'build\check-build.log'
if (-not (Invoke-Step 'build.ps1' $log)) { Stop-Failed 'the build failed' $log }
$warnings = @(Select-String -LiteralPath $log -Pattern '\bwarning [A-Z]+\d+' | ForEach-Object Line)
if ($warnings) { $warnings | Select-Object -First 10 | Out-Host; Stop-Failed 'the build has warnings' $log }
$log = Join-Path $repo 'build\check-gates.log'
if (-not (Invoke-Step 'tools\test\gates.ps1' $log)) { Stop-Failed 'the gates failed' $log }
$moved = "$(Get-Checkout)" -ne "$commit $changes"
Write-Host "commit $($commit ? $commit : 'unknown')$(if ($changes) { ' with uncommitted changes' })$(if ($moved) { ', but the checkout changed during the run' })"
Select-String -LiteralPath $log -Pattern '^net tests ' | ForEach-Object { Write-Host $_.Line }
Write-Host 'build and gates ok'
