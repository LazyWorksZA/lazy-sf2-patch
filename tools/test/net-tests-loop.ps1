<#
.SYNOPSIS
  Runs lazysf2-net-tests several times to catch the checks that fail now and then.

.DESCRIPTION
  Runs build\Release\tools\lazysf2-net-tests.exe -Runs times from build\Release, with LAZYSF2_TEST_VERBOSE unset
  (a failed check prints its own context). Saves the full output of each failing run to -Out as run-NN.txt, and
  prints a table of the checks that failed and how often; crashes at the same place are one row. Does not touch the game or the desktop.
  To find why a check fails, measure what it depends on in all runs (-Measure): the failing runs alone do not show what is normal.

.PARAMETER Group
  Runs only the groups whose name contains this, as --group does: quick runs of one group, in one process.

.PARAMETER StopOnCrash
  Stops after the first run in which a child or the runner crashed. A failed check does not stop it.

.PARAMETER MaxMinutes
  Starts no run that would probably end later than this, and prints the -First to go on with.

.PARAMETER First
  Goes on with an earlier loop at this run number: same -Runs (the last run), -Out and -Group. The table and the count include the
  runs before. It must be the run after the last one that ended. Without it, the saved runs of an earlier loop in -Out are deleted.

.PARAMETER Measure
  A regular expression with one group, a number in the output. Prints the spread of that number over all runs, and also saves the
  runs that passed, as pass-NN.txt.

.PARAMETER Load
  Keeps this many processes busy during the runs, for tests on a loaded PC. The number of hardware threads fills the CPU.

.EXAMPLE
  .\tools\test\net-tests-loop.ps1 -Runs 10

.EXAMPLE
  .\tools\test\net-tests-loop.ps1 -Runs 25 -StopOnCrash -MaxMinutes 28 -Load 16
  .\tools\test\net-tests-loop.ps1 -Runs 25 -StopOnCrash -MaxMinutes 28 -Load 16 -First 10

.EXAMPLE
  .\tools\test\net-tests-loop.ps1 -Runs 25 -Load 16 -Group bot_formation_tests -Measure 'State was ([\d.]+) ms late'
#>
param(
    [int]$Runs = 20,
    [string]$Out = (Join-Path $env:TEMP 'lazysf2-net-tests'),
    [string]$Exe = '',
    [string]$Group = '',
    [switch]$StopOnCrash,
    [double]$MaxMinutes = 0,
    [int]$First = 1,
    [int]$Load = 0,
    [string]$Measure = '',
    [switch]$SelfTest
)
$ErrorActionPreference = 'Stop'

# Parses a "  [FAIL] text  {group: G; file.cpp:N; t=1.2 s[; after the root cause above][; repeat: --group "name"]}" line from
# tests/test_checks.cpp. The key is group + file:line, so measured values in the text do not split one check.
# Returns $null for other lines. Numbers in the text are replaced by '#' and returned in Values.
function Read-FailLine([string]$Line) {
    # The runner's own line for a child that crashed, hung or stopped without its closing line.
    if ($Line -match '^\s+- child \((?<names>.*?)\) (?<why>(?:did not start|hung|crashed|ended without|exit code).*)$') {
        $why = $Matches.why
        $key = '[runner] child ({0})' -f $Matches.names
        # With a crash report the key is the place: the same crash can come in another child.
        if ($why -match '; 0x[0-9A-F]+ on (?:the main|another) thread at (?<place>no module, 0x[0-9A-F]+|[^\s,]+)') {
            $key = '[runner] crash at {0}' -f $Matches.place
            # A place in Windows, or a call through a null pointer, says little: add the first caller of ours.
            if ($Matches.place -notlike 'lazysf2*' -and $why -match ', stack: .*?(?<caller>lazysf2[^\s,]+)') { $key += ', called from {0}' -f $Matches.caller }
        }
        return [pscustomobject]@{ Key = $key; Text = $why; Raw = $why; Values = @() }
    }
    if ($Line -notmatch '^\s*\[FAIL\] (?<what>.*?)\s+\{group: (?<group>.*?); (?<where>[^;]+\.\w+:\d+); t=[0-9.]+ s(?:; [^}]*)?\}\s*$') { return $null }
    $what = $Matches.what
    $vals = @([regex]::Matches($what, '(?<![\w.])-?\d+(?:\.\d+)?') | ForEach-Object { [double]::Parse($_.Value, [Globalization.CultureInfo]::InvariantCulture) })
    [pscustomobject]@{
        Key    = '[{0}] {1}' -f $Matches.group, $Matches.where
        Text   = [regex]::Replace($what, '(?<![\w.])-?\d+(?:\.\d+)?', '#')
        Raw    = $what
        Values = $vals
    }
}

