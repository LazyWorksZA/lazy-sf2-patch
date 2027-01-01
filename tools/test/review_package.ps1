#Requires -Version 7
<#
.SYNOPSIS
  Writes the review package of this checkout's branch: its commits, the files changed, the diff,
  the added C++ lines over 160 characters, the merges resolved by hand, the net test checks that never failed, then the evidence.

.DESCRIPTION
  Run it in the branch's own worktree with everything committed. The last line is "package: <file> ..." or, with exit code 1 and
  nothing written, "NO PACKAGE: <reason>".
  A check never failed when a run in the evidence that ends in ALL PASSED has it, and none has it as [FAIL] or in the red list of break_check.py.

.PARAMETER Into
  The branch it will be merged into, for example release-1.3 or master. The package starts at the branch point.

.PARAMETER Out
  The file to write: a new one, outside the repo.

.PARAMETER Evidence
  Text files to add at the end, each under its name, separated by commas, with each test run in a file of its own: the passing run of the changed net test groups, the runs
  in which their checks failed, the output of break_check.py or check.ps1, search output.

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
# Never deletes or overwrites: the file could be evidence or belong to a repo, also under another path (a link, a short name).
if (Test-Path -LiteralPath $Out) { Stop-Here "$Out exists already, and it is not this package: give another name" }
if ((git -C (Split-Path $Out) rev-parse --is-inside-work-tree 2>$null) -eq 'true') { Stop-Here "-Out is inside a git checkout: $Out" }

$changes = git status --porcelain --untracked-files=normal
if ($LASTEXITCODE -or $changes) { Stop-Here 'uncommitted changes' }
$base = git merge-base $Into HEAD
if ($LASTEXITCODE -or -not $base) { Stop-Here "no branch point with $Into" }
$range = "$base..HEAD"
$commits = @(git log --oneline $range)
if (-not $commits) { Stop-Here "no commits since $Into" }
$text = @($commits; ''; git diff --stat $range; ''; git diff -U10 $range)
if ($LASTEXITCODE) { Stop-Here 'git diff failed' }
$added = @($text | Where-Object { $_ -match '^\+' }) -join "`n"
$long = @()
$left = 0   # lines of the hunk still to come: an added line can look like a header
foreach ($line in git -c core.quotePath=false diff -U0 --inter-hunk-context=0 --no-color --no-ext-diff --dst-prefix=b/ $range -- ':/*.cpp' ':/*.h') {
    if ($left -gt 0) {
        if ($line -match '^\+') {
            $length = $line.TrimEnd("`r").Length - 1
            if ($length -gt 160) { $long += "  ${name}:$number ($length)" }
            $number++
        }
        if ($line -match '^[-+]') { $left-- }
    }
    elseif ($line -match '^\+\+\+ b/(.*?)\t?$') { $name = $Matches[1] }
    elseif ($line -match '^@@ -\d+(?:,(\d+))? \+(\d+)(?:,(\d+))? @@') {
        $number = [int]$Matches[2]
        $left = ($null -eq $Matches[1] ? 1 : [int]$Matches[1]) + ($null -eq $Matches[3] ? 1 : [int]$Matches[3])
    }
}
if ($LASTEXITCODE) { Stop-Here 'git diff failed' }
$text += @('', '===== added C++ lines over 160 characters =====') + ($long ? $long : 'none')
# The branch's own merges only. The diff above does not show what a resolution dropped from the side that was merged in.
$merges = @(git log --first-parent --merges --remerge-diff --no-color --no-ext-diff --format='merge %h %s' $range)
if ($LASTEXITCODE) { Stop-Here 'git log --remerge-diff failed' }
$byHand = 0
$shown = @()
for ($i = 0; $i -lt $merges.Count; $i++) {
    if ($merges[$i] -match '^merge [0-9a-f]+ ') {
        $keep = $i + 1 -lt $merges.Count -and $merges[$i + 1] -notmatch '^merge [0-9a-f]+ '   # a clean merge is its heading alone
        if ($keep) { $byHand++ }
    }
    if ($keep) { $shown += $merges[$i] }
}
$text += @('', '===== merges resolved by hand =====') + ($shown ? $shown : 'none')
$green = [Collections.Generic.SortedSet[string]]::new([StringComparer]::Ordinal)
$red = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
$failed = [Collections.Generic.SortedSet[string]]::new([StringComparer]::Ordinal)   # by a [FAIL] line: the full name
$evidenceText = @()
foreach ($file in $files) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { Stop-Here "no evidence file $file" }
    $lines = @(Get-Content -LiteralPath $file)
    if (-not "$lines".Trim()) { Stop-Here "empty evidence file $file" }
    $evidenceText += @('', "===== evidence: $(Split-Path -Leaf $file) =====") + $lines
    $passed = @($lines -match '^ALL PASSED\s*$').Count -gt 0
    $inRed = $false   # inside the list under "<break>: <n> red" of break_check.py
    foreach ($line in $lines) {
        if ($line -match '^\s*\[ok\](.*)$') { if ($passed) { [void]$green.Add($Matches[1].Trim()) } }
        elseif ($line -match '^\s*\[FAIL\](.*?)\s+\{') { [void]$red.Add($Matches[1].Trim()); [void]$failed.Add($Matches[1].Trim()) }
        elseif ($line -match '^\S.*: \d+ red$') { $inRed = $true }
        elseif ($line -notmatch '^  ') { $inRed = $false }
        elseif ($inRed) { [void]$red.Add($line.Trim()) }
    }
}
$never = @($green | Where-Object { -not $red.Contains($_) })
$new = @($never | Where-Object { $_ -and $added.Contains($_) })
$other = @($never | Where-Object { $_ -cnotin $new })
$text += @('', '===== checks that never failed =====')
if (-not $green.Count) {
    $why = 'NOT LOOKED FOR: the evidence has no net test run that ends in ALL PASSED'
    $summary = "checks that never failed: $why"
    $text += $why
} else {
    $unseen = @($failed | Where-Object { -not $green.Contains($_) })
    $summary = "checks that never failed: $($new.Count) named in the diff, $($other.Count) other; $($unseen.Count) failed and in no passing run"
    if (-not $never.Count) { $text += "none of the $($green.Count) checks" }
    if ($new.Count) { $text += @("named in the diff ($($new.Count)):") + @($new | ForEach-Object { "  $_" }) }
    if ($other.Count) { $text += @("other, so old or named at run time ($($other.Count)):") + @($other | ForEach-Object { $_ ? "  $_" : '  (a check without a name)' }) }
}
if ($unseen.Count) { $text += @("failed, and in no passing run ($($unseen.Count)):") + @($unseen | ForEach-Object { "  $_" }) }
$text += $evidenceText
$text | Out-File -LiteralPath $Out -Encoding utf8 -NoClobber
Write-Host "added C++ lines over 160 characters: $($long.Count)"
Write-Host "merges resolved by hand: $byHand"
Write-Host $summary
Write-Host "package: $Out ($($commits.Count) commits, $((Get-Item -LiteralPath $Out).Length) bytes)"
