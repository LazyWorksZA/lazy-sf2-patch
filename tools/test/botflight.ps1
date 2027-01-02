<#
.SYNOPSIS
  Flies the installed game as a joined pilot against a bot host, one flight per run, with screenshots and (optionally) sound.

.DESCRIPTION
  Follow the "Bot flights" steps of the live-test skill (.claude/skills/live-test/SKILL.md): one flight first, and check it.

  Saves the player's state, installs this checkout's build, flies the runs, and restores the state, also after an error. Each run:
  starts lazysf2-bot as a lobby host with the run's mission, joins it, flies -Seconds in the cockpit with autopilot, and quits. After
  each flight flight_log.py reads the log; the batch stops at the first flight whose log shows a problem (-KeepGoing flies on).
  It sends input to the desktop, so use it only with the user's OK. It starts only when no game, bot or Tacview runs and the PC
  has been idle for -Idle seconds. It ends with the flight_compare.py commands that fit the runs.

.PARAMETER Runs
  "name;mission;bot options" each, for example "m3;f4;--radar-mode P,71,39,3". The mission is a file set in -Missions:
  <mission>.msn, <mission>.manifest.txt and <mission>.sidecar.txt.

.PARAMETER Out
  A new folder outside the repo: logs, shots.txt (time of each shot and key), <run>-NN-small.png, <run>.wav, state (the saved state).

.PARAMETER Content
  The content hash the lobby compares: the value of "lobby: build check 0x..." in lazysf2.log of the same game and mod version.

.PARAMETER Keys
  Keys to press in each flight, as "seconds:key,seconds:key" after the autopilot is on, for example '22:f7,30:f7' (F7: the next
  ground object, F6: the next aircraft, F1: the cockpit; keys as in sf2drive.ps1). shots.txt gets the time of each, the game's log
  names the object that each view shows, and flight_compare.py sheet writes both on the shots.
  'seconds:key/milliseconds' holds the key; no shot is taken meanwhile, and each press costs about 0.4 s of shots too. In the chase
  view (F5), Alt+arrows turn the camera round the jet; about 1 s after the last one it swings back to look forward.

.PARAMETER SeatClicks
  Where to click in the lobby to take a seat, as "x,y;x,y" on the 1024 x 768 menu. The default is the second seat of the first
  flight. For another flight click its row first, twice because the lobby can miss a click, and give its -Seat:
  '400,284;400,284;108,348' with -Seat '5,0' is the first seat of AUSTIN in the missions made from f4.

.PARAMETER Seat
  The seat that the clicks must give, as "flight,member" in the log's "seat check" line. The run stops when the log names another.

.PARAMETER Accept
  Presses Accept in the Debrief after each flight, takes a shot before and after it, and prints what the flight added to the pilot
  record (pilot_record.py). Without it the game never writes the record.

.PARAMETER Idle
  Seconds without keyboard or mouse input before it starts. 0 starts at once: only when the user said that they will keep their
  hands off.

.PARAMETER IdleMinutes
  How long it waits for that before it gives up: 8 minutes, or 60 with -Lease.

.PARAMETER Lease
  The machine lease script (acquire and release), on a PC that several agents share. It queues only once the PC is idle, so don't
  take the lease yourself. Needs -LeaseWho, the name to queue under.

.PARAMETER SoundPython
  A python.exe with the packages soundcard and numpy. Without it no sound is recorded.

.EXAMPLE
  .\tools\test\botflight.ps1 -Out <scratch>\run1 -Missions <scratch>\missions -Content 0x28a0558e -Runs 'm1;f4;--radar-mode P,71,39,1','m3;f4;--radar-mode P,71,39,3'