if ($SelfTest) {
    $lines = @(
        '  [FAIL] snapshot p95 0.575 m under 0.5  {group: puppet; net_tests.cpp:5301; t=12.3 s}',
        '  [FAIL] snapshot p95 0.588 m under 0.5  {group: puppet; net_tests.cpp:5301; t=40.0 s; after the root cause above}',
        '  [FAIL] host stays up  {group: lobby; net_tests.cpp:99; t=1.0 s; repeat: --group "lobby_loopback_tests"}',
        '  [ok] fine', '  [ROOT] x (group: a, t=1.0 s)',
        '  - child (bot_loopback_tests, stream_tests) crashed: exit code 0xC0000005, no closing line',
        '  - child (bot_loopback_tests, stream_tests) crashed: exit code 0xC0000005, no closing line, while running stream_tests',
        '  - child (a_tests, b_tests) crashed: exit code 0xC0000005, no closing line, while running a_tests; 0xC0000005 on another thread at lazysf2-net-tests.exe+0x1BE512, writing 0x00000010, stack: ntdll.dll+0x7EF75',
        '  - child (c_tests) crashed: exit code 0xC0000005, no closing line, while running c_tests; 0xC0000005 on the main thread at lazysf2-net-tests.exe+0x1BE512, writing 0x00000020, stack: ntdll.dll+0x1234',
        '  - child (c_tests) crashed: exit code 0xC0000005, no closing line, while running c_tests; 0xC0000005 on the main thread at lazysf2-net-tests.exe+0x1BE5, reading 0x00000020',
        '  - child (c_tests) crashed: exit code 0xC0000005, no closing line, while running c_tests; 0xC0000005 on the main thread at no module, 0x00000000, executing 0x00000000 (cut off)',
        '  - child (c_tests) crashed: exit code 0xC0000005, no closing line, while running c_tests; 0xC0000005 on the main thread at ntdll.dll+0x7EF75, writing 0x00000020, stack: ntdll.dll+0x11, LazySF2NetMpTest.dll+0x22, lazysf2-net-tests.exe+0x33',
        '  - child (c_tests) crashed: exit code 0xC0000005, no closing line, while running c_tests; 0xC0000005 on the main thread at ntdll.dll+0x7EF75, writing 0x00000020, stack: ntdll.dll+0x11, lazysf2-net-tests.exe+0x44')
    $parsed = @($lines | ForEach-Object { Read-FailLine $_ } | Where-Object { $_ })
    $ok = ($parsed.Count -eq 11) -and ($parsed[9].Key -eq '[runner] crash at ntdll.dll+0x7EF75, called from LazySF2NetMpTest.dll+0x22') -and ($parsed[10].Key -ne $parsed[9].Key) -and ($parsed[5].Key -eq '[runner] crash at lazysf2-net-tests.exe+0x1BE512') -and ($parsed[6].Key -eq $parsed[5].Key) -and
          ($parsed[7].Key -ne $parsed[5].Key) -and ($parsed[8].Key -eq '[runner] crash at no module, 0x00000000') -and ($parsed[5].Text -like '*while running a_tests; *stack: ntdll.dll+0x7EF75') -and ($parsed[3].Key -eq '[runner] child (bot_loopback_tests, stream_tests)') -and
          ($parsed[4].Key -eq $parsed[3].Key) -and ($parsed[4].Text -eq 'crashed: exit code 0xC0000005, no closing line, while running stream_tests') -and ($parsed[0].Key -eq $parsed[1].Key) -and ($parsed[0].Key -ne $parsed[2].Key) -and
          ($parsed[0].Text -eq $parsed[1].Text) -and ($parsed[1].Values[0] -eq 0.588) -and ($parsed[2].Values.Count -eq 0)
    $parsed | Format-List Key, Text, Values
    # Real loops over a fake test program: $env:LAZYSF2_LOOP_FAKE has one word per run, saying how that run goes.
    $tmp = Join-Path ([IO.Path]::GetTempPath()) "lazysf2-loop-test-$PID"
    New-Item -ItemType Directory -Force $tmp | Out-Null
    $fake = Join-Path $tmp 'fake.ps1'
    Set-Content $fake @'
$count = Join-Path $PSScriptRoot 'count.txt'
$n = 1 + [int](Get-Content $count -ErrorAction SilentlyContinue)
Set-Content $count $n
switch (($env:LAZYSF2_LOOP_FAKE -split ' ')[$n - 1]) {
    'crash' { '  - child (a_tests) crashed: exit code 0xC0000005, no closing line, while running a_tests'; exit 1 }
    'busy' {   # runs inside the loop's own process, so the load processes are children of $PID
        $ids = @((Get-CimInstance Win32_Process -Filter "ParentProcessId=$PID AND Name='pwsh.exe'").ProcessId | Where-Object { $_ })
        Set-Content (Join-Path $PSScriptRoot 'busy.txt') $ids
        "  [FAIL] x  {group: busy $($ids.Count); net_tests.cpp:1; t=1.0 s}"
        exit 1
    }
    'slow' { Start-Sleep 2 }
    'arguments' { "  [FAIL] given <$($args -join '|')>  {group: lobby; net_tests.cpp:97; t=1.0 s}"; exit 1 }
    'failfast' { '  - child (a_tests) exit code 3221226505 does not match its closing line (0 failed), while running no group'; exit 1 }
    'crashword' { '  [FAIL] crashed jets are removed  {group: lobby; net_tests.cpp:98; t=1.0 s}'; exit 1 }
    'hold' { Start-Sleep 60 }
    'comma' { 'try: 1,5 ms late' }
    'late' { "try: $($n * 1.5) ms late" }
    'check' { '  [FAIL] host stays up  {group: lobby; net_tests.cpp:99; t=1.0 s; repeat: --group "lobby_loopback_tests"}'; exit 1 }
}
'ALL PASSED'
exit 0
'@
    function Test-Loop([string]$What, [string]$Script, [string[]]$Arguments, [string[]]$Has, [string[]]$HasNot = @()) {
        Remove-Item (Join-Path $tmp 'count.txt') -ErrorAction SilentlyContinue
        $env:LAZYSF2_LOOP_FAKE = $Script
        $text = & (Get-Process -Id $PID).Path -NoProfile -File $PSCommandPath -Exe $fake @(if ($Arguments -notcontains '-Out') { '-Out', (Join-Path $tmp 'out') }) @Arguments *>&1 | Out-String
        # An error message is wrapped to the window, at a place that depends on the length of the temp path.
        $text = $text -replace '\e\[[\d;]*m' -replace '\r?\n\s*\|\s*', ' '
        $good = -not @($Has | Where-Object { -not $text.Contains($_) }).Count -and -not @($HasNot | Where-Object { $text.Contains($_) }).Count
        Write-Host ('  [{0}] {1}' -f $(if ($good) { 'ok' } else { 'FAIL' }), $What)
        if (-not $good) { Write-Host $text; $script:ok = $false }
    }
    try {
        Test-Loop '-StopOnCrash goes on after a failed check and stops after a crash' 'check pass crash pass' @('-Runs', 4, '-StopOnCrash') @('run 3/4: FAILED', '2 of 3 runs failed', 'go on with -First 4') @('run 4/4')
        Test-Loop '-StopOnCrash stops after a fail-fast behind the closing line, not after a check that speaks of a crash' 'crashword failfast pass' @('-Runs', 3, '-StopOnCrash') @('2 of 2 runs failed') @('run 3/3')
        Test-Loop '-MaxMinutes starts no run that would end too late, and says how to go on' 'slow slow slow' @('-Runs', 3, '-MaxMinutes', 0.05) @('run 1/3: passed', '0 of 1 runs failed', 'go on with -First 2') @('run 2/3')
        Test-Loop 'a new loop removes the saved runs of an earlier one' 'check pass' @('-Runs', 2) @('1 of 2 runs failed') @('a_tests')
        Test-Loop '-First goes on with a loop: its table and its count include the runs before' 'pass check' @('-Runs', 4, '-First', 3) @('run 3/4: passed', 'run 4/4: FAILED', '2 of 4 runs failed', '1,4') @('run 1/4', 'run 2/4')
        Test-Loop '-First refuses to go on where no loop has stopped' 'pass' @('-Runs', 9, '-First', 3) @('the loop in', 'stopped after run 4') @('runs failed')
        Test-Loop '-First refuses a run after the last one' 'pass' @('-Runs', 4, '-First', 5) @('after the last run') @('runs failed')
        Test-Loop '-First refuses a folder without a loop' 'pass' @('-Runs', 3, '-First', 3, '-Out', (Join-Path $tmp 'other')) @('no loop to go on with') @('runs failed')
        Test-Loop '-Group runs only that group' 'arguments' @('-Runs', 1, '-Group', 'a group') @('<--group|a group>')
        Test-Loop '-First refuses to go on with another -Group' 'pass' @('-Runs', 3, '-First', 2) @('ran with -Group ''a group''') @('runs failed')
        Test-Loop 'without -Group the program gets no arguments' 'arguments' @('-Runs', 1) @('<>')
        Test-Loop '-Load runs that many busy processes during the runs' 'busy' @('-Runs', 1, '-Load', 2) @('[busy 2]')
        Test-Loop 'a run that passes is not saved' 'pass' @('-Runs', 1) @('run 1/1: passed') @('pass-01')
        if (Test-Path (Join-Path $tmp 'out\pass-*.txt')) { Write-Host '  [FAIL] a passing run was saved'; $ok = $false }
        Test-Loop '-Measure gives the spread of a number over all runs' 'late late late' @('-Runs', 3, '-Measure', 'try: ([\d.]+) ms') @('3 values in 3 of 3 runs: min 1.5, median 3, p90 4.5, max 4.5', '0 of 3 runs failed')
        Test-Loop '-Measure goes on with -First, and saved passing runs are not failures' 'late' @('-Runs', 4, '-First', 4, '-Measure', 'try: ([\d.]+) ms') @('4 values in 4 of 4 runs: min 1.5', '0 of 4 runs failed')
        Test-Loop '-Measure says when no run has the number' 'pass' @('-Runs', 1, '-Measure', 'try: ([\d.]+) ms') @('no run has a value')
        Test-Loop '-Measure stops at a value that is not a number' 'comma' @('-Runs', 1, '-Measure', 'try: (\S+) ms') @('1,5') @('1 values')
        Test-Loop 'a loop without -Measure' 'late' @('-Runs', 1) @('run 1/1: passed')
        Test-Loop '-Measure refuses to go on when the runs before were not saved' 'late' @('-Runs', 2, '-First', 2, '-Measure', 'try: ([\d.]+) ms') @('did not save') @('runs failed')
        Test-Loop '-Measure needs a group in its pattern' 'pass' @('-Runs', 1, '-Measure', 'try') @('needs one group') @('runs failed')
        $left = @(Get-Content (Join-Path $tmp 'busy.txt') | Where-Object { Get-Process -Id $_ -ErrorAction SilentlyContinue }).Count
        Write-Host ('  [{0}] -Load leaves no process behind' -f $(if ($left) { 'FAIL' } else { 'ok' }))
        if ($left) { $ok = $false }
        # Killed at once, before the busy processes have looked for the loop.
        $env:LAZYSF2_LOOP_FAKE = 'hold'
        Remove-Item (Join-Path $tmp 'count.txt') -ErrorAction SilentlyContinue
        $loop = Start-Process (Get-Process -Id $PID).Path -PassThru -WindowStyle Hidden -ArgumentList '-NoProfile', '-File', "`"$PSCommandPath`"", '-Exe', "`"$fake`"", '-Out', "`"$(Join-Path $tmp 'killed')`"", '-Runs', 1, '-Load', 2
        $until = (Get-Date).AddSeconds(20)
        do { $busy = @((Get-CimInstance Win32_Process -Filter "ParentProcessId=$($loop.Id) AND Name='pwsh.exe'").ProcessId | Where-Object { $_ }) } while ($busy.Count -lt 2 -and (Get-Date) -lt $until)
        Stop-Process -Id $loop.Id -Force
        $loop.WaitForExit()
        $busy | ForEach-Object { Wait-Process -Id $_ -Timeout 8 -ErrorAction SilentlyContinue }
        $left = @($busy | Where-Object { Get-Process -Id $_ -ErrorAction SilentlyContinue })
        $good = $busy.Count -eq 2 -and -not $left.Count
        Write-Host ('  [{0}] -Load leaves no process behind when the loop is killed at once' -f $(if ($good) { 'ok' } else { 'FAIL' }))
        if (-not $good) { $left | ForEach-Object { Stop-Process -Id $_ -Force }; $ok = $false }
    } finally {
        Remove-Item -Recurse -Force $tmp
    }
    if ($ok) { Write-Host 'self-test passed'; exit 0 } else { Write-Host 'self-test FAILED'; exit 1 }
}
if ($Measure -and [regex]::new($Measure).GetGroupNumbers().Count -ne 2) { throw "-Measure needs one group, the number: $Measure" }
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$work = Join-Path $repo 'build\Release'
if (-not $Exe) { $Exe = Join-Path $work 'tools\lazysf2-net-tests.exe' }
if (-not (Test-Path $work)) { $work = Split-Path -Parent $Exe }   # a program of the caller's own, without a build
if (-not (Test-Path $Exe)) { throw "Not built: $Exe (run .\build.ps1)" }
New-Item -ItemType Directory -Force $Out | Out-Null

