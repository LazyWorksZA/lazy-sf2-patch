<#
.SYNOPSIS
  Runs lazysf2-net-tests several times to catch the checks that fail now and then.

.DESCRIPTION
  Runs build\Release\tools\lazysf2-net-tests.exe -Runs times from build\Release, with LAZYSF2_TEST_VERBOSE unset
  (a failed check prints its own context). Saves the full output of each failing run to -Out as run-NN.txt, and
  prints a table of the checks that failed and how often. Does not touch the game or the desktop.

.EXAMPLE
  .\tools\test\net-tests-loop.ps1 -Runs 10
#>
param(
    [int]$Runs = 20,
    [string]$Out = (Join-Path $env:TEMP 'lazysf2-net-tests'),
    [string]$Exe = ''
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$work = Join-Path $repo 'build\Release'
if (-not $Exe) { $Exe = Join-Path $work 'tools\lazysf2-net-tests.exe' }
if (-not (Test-Path $Exe)) { throw "Not built: $Exe (run .\build.ps1)" }
New-Item -ItemType Directory -Force $Out | Out-Null

$counts = @{}
$failedRuns = 0
Push-Location $work
try {
    for ($i = 1; $i -le $Runs; $i++) {
        $log = Join-Path $Out ('run-{0:D2}.txt' -f $i)
        $sw = [Diagnostics.Stopwatch]::StartNew()
        & $Exe *> $log
        $rc = $LASTEXITCODE
        $text = Get-Content $log
        $fails = @($text | Where-Object { $_ -match '^\s+- \[.*\] .* \(\w+\.cpp:\d+, t=' } | ForEach-Object { $_.Trim().Substring(2) })
        if ($rc -ne 0 -or $fails.Count) {
            $failedRuns++
            if (-not $fails.Count) { $fails = @('(exit code ' + $rc + ', no check named: crash or hang?)') }
            foreach ($f in $fails) {
                $key = $f -replace ' \((\w+\.cpp:\d+), t=[0-9.]+ s\)( \[after root cause\])?$', ' ($1)$2'
                $counts[$key] = 1 + [int]$counts[$key]
            }
            Write-Host ('run {0}/{1}: FAILED ({2} checks, {3:N0} s), saved {4}' -f $i, $Runs, $fails.Count, $sw.Elapsed.TotalSeconds, $log)
        } else {
            Remove-Item $log
            Write-Host ('run {0}/{1}: passed ({2:N0} s)' -f $i, $Runs, $sw.Elapsed.TotalSeconds)
        }
    }
} finally {
    Pop-Location
}

Write-Host ''
Write-Host ('{0} of {1} runs failed. Output of failing runs: {2}' -f $failedRuns, $Runs, $Out)
if ($counts.Count) {
    $counts.GetEnumerator() | Sort-Object Value -Descending |
        ForEach-Object { [pscustomobject]@{ Times = $_.Value; Check = $_.Key } } | Format-Table -AutoSize -Wrap
}
if ($failedRuns) { exit 1 }
