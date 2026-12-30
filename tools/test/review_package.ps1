<#
.SYNOPSIS
  Writes the review package of this checkout's branch: its commits, the files changed, the diff, then the evidence.

.DESCRIPTION
  Run it in the branch's own worktree with everything committed. The last line is "package: <file> ..." or, with exit code 1 and
  no file, "NO PACKAGE: <reason>".

.PARAMETER Into
  The branch it will be merged into, for example release-1.3 or master. The package starts at the branch point.

.PARAMETER Out
  The file to write, outside the repo.

.PARAMETER Evidence
  Text files to add at the end, each under its name, separated by commas: the output of break_check.py or check.ps1, search output.

.EXAMPLE
  .\tools\test\review_package.ps1 -Into release-1.3 -Out <scratch>\review-87.diff -Evidence <scratch>\red.txt, <scratch>\check.txt
#>
param(
    [Parameter(Mandatory)] [string]$Into,
    [Parameter(Mandatory)] [string]$Out,
    [string[]]$Evidence = @(),
    [Parameter(ValueFromRemainingArguments, DontShow)] [string[]]$More = @()   # pwsh -File gives a list as separate arguments
)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)   # how the output of git is read
function Stop-Here([string]$Why) { Write-Host "NO PACKAGE: $Why"; exit 1 }
trap { Stop-Here "$_" }
function Get-FullPath([string]$Path) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path) }

$Out = Get-FullPath $Out
$files = @(@($Evidence) + @($More) | ForEach-Object { $_ -split ',' } | ForEach-Object Trim | Where-Object { $_ } | ForEach-Object { Get-FullPath $_ })
if ($files -contains $Out) { Stop-Here "-Out is also an evidence file: $Out" }
$repo = git rev-parse --show-toplevel
if ($LASTEXITCODE) { Stop-Here 'not a git checkout' }
if ("$Out\".StartsWith("$(Get-FullPath $repo)\", 'OrdinalIgnoreCase')) { Stop-Here "-Out is inside the repo: $Out" }
if (Test-Path -LiteralPath $Out) { Remove-Item -LiteralPath $Out }   # an older package must not pass for this one

$changes = git status --porcelain --untracked-files=normal
if ($LASTEXITCODE -or $changes) { Stop-Here 'uncommitted changes' }
$base = git merge-base $Into HEAD
if ($LASTEXITCODE -or -not $base) { Stop-Here "no branch point with $Into" }
$range = "$base..HEAD"
$commits = @(git log --oneline $range)
if (-not $commits) { Stop-Here "no commits since $Into" }
$text = @($commits; ''; git diff --stat $range; ''; git diff -U10 $range)
if ($LASTEXITCODE) { Stop-Here 'git diff failed' }
foreach ($file in $files) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { Stop-Here "no evidence file $file" }
    $lines = @(Get-Content -LiteralPath $file)
    if (-not "$lines".Trim()) { Stop-Here "empty evidence file $file" }
    $text += @('', "===== evidence: $(Split-Path -Leaf $file) =====") + $lines
}
Set-Content -LiteralPath $Out -Value $text -Encoding utf8
Write-Host "package: $Out ($($commits.Count) commits, $((Get-Item -LiteralPath $Out).Length) bytes)"