# How far the loop in -Out got: -First must not count runs that never were.
$progress = Join-Path $Out 'last-run.txt'
$groupFile = Join-Path $Out 'group.txt'
if ($First -gt 1) {
    if (-not (Test-Path $progress)) { throw "-First ${First}: no loop to go on with in $Out" }
    $last = [int](Get-Content $progress)
    if ($First -ne $last + 1) { throw "-First ${First}: the loop in $Out stopped after run $last" }
    $before = "$(Get-Content $groupFile -ErrorAction SilentlyContinue)"
    if ($before -ne $Group) { throw "-First ${First}: the loop ran with -Group '$before', not '$Group', in $Out" }
    if ($Measure) {
        $saved = @(Get-ChildItem $Out -Filter '*.txt' | Where-Object { $_.Name -match '^(run|pass)-(\d+)\.txt$' -and [int]$Matches[2] -lt $First }).Count
        if ($saved -ne $last) { throw "-First ${First}: the loop in $Out ran without -Measure, so it did not save the runs that passed" }
    }
    if ($First -gt $Runs) { throw "-First $First is after the last run ($Runs)" }
}
Set-Content $progress ($First - 1)
Set-Content $groupFile $Group

$groups = [ordered]@{}
$failedRuns = 0
$done = $First - 1
$clock = [Diagnostics.Stopwatch]::StartNew()
$longest = 0.0

