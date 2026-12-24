# Tests for game-state.ps1. Uses fake game, Saved Games and local folders in a fresh temp directory only.
$ErrorActionPreference = 'Stop'
$script = Join-Path $PSScriptRoot 'game-state.ps1'
$shell = (Get-Process -Id $PID).Path
$root = Join-Path ([System.IO.Path]::GetTempPath()) "game state's [test] $([guid]::NewGuid().ToString('N').Substring(0,8))"
$script:failures = 0
$idle = 'lazysf2-no-such-process'   # so a game running on this machine does not affect the tests

function Assert-That([bool]$Ok, [string]$What) {
    if (-not $Ok) { $script:failures++; Write-Host "FAIL: $What" }
}
function Set-File([string]$Path, [string]$Text) {
    [void][System.IO.Directory]::CreateDirectory((Split-Path -Parent $Path))
    [System.IO.File]::WriteAllText($Path, $Text)
}
function New-Fixture([string]$Name) {
    $d = Join-Path $root $Name
    $f = @{ Game = "$d\Strike Fighters 2"; Saved = "$d\Saved Games"; Local = "$d\Local"; Out = "$d\backup [1]" }
    foreach ($rel in 'StrikeFighters2.exe', 'StrikeFighters2.ini', 'winmm.dll', 'lazysf2.log', 'lazysf2.manifest.txt',
        'Core\LazySF2PatchNet.dll', 'Core\Flight.dll', 'Menu\LazySF2PatchLobby.cat', 'Objects\readme.txt') {
        Set-File "$($f.Game)\$rel" "game $rel"
    }
    foreach ($rel in 'Options.ini', 'Version.ini', 'PilotData\PilotList.ini', "PilotData\Pilot's Campaign [1].SAV",
        'PilotData\sub\Pilot001.plt', 'Tacview\old [1].acmi') {
        Set-File "$($f.Saved)\$rel" "saved $rel"
    }
    foreach ($rel in 'devices.ini', 'logs\lazysf2-1.log') { Set-File "$($f.Local)\$rel" "local $rel" }
    return $f
}
function Invoke-State([string[]]$Arguments, $Fixture, [string]$Processes = $idle) {
    $all = $Arguments + @('-GameDir', $Fixture.Game, '-SavedDir', $Fixture.Saved, '-LocalDir', $Fixture.Local, '-ProcessNames', $Processes)
    $out = @(& $shell -NoProfile -ExecutionPolicy Bypass -File $script @all 2>&1 | ForEach-Object { "$_" })
    return @{ Code = $LASTEXITCODE; Lines = $out; Text = ($out -join "`n") }
}
function Get-Snapshot($Fixture) {
    $lines = foreach ($dir in $Fixture.Game, $Fixture.Saved, $Fixture.Local) {
        foreach ($file in Get-ChildItem -LiteralPath $dir -Recurse -File -Force) {
            "$($file.FullName) $((Get-FileHash -LiteralPath $file.FullName).Hash)"
        }
    }
    return (@($lines) | Sort-Object) -join "`n"
}
# Changes, deletes and adds files in every group.
function Edit-Fixture($f) {
    foreach ($rel in 'StrikeFighters2.ini', 'winmm.dll', 'lazysf2.log', 'Core\LazySF2PatchNet.dll') { Set-File "$($f.Game)\$rel" 'changed by the test' }
    foreach ($rel in 'lazysf2.manifest.txt', 'Menu\LazySF2PatchLobby.cat') { Remove-Item -LiteralPath "$($f.Game)\$rel" }
    foreach ($rel in 'lazysf2-tacview.log', 'Core\LazySF2PatchTacview.dll', 'Menu\LazySF2PatchExtra.cat') { Set-File "$($f.Game)\$rel" 'added' }
    Set-File "$($f.Saved)\Options.ini" 'changed'
    Set-File "$($f.Saved)\PilotData\Pilot's Campaign [1].SAV" 'changed'
    Remove-Item -LiteralPath "$($f.Saved)\Version.ini"
    Remove-Item -LiteralPath "$($f.Saved)\PilotData\sub" -Recurse
    Set-File "$($f.Saved)\PilotData\new [2]\Pilot002.plt" 'added'
    Set-File "$($f.Saved)\Tacview\new's [2].acmi" 'added'
    Set-File "$($f.Local)\devices.ini" 'changed'
    Remove-Item -LiteralPath "$($f.Local)\logs\lazysf2-1.log"
    Set-File "$($f.Local)\logs\lazysf2-2.log" 'added'
}
$added = 'game\lazysf2-tacview.log', 'game\Core\LazySF2PatchTacview.dll', 'game\Menu\LazySF2PatchExtra.cat',
    'saved\PilotData\new [2]\Pilot002.plt', "saved\Tacview\new's [2].acmi", 'local\logs\lazysf2-2.log'

