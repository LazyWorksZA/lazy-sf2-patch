<#
.SYNOPSIS
  Runs every check of a finished build. CI, the Release workflow and people use it. Exit code 1 if any check failed.

.DESCRIPTION
  Expects build\Release (run .\build.ps1 first), except with -SkipSlow. Every check runs, also after a failure. Each prints one
  line (name, ok or FAILED, seconds); the output of a failed check follows its line. The checks: no real user path in a tracked
  text file, tracked text files are valid UTF-8, the Python tests and the PowerShell tests (game-state, botflight-lib, project-objects, the self-test of net-tests-loop) in tools\test, the imports of the netcode DLL and winmm.dll, no shipped DLL importing what Windows 7 does not have, the manual install zip, winmm.dll taking nothing from the
  multiplayer objects, lazysf2-net-tests and the installer helper tests.
  The tests of the tools get a temp folder with a long path, under another name of it, as on CI.

.PARAMETER Retry
  Runs the net tests a second time if they fail: the loopback tests are timing-sensitive on a busy runner.

.PARAMETER Botloop
  Also runs lazysf2-net-tests botloop.

.PARAMETER SkipSlow
  Only the checks that need no build and take seconds.

.EXAMPLE
  .\tools\test\gates.ps1
  .\tools\test\gates.ps1 -Botloop
  .\tools\test\gates.ps1 -SkipSlow
#>
param([switch]$Retry, [switch]$Botloop, [switch]$SkipSlow)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$release = Join-Path $repo 'build\Release'
if (-not $SkipSlow -and -not (Test-Path -LiteralPath $release)) {
    Write-Host "build\Release is missing: run .\build.ps1 first, or use -SkipSlow"
    exit 1
}
# Child scripts get their own process: the ones that enter a VS dev shell change the environment.
$pwsh = (Get-Process -Id $PID).Path
$script:failed = 0

function Invoke-Check([string]$Name, [scriptblock]$Run, [int]$Tries = 1) {
    $clock = [System.Diagnostics.Stopwatch]::StartNew()
    for ($try = 1; $try -le $Tries; $try++) {
        $ErrorActionPreference = 'Continue'   # stderr of a native program is not an error
        $global:LASTEXITCODE = 0
        try { $output = & $Run 2>&1 | Out-String; $ok = $LASTEXITCODE -eq 0 }
        catch { $output = "$_"; $ok = $false }
        if ($ok -or $try -eq $Tries) { break }
        Write-Host $output
        Write-Host '::warning::tests failed once; retrying'
    }
    $result = if ($ok) { 'ok' } else { 'FAILED' }
    Write-Host ('{0,-28} {1,-6} {2,6:N1} s' -f $Name, $result, $clock.Elapsed.TotalSeconds)
    if (-not $ok) { Write-Host $output; $script:failed++ }
}

# A link gives the folder its other name on every PC; short 8.3 names, as on CI, can be off.
$temp = $env:TEMP, $env:TMP
$odd = Join-Path $env:TEMP "lazysf2-gates-$([IO.Path]::GetRandomFileName())"
$long = Join-Path $odd 'a-folder-with-a-long-name-for-the-tests-of-the-tools\and-one-more-inside-it'

