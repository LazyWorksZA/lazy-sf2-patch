<#
.SYNOPSIS
  Lands this checkout's branch: takes in the newest release branch, builds, runs the gates, merges and pushes.

.DESCRIPTION
  Only after the owner's OK to merge (AGENTS.md, Workflow). Run it from the branch's own worktree. -Into must be checked out, clean,
  in another worktree of this repo. It stops at the first problem with "STOPPED: <reason>" and exit code 1, and pushes nothing then;
  "LANDED" is its last line when all is pushed, and the line before gives the command that waits for CI. What it built and tested is exactly what it pushes: when the release branch moves
  during the gates, it stops, so run it again. On a PC that several agents share, run the whole script under the machine lease.
  It builds and tests with tools\test\check.ps1. A fetch that fails is tried again for a while, and a push once more, so that a
  short loss of the network does not cost a run.

.PARAMETER Into
  The branch to merge into, for example release-1.3 or master.

.PARAMETER MessageFile
  A file with the message of the merge commit: "Merge branch '<name>': <what it does for the user>", then the trailers.

.PARAMETER RetrySeconds
  How long a fetch that fails is tried again.

.EXAMPLE
  pwsh -NoProfile -File tools\land.ps1 -Into release-1.3 -MessageFile <scratch>\merge.txt
#>
param(
    [Parameter(Mandatory)] [string]$Into,
    [Parameter(Mandatory)] [string]$MessageFile,
    [int]$RetrySeconds = 120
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
function Update-Origin {
    $until = (Get-Date).AddSeconds($RetrySeconds)
    for ($wait = 1; ; $wait = [Math]::Min(15, 2 * $wait)) {
        git -C $repo fetch -q origin
        if (-not $LASTEXITCODE) { return $true }
        if ((Get-Date).AddSeconds($wait) -gt $until) { return $false }
        Write-Host "git fetch failed; trying again in $wait s"
        Start-Sleep -Seconds $wait
    }
}
function Assert-Pushed {
    if (-not (Update-Origin)) { Stop-Here 'git fetch failed' }
    $local = git -C $repo rev-parse --verify "refs/heads/$Into"
    if ($LASTEXITCODE -or $local -ne (git -C $repo rev-parse --verify "refs/remotes/origin/$Into")) { Stop-Here "$Into and origin/$Into differ" }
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

$said = @(& $pwsh -NoProfile -File (Join-Path $repo 'tools\test\check.ps1'))
$last = "$($said | Select-Object -Last 1)"
if ($LASTEXITCODE -ne 0 -or $last -ne 'build and gates ok') {
    $said | Select-Object -SkipLast 1 | Out-Host
    Stop-Here $(if ($last -like 'FAILED: *') { $last.Substring(8) } else { "check.ps1 did not say that all is ok, its last line: '$last'" })
}
Write-Host $last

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
# From here on only this commit counts: $Into can move while the network is away.
$sha = git -C $target rev-parse --verify HEAD
if ($LASTEXITCODE -or (git -C $repo rev-parse "$sha^{tree}") -ne (git -C $repo rev-parse "$tested^{tree}")) {
    Stop-Here "the merge in $target is not what was tested; it is not pushed"
}
$landed = $false
for ($try = 1; $try -le 2 -and -not $landed; $try++) {
    git -C $target push origin "${sha}:refs/heads/$Into"
    $landed = $LASTEXITCODE -eq 0
    if (-not $landed) {
        # It may have arrived all the same: ask the remote, which also waits for the network.
        $asked = Update-Origin
        git -C $repo merge-base --is-ancestor $sha "refs/remotes/origin/$Into"
        $landed = $LASTEXITCODE -eq 0
    }
}
if (-not $landed) {
    Stop-Here "the push failed; $Into holds the merge, $($asked ? 'only locally' : 'and origin could not be asked whether it arrived')"
}
git -C $repo log --oneline -1 $sha
Write-Host "next: wait for CI, in the background and without the lease: pwsh -NoProfile -File `"$("$target/tools/wait_ci.ps1" -replace '\\', '/')`" $sha"
Write-Host 'LANDED'