# Counts a failed run and its checks for the table. Returns the checks: one of its own if the output names none.
function Add-FailedRun([int]$Run, [object[]]$Fails, [string]$NoCheck) {
    $script:failedRuns++
    if (-not $Fails.Count) { $Fails = @([pscustomobject]@{ Key = '(crash or hang)'; Text = $NoCheck; Raw = ''; Values = @() }) }
    foreach ($f in $Fails) {
        if (-not $groups.Contains($f.Key)) {
            $groups[$f.Key] = [pscustomobject]@{ Key = $f.Key; Text = $f.Text; Times = 0; Runs = [System.Collections.Generic.List[int]]::new(); Vals = @() }
        }
        $g = $groups[$f.Key]
        $g.Times++
        if (-not $g.Runs.Contains($Run)) { $g.Runs.Add($Run) }
        for ($k = 0; $k -lt $f.Values.Count; $k++) {
            if ($k -ge $g.Vals.Count) { $g.Vals += ,[System.Collections.Generic.List[double]]::new() }
            $g.Vals[$k].Add($f.Values[$k])
        }
    }
    $Fails
}

# The saved runs in -Out: those before -First belong to this loop, the others to an earlier one or to a run that was cut off.
foreach ($file in Get-ChildItem $Out -Filter '*.txt' | Sort-Object Name) {
    if ($file.Name -notmatch '^(run|pass)-(\d+)\.txt$') { continue }
    $run = [int]$Matches[2]
    if ($run -ge $First) { Remove-Item -LiteralPath $file.FullName; continue }
    if ($Matches[1] -eq 'pass') { continue }
    Add-FailedRun $run @(Get-Content -LiteralPath $file.FullName | ForEach-Object { Read-FailLine $_ } | Where-Object { $_ }) 'no check named' | Out-Null
}
$only = @(if ($Group) { '--group', $Group })
$burners = @()
Push-Location $work
try {
    # A busy process also ends by itself when this one is killed.
    $burn = "`$loop = Get-Process -Id $PID -ErrorAction SilentlyContinue; while (`$loop -and -not `$loop.HasExited) { for (`$i = 0; `$i -lt 1000000; `$i++) { } }"
    for ($n = 0; $n -lt $Load; $n++) { $burners += Start-Process (Get-Process -Id $PID).Path -PassThru -WindowStyle Hidden -ArgumentList '-NoProfile', '-Command', $burn }
    for ($i = $First; $i -le $Runs; $i++) {
        if ($MaxMinutes -and $clock.Elapsed.TotalMinutes + 1.1 * $longest -gt $MaxMinutes) {
            Write-Host "stopped: no time for another run; go on with -First $i"
            break
        }
        $log = Join-Path $Out ('run-{0:D2}.txt' -f $i)
        $sw = [Diagnostics.Stopwatch]::StartNew()
        & $Exe @only *> $log
        $rc = $LASTEXITCODE
        $done++
        $longest = [Math]::Max($longest, $sw.Elapsed.TotalMinutes)
        $text = Get-Content $log
        $fails = @($text | ForEach-Object { Read-FailLine $_ } | Where-Object { $_ })
        if ($rc -ne 0 -or $fails.Count) {
            $fails = @(Add-FailedRun $i $fails "exit code $rc, no check named")
            Set-Content $progress $i
            Write-Host ('run {0}/{1}: FAILED ({2} checks, {3:N0} s), saved {4}' -f $i, $Runs, $fails.Count, $sw.Elapsed.TotalSeconds, $log)
            # A child's crash, or one of the runner itself. An exit code above 255 is an NTSTATUS: a fail-fast gives no crash report.
            $crashed = $rc -notin 0, 1 -or @($fails | Where-Object {
                $_.Key -like '`[runner`]*' -and $_.Text -match '^crashed|^exit code \d{4,} |; 0x[0-9A-F]+ on (?:the main|another) thread' }).Count
            if ($StopOnCrash -and $crashed) {
                Write-Host ("stopped: a crash in run $i" + $(if ($i -lt $Runs) { "; go on with -First $($i + 1)" }))
                break
            }
        } else {
            if ($Measure) { Move-Item $log (Join-Path $Out ('pass-{0:D2}.txt' -f $i)) } else { Remove-Item $log }
            Set-Content $progress $i
            Write-Host ('run {0}/{1}: passed ({2:N0} s)' -f $i, $Runs, $sw.Elapsed.TotalSeconds)
        }
    }
} finally {
    $burners | Stop-Process -Force -ErrorAction SilentlyContinue
    $burners | Wait-Process -ErrorAction SilentlyContinue
    Pop-Location
}

