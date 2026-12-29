<#
.SYNOPSIS
  Runs lazysf2-net-tests several times to catch the checks that fail now and then.

.DESCRIPTION
  Runs build\Release\tools\lazysf2-net-tests.exe -Runs times from build\Release, with LAZYSF2_TEST_VERBOSE unset
  (a failed check prints its own context). Saves the full output of each failing run to -Out as run-NN.txt, and
  prints a table of the checks that failed and how often; crashes at the same place are one row. Does not touch the game or the desktop.

.EXAMPLE
  .\tools\test\net-tests-loop.ps1 -Runs 10
#>
param(
    [int]$Runs = 20,
    [string]$Out = (Join-Path $env:TEMP 'lazysf2-net-tests'),
    [string]$Exe = '',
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
    if ($ok) { Write-Host 'self-test passed'; exit 0 } else { Write-Host 'self-test FAILED'; exit 1 }
}
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$work = Join-Path $repo 'build\Release'
if (-not $Exe) { $Exe = Join-Path $work 'tools\lazysf2-net-tests.exe' }
if (-not (Test-Path $Exe)) { throw "Not built: $Exe (run .\build.ps1)" }
New-Item -ItemType Directory -Force $Out | Out-Null

$groups = [ordered]@{}
$failedRuns = 0
Push-Location $work
try {
    for ($i = 1; $i -le $Runs; $i++) {
        $log = Join-Path $Out ('run-{0:D2}.txt' -f $i)
        $sw = [Diagnostics.Stopwatch]::StartNew()
        & $Exe *> $log
        $rc = $LASTEXITCODE
        $text = Get-Content $log
        $fails = @($text | ForEach-Object { Read-FailLine $_ } | Where-Object { $_ })
        if ($rc -ne 0 -or $fails.Count) {
            $failedRuns++
            if (-not $fails.Count) {
                $fails = @([pscustomobject]@{ Key = '(crash or hang)'; Text = "exit code $rc, no check named"; Raw = ''; Values = @() })
            }
            foreach ($f in $fails) {
                if (-not $groups.Contains($f.Key)) {
                    $groups[$f.Key] = [pscustomobject]@{ Key = $f.Key; Text = $f.Text; Times = 0; Runs = [System.Collections.Generic.List[int]]::new(); Vals = @() }
                }
                $g = $groups[$f.Key]
                $g.Times++
                if (-not $g.Runs.Contains($i)) { $g.Runs.Add($i) }
                for ($k = 0; $k -lt $f.Values.Count; $k++) {
                    if ($k -ge $g.Vals.Count) { $g.Vals += ,[System.Collections.Generic.List[double]]::new() }
                    $g.Vals[$k].Add($f.Values[$k])
                }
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
if ($failedRuns) { exit 1 }
