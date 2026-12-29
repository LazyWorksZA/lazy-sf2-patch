<#
.SYNOPSIS
  Lands this checkout's branch: takes in the newest release branch, builds, runs the gates, merges and pushes.

.DESCRIPTION
  Only after the owner's OK to merge (AGENTS.md, Workflow). Run it from the branch's own worktree. -Into must be checked out, clean,
  in another worktree of this repo. It stops at the first problem with "STOPPED: <reason>" and exit code 1, and pushes nothing then;
  "LANDED" is its last line when all is pushed. What it built and tested is exactly what it pushes: when the release branch moves
  during the gates, it stops, so run it again. On a PC that several agents share, run the whole script under the machine lease.
  The logs are build\land-build.log and build\land-gates.log.

.PARAMETER Into
  The branch to merge into, for example release-1.3 or master.

.PARAMETER MessageFile
  A file with the message of the merge commit: "Merge branch '<name>': <what it does for the user>", then the trailers.

.EXAMPLE
  pwsh -NoProfile -File tools\land.ps1 -Into release-1.3 -MessageFile <scratch>\merge.txt
#>
param(
    [Parameter(Mandatory)] [string]$Into,
    [Parameter(Mandatory)] [string]$MessageFile
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$MessageFile = (Resolve-Path -LiteralPath $MessageFile).Path
if (-not "$(Get-Content -Raw -LiteralPath $MessageFile)".Trim()) { Write-Host 'STOPPED: the message file is empty'; exit 1 }
$pwsh = (Get-Process -Id $PID).Path

function Stop-Here([string]$Why) { Write-Host "STOPPED: $Why"; exit 1 }
function Assert-Clean([string]$Folder) {
    $changes = git -C $Folder status --porcelain
    if ($LASTEXITCODE -or $changes) { Stop-Here "uncommitted changes in $Folder" }
}
function Assert-Pushed {
    git -C $repo fetch -q origin
    if ($LASTEXITCODE) { Stop-Here 'git fetch failed' }
    $local = git -C $repo rev-parse --verify "refs/heads/$Into"
    if ($LASTEXITCODE -or $local -ne (git -C $repo rev-parse --verify "refs/remotes/origin/$Into")) { Stop-Here "$Into and origin/$Into differ" }
}
# The build enters a VS dev shell, which changes the environment: it gets its own process, and so do the gates.
function Invoke-Step([string]$Script, [string]$Log) {
    & $pwsh -NoProfile -File (Join-Path $repo $Script) *> $Log
    $script:stepFailed = $LASTEXITCODE -ne 0
    if ($script:stepFailed) { Get-Content -LiteralPath $Log -Tail 30 | Out-Host }
}

$branch = git -C $repo branch --show-current
if (-not $branch -or $branch -eq $Into) { Stop-Here "run it from the worktree of the branch to land, not from '$branch'" }
$folder = ''
$target = foreach ($line in git -C $repo worktree list --porcelain) {
    if ($line -like 'worktree *') { $folder = $line.Substring(9) }
    elseif ($line -eq "branch refs/heads/$Into") { $folder }
}
if (-not $target) { Stop-Here "$Into is not checked out in any worktree" }
Assert-Clean $repo
Assert-Clean $target
Assert-Pushed
git -C $repo merge-base --is-ancestor HEAD $Into
if (-not $LASTEXITCODE) { Stop-Here "$branch has no commits that $Into lacks" }

git -C $repo merge --no-edit $Into | Out-Host
if ($LASTEXITCODE) {
    git -C $repo merge --abort
    Stop-Here "$Into does not merge cleanly into $branch; merge it by hand, then run this again"
}
$tested = git -C $repo rev-parse HEAD

[void](New-Item -ItemType Directory -Force (Join-Path $repo 'build'))
$log = Join-Path $repo 'build\land-build.log'
Invoke-Step 'build.ps1' $log
if ($stepFailed) { Stop-Here "the build failed, see $log" }
$warnings = @(Select-String -LiteralPath $log -Pattern '\bwarning [A-Z]+\d+' | ForEach-Object Line)
if ($warnings) { $warnings | Select-Object -First 10 | Out-Host; Stop-Here "the build has warnings, see $log" }
$log = Join-Path $repo 'build\land-gates.log'
Invoke-Step 'tools\test\gates.ps1' $log
if ($stepFailed) { Stop-Here "the gates failed, see $log" }
Write-Host 'build and gates ok'

Assert-Clean $repo
Assert-Clean $target
Assert-Pushed
git -C $repo merge-base --is-ancestor $Into $tested
if ($LASTEXITCODE) { Stop-Here "$Into moved during the gates; run this again" }
if ((git -C $repo rev-parse HEAD) -ne $tested) { Stop-Here "$branch moved during the gates; run this again" }
if ((git -C $target branch --show-current) -ne $Into) { Stop-Here "$Into is no longer checked out in $target" }
git -C $target merge --no-ff $tested -F $MessageFile | Select-Object -Last 1 | Out-Host
if ($LASTEXITCODE) {
    git -C $target merge --abort
    Stop-Here "the merge into $Into failed"
}
git -C $target push origin $Into
if ($LASTEXITCODE) { Stop-Here "the push failed; $Into holds the merge, only locally" }
git -C $target log --oneline -1
Write-Host 'LANDED'