Push-Location $repo
try {
    [void](New-Item -ItemType Directory -Force $long)
    $env:TEMP = $env:TMP = (New-Item -ItemType Junction -Path (Join-Path $odd 'LINK~1') -Target $long).FullName
    Invoke-Check 'user paths' { python -I tools/test/user_paths.py }
    Invoke-Check 'UTF-8 text' { python -I tools/test/utf8_text.py }
    Invoke-Check 'test_gates.py' { python -I tools/test/test_gates.py }
    Invoke-Check 'test_mp_hooks.py' { python -I tools/test/test_mp_hooks.py }
    Invoke-Check 'test_catx_pack.py' { python -I tools/test/test_catx_pack.py }
    Invoke-Check 'test_flight_log.py' { python -I tools/test/test_flight_log.py }
    Invoke-Check 'test_flight_compare.py' { python -I tools/test/test_flight_compare.py }
    Invoke-Check 'test_pilot_record.py' { python -I tools/test/test_pilot_record.py }
    Invoke-Check 'test_break_check.py' { python -I tools/test/test_break_check.py }
    Invoke-Check 'test_close_ticket.py' { python -I tools/test/test_close_ticket.py }
    Invoke-Check 'test_pre_push.py' { python -I tools/test/test_pre_push.py }
    Invoke-Check 'test_wait_ci.py' { python -I tools/test/test_wait_ci.py }
    Invoke-Check 'test_review_package.py' { python -I tools/test/test_review_package.py }
    Invoke-Check 'test_release_notes.py' { python -I tools/test/test_release_notes.py }
    Invoke-Check 'test_game_state.ps1' { & $pwsh -NoProfile -File (Join-Path $PSScriptRoot 'test_game_state.ps1') }
    Invoke-Check 'test_botflight_lib.ps1' { & $pwsh -NoProfile -File (Join-Path $PSScriptRoot 'test_botflight_lib.ps1') }
    Invoke-Check 'test_project_objects.ps1' { & $pwsh -NoProfile -File (Join-Path $PSScriptRoot 'test_project_objects.ps1') }
    Invoke-Check 'net-tests-loop self-test' { & $pwsh -NoProfile -File (Join-Path $PSScriptRoot 'net-tests-loop.ps1') -SelfTest }
    if (-not $SkipSlow) {
        $imports = Join-Path $PSScriptRoot 'check-imports.ps1'
        $tests = Join-Path $release 'tools\lazysf2-net-tests.exe'
        Invoke-Check 'test_land.py' { python -I tools/test/test_land.py }
        Invoke-Check 'test_lobby_cat.py' { python -I tools/test/test_lobby_cat.py }
        $env:TEMP, $env:TMP = $temp   # the build tools and the net tests get the normal one
        Invoke-Check 'imports of the netcode DLL' { & $pwsh -NoProfile -File $imports (Join-Path $release 'net\LazySF2PatchNet.dll') }
        Invoke-Check 'imports of winmm.dll' { & $pwsh -NoProfile -File $imports (Join-Path $release 'winmm.dll') -Forbid ws2_32.dll }
        Invoke-Check 'imports against Windows 7' {
            & $pwsh -NoProfile -File (Join-Path $PSScriptRoot 'check-win7-imports.ps1') (Join-Path $release 'winmm.dll') `
                (Join-Path $release 'LazySF2PatchTacview.dll') (Join-Path $release 'net\LazySF2PatchNet.dll')
        }
        Invoke-Check 'manual install zip' { & $pwsh -NoProfile -File (Join-Path $PSScriptRoot 'test_manual_zip.ps1') }
        Invoke-Check 'winmm without multiplayer' { & $pwsh -NoProfile -File (Join-Path $PSScriptRoot 'netdll-undefined.ps1') }
        Push-Location $release
        try {
            Invoke-Check 'net tests' { & $tests } -Tries $(if ($Retry) { 2 } else { 1 })
            if ($Botloop) { Invoke-Check 'net tests botloop' { & $tests botloop } }
        } finally { Pop-Location }
        Invoke-Check 'installer tests' { dotnet test installer/LazyWorks.SF2Patch.Manager.Tests }
    }
} finally {
    Pop-Location
    $env:TEMP, $env:TMP = $temp
    Remove-Item -LiteralPath (Join-Path $odd 'LINK~1') -Force -ErrorAction SilentlyContinue   # the link itself, before the folder
    Remove-Item -LiteralPath $odd -Recurse -Force -ErrorAction SilentlyContinue
    if (Test-Path -LiteralPath $odd) { Write-Host "warning: a test still uses $odd, so it stays" }
}
if ($script:failed) { Write-Host "$($script:failed) check(s) FAILED"; exit 1 }
Write-Host 'all checks ok'