#>
param(
    [Parameter(Mandatory)] [string]$Out,
    [Parameter(Mandatory)] [string]$Missions,
    [Parameter(Mandatory)] [string]$Content,
    [Parameter(Mandatory)] [string[]]$Runs,
    [int]$Seconds = 62,
    [string]$Keys = '',
    [string]$SeatClicks = '108,362',
    [ValidatePattern('^\d+,\d+$')] [string]$Seat = '0,1',
    [switch]$Accept,
    [int]$Idle = 45,
    [int]$IdleMinutes = 0,
    [string]$Lease = '',
    [string]$LeaseWho = '',
    [string]$SoundPython = '',
    [switch]$KeepGoing,
    [string]$GameDir = ''
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
. (Join-Path $repo 'scripts\common.ps1')
. (Join-Path $PSScriptRoot 'botflight-lib.ps1')
$GameDir = Resolve-GameDir $GameDir
$drive = Join-Path $PSScriptRoot 'sf2drive.ps1'
$state = Join-Path $PSScriptRoot 'game-state.ps1'
$botExe = Join-Path $repo 'build\Release\tools\lazysf2-bot.exe'
$log = Join-Path $GameDir 'lazysf2.log'
$saved = Join-Path ([Environment]::GetFolderPath('UserProfile')) 'Saved Games\ThirdWire\StrikeFighters2'
$options = Join-Path $saved 'Options.ini'
$tacview = Join-Path $saved 'Tacview'
$password = 'test'
$script:bot = $null
$gameId = 0   # the process id of the game that this script started
$stateSaved = $false

Add-Type @'
using System; using System.Runtime.InteropServices;
public class IdleTime {
    [StructLayout(LayoutKind.Sequential)] struct Info { public uint size; public uint time; }
    [DllImport("user32.dll")] static extern bool GetLastInputInfo(ref Info i);
    public static double Seconds() {
        Info i = new Info(); i.size = 8; GetLastInputInfo(ref i);
        return unchecked((uint)Environment.TickCount - i.time) / 1000.0;
    }
}
'@

function Read-LogFrom([long]$From) {
    $fs = [IO.File]::Open($log, 'Open', 'Read', 'ReadWrite')
    try { [void]$fs.Seek($From, 'Begin'); (New-Object IO.StreamReader($fs)).ReadToEnd() -split "`r?`n" } finally { $fs.Dispose() }
}
function Wait-Log([string]$Pattern, [int]$Timeout, [long]$From = 0) {
    $end = (Get-Date).AddSeconds($Timeout)
    while ((Get-Date) -lt $end) {
        if (Read-LogFrom $From | Where-Object { $_ -match $Pattern }) { return }
        Start-Sleep -Milliseconds 700
    }
    throw "timeout: $Pattern"
}
function Click([double]$X, [double]$Y, [double]$Settle) {
    & $drive click -X $X -Y $Y | Out-Null
    Start-Sleep -Milliseconds ([int]($Settle * 1000))
}
function Press([string]$Key, [int]$Ms = 0) { if ($Ms) { & $drive hold -Key $Key -Ms $Ms | Out-Null } else { & $drive key -Key $Key | Out-Null } }
function Save-Shot([string]$Name) {
    "$Name $((Get-Date).ToString('HH:mm:ss.fff'))" | Add-Content "$Out\shots.txt"
    & $drive shot -Out "$Out\$Name.png" | Out-Null
}
function Set-Option([string]$Section, [string]$Key, [string]$Value) {
    $inside = $false; $found = 0
    $lines = [IO.File]::ReadAllText($options, [Text.Encoding]::Unicode) -split "`r`n" | ForEach-Object {
        if ($_ -match '^\[(.+)\]') { $inside = $Matches[1] -eq $Section }
        if ($inside -and $_ -match "^$Key=") { $found++; "$Key=$Value" } else { $_ }
    }
    if ($found -ne 1) { throw "Options.ini: [$Section] $Key found $found times" }
    [IO.File]::WriteAllText($options, ($lines -join "`r`n"), [Text.Encoding]::Unicode)
}
function Start-BotHost([string]$Name, [string]$Mission, [string]$Extra) {
    $botArgs = "--serve-lobby 7777 --content $Content --mission `"$Mission.msn`" --world `"$Mission.manifest.txt`" " +
        "--password $password --duration 600 --log `"$Out\bot-$Name.log`" $Extra"
    $script:bot = Start-Process $botExe -ArgumentList $botArgs -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput "$Out\bot-$Name.out.txt" -RedirectStandardError "$Out\bot-$Name.err.txt"
    Start-Sleep 2
    if ($script:bot.HasExited) { throw "the bot stopped at once: see bot-$Name.out.txt" }
}
function Stop-BotHost {
    if ($script:bot -and -not $script:bot.HasExited) { $script:bot.Kill(); [void]$script:bot.WaitForExit(5000) }
    $script:bot = $null
}
function Get-GameId { [int](Get-Process StrikeFighters2 -ErrorAction SilentlyContinue | Select-Object -First 1).Id }
# Accepts the Debrief of the flight that just ended.
function Complete-Debrief([string]$Name) {
    $pilots = Join-Path $saved 'PilotData'
    $old = New-Item -ItemType Directory -Force "$Out\$Name-pilots\before", "$Out\$Name-pilots\after"
    Copy-Item "$pilots\*.plt" $old[0]
    Click 512 520 1   # the second Esc opens the system menu when the first one ended the flight; an empty spot closes it
    Save-Shot "$Name-debrief"
    Click 950 694 4
    Save-Shot "$Name-accepted"
    Copy-Item "$pilots\*.plt" $old[1]
    Show-RecordChange $old[0].FullName $old[1].FullName | Out-Host
}
function Stop-Game([string]$Name, [switch]$Accept) {
    $running = Get-GameId
    if ($running -and $running -ne $gameId) { $script:gameId = 0; throw 'the game that runs now is not the one this script started: left alone' }
    if ($running) {
        $mark = (Get-Item $log).Length
        Press esc; Start-Sleep 1; Press esc; Start-Sleep 9
        if ($Accept) { Wait-Log 'lobby: Debrief: \S+ opens' 30 $mark; Complete-Debrief $Name }
        & $drive stop | Out-Null
        Start-Sleep 5
    } elseif ($Accept) { throw 'the game is gone: there is no Debrief to accept' }
    $script:gameId = 0
    Copy-Item $log "$Out\lazysf2-$Name.log"
}

function Assert-NoGame {
    if (Get-Process StrikeFighters2, lazysf2-bot, Tacview* -ErrorAction SilentlyContinue) { throw 'the game, the bot or Tacview is running' }
}

Assert-NoGame
if (Test-Path "$Out\state") { throw "$Out was used before" }
if (-not (Test-Path $botExe)) { throw 'the bot is missing: run .\build.ps1 first' }
$flights = foreach ($r in $Runs) {
    $name, $mission, $extra = $r -split ';', 3
    $files = Join-Path $Missions $mission
    foreach ($e in 'msn', 'manifest.txt', 'sidecar.txt') { if (-not (Test-Path "$files.$e")) { throw "missing: $files.$e" } }
    python -I (Join-Path $PSScriptRoot 'flight_log.py') "--bot-options=$extra" | ForEach-Object { Write-Warning "${name}: $_" }
    [pscustomobject]@{ Name = $name; Files = $files; Extra = $extra }
}
[void](Get-KeyPlan $Keys -Seconds $Seconds)   # a wrong one stops here, not in the flight
$seatPoints = @(Get-ClickPoints $SeatClicks)
$queue = @{}
if ($Lease) {
    if (-not $LeaseWho) { throw '-Lease needs -LeaseWho' }
    if (-not (Test-Path -LiteralPath $Lease)) { throw "missing: $Lease" }
    $leaseMinutes = 5 + [math]::Ceiling(@($flights).Count * ($Seconds + 150) / 60)
    if ($leaseMinutes -gt 30) { throw "these runs need the machine for $leaseMinutes minutes and a lease lasts 30: split them" }
    # --pid: the lease also ends when this script is killed.
    $queue.Acquire = {
        python $Lease acquire --who $LeaseWho --minutes $leaseMinutes --what 'bot flights' --wait 60 --pid $PID | Out-Host
        $LASTEXITCODE -eq 0
    }
    $queue.Release = { python $Lease release --who $LeaseWho | Out-Host }
}
if (-not $IdleMinutes) { $IdleMinutes = if ($Lease) { 60 } else { 8 } }
$failed = $false
$ours = $false
try {
    Wait-FlightTurn -IdleSeconds { [IdleTime]::Seconds() } -Idle $Idle -Minutes $IdleMinutes @queue
    $ours = $true
    Assert-NoGame   # again: the user can have started it during the wait
    New-Item -ItemType Directory -Force $Out, "$Out\probe" | Out-Null
    $env:LAZYSF2_PROBE_DIR = "$Out\probe"
    & $state save -Out "$Out\state" | Select-Object -Last 1
    $stateSaved = $true
    $before = @(Get-ChildItem $tacview -File -ErrorAction SilentlyContinue | ForEach-Object Name)
    & (Join-Path $repo 'scripts\install.ps1') -GameDir $GameDir | Select-Object -Last 2
    # Silent, by the owner's wish; only a run that records the sound needs it on.
    Set-Option SoundOptions SoundVolume $(if ($SoundPython) { 60 } else { 0 })
    Set-Option SoundOptions SpeechVolume 0
    Set-Option SoundOptions MusicVolume 0
    Set-Option OtherOptions TacviewRecording 1
    Set-Option OtherOptions LobbyAddress '127.0.0.1'
    foreach ($f in $flights) {
        Start-BotHost $f.Name $f.Files $f.Extra
        Start-OwnGame -Start { & $drive start } -CurrentId { Get-GameId } -Id ([ref]$gameId)
        & $drive goto -Screen multiplayer | Out-Null
        Wait-Log 'lobby: connect screen opened' 60
        $mark = (Get-Item $log).Length
        Click 320 283 0.5
        1..8 | ForEach-Object { Press backspace }
        $password.ToCharArray() | ForEach-Object { Press ([string]$_) }
        Click 257 350 1   # Join
        Wait-Log 'lobby: join screen opened' 30 $mark
        Start-Sleep 6
        foreach ($p in $seatPoints) { Click $p.X $p.Y 3 }
        Save-Shot "$($f.Name)-lobby"
        Click 298 576 5; Click 950 694 2   # to the briefing, then Ready
        Wait-Log 'the host launched' 60 $mark
        Wait-Log 'join: welcomed into mission' 90 $mark
        Assert-Seat (Read-LogFrom $mark) $Seat   # the game logs the seat before the welcome
        Press shift+a   # autopilot
        $sound = $null
        if ($SoundPython) {
            "audio $($f.Name) $((Get-Date).ToString('HH:mm:ss.fff'))" | Add-Content "$Out\shots.txt"
            $sound = Start-Process $SoundPython -PassThru -WindowStyle Hidden -RedirectStandardError "$Out\$($f.Name)-sound.err.txt" `
                -ArgumentList "`"$PSScriptRoot\flight_compare.py`" record `"$Out\$($f.Name).wav`" $Seconds"
        }
        $clock = [Diagnostics.Stopwatch]::StartNew()
        $plan = [System.Collections.Generic.List[object]]::new([object[]]@(Get-KeyPlan $Keys))
        for ($i = 1; $clock.Elapsed.TotalSeconds -lt $Seconds; $i++) {
            foreach ($k in Get-DueKeys $plan $clock.Elapsed.TotalSeconds) {
                "key $($f.Name) $((Get-Date).ToString('HH:mm:ss.fff')) $($k.Key)$($k.Ms ? "/$($k.Ms)" : '')" | Add-Content "$Out\shots.txt"
                Press $k.Key $k.Ms
            }
            Save-Shot ('{0}-{1:d2}' -f $f.Name, $i)
        }
        foreach ($k in $plan) { Write-Warning "$($f.Name): the flight ended before $($k.At):$($k.Key) was pressed" }
        if ($sound -and -not $sound.WaitForExit(8000)) { $sound.Kill() }
        Stop-Game $f.Name -Accept:$Accept
        Stop-BotHost
        python -I (Join-Path $PSScriptRoot 'flight_log.py') "--bot-options=$($f.Extra)" "$Out\lazysf2-$($f.Name).log"
        if ($LASTEXITCODE -ne 0) {
            $failed = $true
            if (-not $KeepGoing) { 'stopped: fix the setup before the next flight'; break }
        }
    }
} catch {
    $failed = $true
    "FAILED: $_ $($_.ScriptStackTrace)"
    if ($gameId) { try { Save-Shot 'failed' } catch { "no screenshot: $_" } }
} finally {
    # Every step runs, whatever happens to the others: the player's state must come back and the lease must go.
    $steps = [ordered]@{ 'stop the bot' = { Stop-BotHost } }
    if ($gameId) { $steps['stop the game'] = { Stop-Game 'failed' } }
    if ($stateSaved) {
        $steps['keep the recordings'] = {
            New-Item -ItemType Directory -Force "$Out\tacview" | Out-Null
            Get-ChildItem $tacview -File -ErrorAction SilentlyContinue | Where-Object Name -NotIn $before |
                ForEach-Object { Move-Item -LiteralPath $_.FullName "$Out\tacview\" }
        }
        $steps['restore the state (game-state.ps1 restore)'] = {
            $global:LASTEXITCODE = 0
            & $state restore -From "$Out\state" | Select-Object -Last 4
            if ($LASTEXITCODE) { throw "not everything is back; the saved files are in $Out\state" }
        }
    }
    if ($ours -and $Lease) { $steps['release the lease'] = { & $queue.Release } }
    Invoke-EachStep $steps -Failed ([ref]$failed)
}
$flown = @($flights | Where-Object { Test-Path "$Out\lazysf2-$($_.Name).log" })
if ($flown) { 'compare the shots, rounds and sound with:'; Get-CompareCommands -Out $Out -Flights $flown -Sound:([bool]$SoundPython) }
exit [int]$failed