try {
    # Round trip
    $f = New-Fixture 'round'
    $before = Get-Snapshot $f
    $r = Invoke-State @('save', '-Out', $f.Out) $f
    Assert-That ($r.Code -eq 0) "round: save exits 0: $($r.Text)"
    Edit-Fixture $f
    $r = Invoke-State @('restore', '-From', $f.Out) $f
    Assert-That ($r.Code -eq 0) "round: restore exits 0: $($r.Text)"
    Assert-That ($r.Lines[-1] -match '^restored: \d+ files verified$') "round: last line: $($r.Lines[-1])"
    Assert-That ((Get-Snapshot $f) -eq $before) 'round: folders are as before'
    foreach ($rel in $added) { Assert-That (Test-Path -LiteralPath "$($f.Out)\after\$rel") "round: moved to after\$rel" }
    $changed = @{ 'changed by the test' = 'game\StrikeFighters2.ini', 'game\winmm.dll', 'game\lazysf2.log', 'game\Core\LazySF2PatchNet.dll'
        'changed' = 'saved\Options.ini', "saved\PilotData\Pilot's Campaign [1].SAV", 'local\devices.ini' }
    foreach ($text in $changed.Keys) {
        foreach ($rel in $changed[$text]) {
            $kept = "$($f.Out)\after\$rel"
            Assert-That ((Test-Path -LiteralPath $kept) -and [System.IO.File]::ReadAllText($kept) -ceq $text) "round: the test's version kept in after\$rel"
        }
    }

    # -Out must be new or empty, and outside the repo and the folders being saved
    $f = New-Fixture 'refuse'
    Set-File "$($f.Out)\keep.txt" 'mine'
    $r = Invoke-State @('save', '-Out', $f.Out) $f
    Assert-That ($r.Code -eq 1) "out not empty: save refuses: $($r.Text)"
    Assert-That (@(Get-ChildItem -LiteralPath $f.Out -Force).Count -eq 1) 'out not empty: nothing written'
    $inRepo = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) "game-state-test-$([guid]::NewGuid().ToString('N'))"
    $r = Invoke-State @('save', '-Out', $inRepo) $f
    Assert-That ($r.Code -eq 1) "out in repo: save refuses: $($r.Text)"
    Assert-That (-not (Test-Path -LiteralPath $inRepo)) 'out in repo: not created'
    $r = Invoke-State @('save', '-Out', "$($f.Local)\backup") $f
    Assert-That ($r.Code -eq 1) "out in a saved folder: save refuses: $($r.Text)"

    # Running processes (this PowerShell stands in for the game)
    $self = (Get-Process -Id $PID).ProcessName
    $f = New-Fixture 'running'
    $r = Invoke-State @('save', '-Out', $f.Out) $f $self
    Assert-That ($r.Code -eq 1 -and $r.Text -match 'running') "running: save refuses: $($r.Text)"
    Assert-That (-not (Test-Path -LiteralPath $f.Out)) 'running: save wrote nothing'
    $null = Invoke-State @('save', '-Out', $f.Out) $f
    Edit-Fixture $f
    $edited = Get-Snapshot $f
    $r = Invoke-State @('restore', '-From', $f.Out) $f $self
    Assert-That ($r.Code -eq 1 -and $r.Text -match 'running') "running: restore refuses: $($r.Text)"
    Assert-That ((Get-Snapshot $f) -eq $edited) 'running: restore changed nothing'

    # A damaged or missing copy stops restore before it changes anything
    foreach ($damage in 'corrupt', 'missing') {
        $f = New-Fixture $damage
        $null = Invoke-State @('save', '-Out', $f.Out) $f
        Edit-Fixture $f
        $edited = Get-Snapshot $f
        $copy = "$($f.Out)\saved\PilotData\Pilot's Campaign [1].SAV"
        if ($damage -eq 'corrupt') { Set-File $copy 'SAVED PilotData\Pilot''s Campaign [1].SAV' } else { Remove-Item -LiteralPath $copy }
        $r = Invoke-State @('restore', '-From', $f.Out) $f
        Assert-That ($r.Code -eq 1) "${damage}: restore exits 1: $($r.Text)"
        Assert-That ((Get-Snapshot $f) -eq $edited) "${damage}: nothing changed"
        Assert-That (-not (Test-Path -LiteralPath "$($f.Out)\after")) "${damage}: nothing moved"
    }

    # Restore twice, without overrides the second time: the folders come from state.json
    $f = New-Fixture 'twice'
    $before = Get-Snapshot $f
    $null = Invoke-State @('save', '-Out', $f.Out) $f
    Edit-Fixture $f
    $null = Invoke-State @('restore', '-From', $f.Out) $f
    $first = @(Get-ChildItem -LiteralPath "$($f.Out)\after" -Recurse -File -Force).Count
    $out = @(& $shell -NoProfile -ExecutionPolicy Bypass -File $script restore -From $f.Out -ProcessNames $idle 2>&1)
    Assert-That ($LASTEXITCODE -eq 0 -and "$($out[-1])" -match '^restored: ') "twice: second restore succeeds: $out"
    Assert-That ((Get-Snapshot $f) -eq $before) 'twice: folders are as before'
    Assert-That (@(Get-ChildItem -LiteralPath "$($f.Out)\after" -Recurse -File -Force).Count -eq $first) 'twice: after\ unchanged'

    # What restore does not own is reported, not touched
    $f = New-Fixture 'unrelated'
    $null = Invoke-State @('save', '-Out', $f.Out) $f
    Set-File "$($f.Game)\Objects\new [3].txt" 'not ours'
    Set-File "$($f.Game)\Objects\readme.txt" 'grown by someone else'
    Remove-Item -LiteralPath "$($f.Saved)\Tacview\old [1].acmi"
    $r = Invoke-State @('restore', '-From', $f.Out) $f
    Assert-That ($r.Code -eq 1) "unrelated: restore exits 1: $($r.Text)"
    Assert-That ($r.Lines -contains 'new in the game folder: Objects\new [3].txt') "unrelated: new file reported: $($r.Text)"
    Assert-That ($r.Lines -contains 'size differs in the game folder: Objects\readme.txt') "unrelated: changed file reported: $($r.Text)"
    Assert-That ($r.Lines -contains 'missing Tacview recording: old [1].acmi') "unrelated: lost recording reported: $($r.Text)"
    Assert-That ($r.Lines.Count -eq 3) "unrelated: one line per difference: $($r.Text)"
    Assert-That (Test-Path -LiteralPath "$($f.Game)\Objects\new [3].txt") 'unrelated: new file left alone'

    # Reparse points are not followed
    $f = New-Fixture 'link'
    $elsewhere = Join-Path $root 'elsewhere'
    Set-File "$elsewhere\precious.txt" 'precious'
    $null = Invoke-State @('save', '-Out', $f.Out) $f
    [void](& cmd /c mklink /J "$($f.Saved)\PilotData\linked" $elsewhere)   # New-Item reads brackets in -Target as wildcards in 5.1
    Set-File "$($f.Saved)\Options.ini" 'changed'
    $r = Invoke-State @('restore', '-From', $f.Out) $f
    Assert-That ($r.Code -eq 1 -and $r.Text -match 'reparse point') "link: restore refuses: $($r.Text)"
    Assert-That ((Get-Content -LiteralPath "$($f.Saved)\Options.ini" -Raw) -eq 'changed') 'link: nothing changed'
    Assert-That (Test-Path -LiteralPath "$elsewhere\precious.txt") 'link: target untouched'
    $r = Invoke-State @('save', '-Out', "$($f.Out) again") $f
    Assert-That ($r.Code -eq 1 -and $r.Text -match 'reparse point') "link: save refuses: $($r.Text)"
    [System.IO.Directory]::Delete("$($f.Saved)\PilotData\linked")
}
finally {
    if ($inRepo -and (Test-Path -LiteralPath $inRepo)) { Remove-Item -LiteralPath $inRepo -Recurse -Force }
    if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
}
if ($script:failures) { Write-Host "FAILED ($script:failures)"; exit 1 }
Write-Host 'ALL PASSED'
exit 0
