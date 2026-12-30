<#
.SYNOPSIS
  Waits for CI on a pushed commit. The last line and the exit code give the result.

.DESCRIPTION
  "CI passed for <commit>" (0), "CI FAILED for <commit>: <address>" (1), or "NO CI RUN for <commit>" and "NO ANSWER about ..." (2),
  which say nothing about CI. It takes about ten minutes and no machine lease: run it in the background. tools\land.ps1 prints the
  command.

.PARAMETER Commit
  The full hash of the commit.
#>
param([Parameter(Mandatory)] [string]$Commit, [int]$Tries = 30, [int]$Pause = 10)
Set-Location $PSScriptRoot   # gh takes the repo from the folder
for ($try = 1; $try -le $Tries -and -not $run; $try++) {   # GitHub shows the run a moment after the push
    if ($try -gt 1) { Start-Sleep $Pause }
    $run = gh run list --commit $Commit --workflow CI --limit 1 --json databaseId,url --jq '.[] | "\(.databaseId) \(.url)"'
}
if (-not $run) { Write-Host "NO CI RUN for $Commit"; exit 2 }
$id, $url = "$run" -split ' ', 2
gh run watch $id --interval 30 *> $null
$result = gh run view $id --json conclusion --jq .conclusion
if ($result -eq 'success') { Write-Host "CI passed for $Commit"; exit 0 }
if (-not $result) { Write-Host "NO ANSWER about ${Commit}: $url"; exit 2 }
Write-Host "CI FAILED for ${Commit}: $url"
exit 1