Write-Host ''
Write-Host ('{0} of {1} runs failed. Output of failing runs: {2}' -f $failedRuns, $done, $Out)
if ($groups.Count) {
    $groups.Values | Sort-Object Times -Descending | ForEach-Object {
        $ranges = @($_.Vals | ForEach-Object {
            $mn = ($_ | Measure-Object -Minimum).Minimum; $mx = ($_ | Measure-Object -Maximum).Maximum
            if ($mn -ne $mx) { '{0}..{1}' -f $mn.ToString([Globalization.CultureInfo]::InvariantCulture), $mx.ToString([Globalization.CultureInfo]::InvariantCulture) }
        })
        [pscustomobject]@{
            Times  = $_.Times
            Check  = $_.Key
            Text   = $_.Text
            Range  = $ranges -join '; '
            Runs   = $_.Runs -join ','
        }
    } | Format-Table -AutoSize -Wrap
}
if ($Measure) {
    $found = @(Get-ChildItem $Out -Filter '*.txt' | Where-Object Name -match '^(run|pass)-\d+\.txt$' | Select-String -Pattern $Measure -AllMatches)
    $values = @($found | ForEach-Object { $_.Matches } | ForEach-Object { [double]::Parse($_.Groups[1].Value, [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture) } | Sort-Object)
    if ($values.Count) {
        $at = { param($Part) $values[[Math]::Ceiling($Part * $values.Count) - 1].ToString([Globalization.CultureInfo]::InvariantCulture) }
        Write-Host ('{0} values in {1} of {2} runs: min {3}, median {4}, p90 {5}, max {6}  ({7})' -f $values.Count, @($found.Path | Select-Object -Unique).Count, $done, (& $at 1e-9), (& $at 0.5), (& $at 0.9), (& $at 1), $Measure)
    } else { Write-Host "no run has a value for $Measure" }
}
if ($failedRuns) { exit 1 }
