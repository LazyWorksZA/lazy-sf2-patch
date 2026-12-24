<#
.SYNOPSIS
  Drives SF2 for unattended checks: start, focus, screenshot, switch away and back, stop, and a full flight.

.DESCRIPTION
  A process started from a background shell isn't allowed to take the foreground, so SF2 waits
  "inactive". 'focus' uses a synthetic Alt key press to get past the foreground lock. 'away'
  focuses the taskbar so the game loses focus. 'shot' saves a full-size PNG of the game's monitor, plus <name>-small.png at 1280 px wide.
  'key' takes a key or a chord (shift+f5, ctrl+shift+t): modifiers go down in order, then the key, then release in reverse.
  'hold' holds a chord down for -Ms (default 1500) and, with -Out, takes the screenshot while it is held.
  Key names: a-z, 0-9, f1-f12, numpad0-numpad9, numpadperiod, numpadminus, numpadplus, lshift, lctrl, lalt (shift, ctrl, alt are aliases), esc, enter, space, tab, arrows, backspace, backslash, semicolon, equals, minus.
  This sends input to the desktop session, so use it only with the user's OK. When DxvkLogs is set,
  'start' turns on DXVK's log (written there) and HUD.

  'fly' goes from the main menu to Single Mission, sets Mission Type (-MissionType, default Strike),
  Accepts, clicks Fly! in the hangar, waits -Seconds in the cockpit, presses Esc (which goes straight to
  the debrief), clicks Accept and Exit, and waits for the main menu. (The game starts the flight in the air.) 'run' is start + fly + EXIT on the main menu, and prints the new lazysf2.log and lazysf2-tacview.log lines.
  Screens are recognised by sampling the menus' tan text colour; each wait has a timeout, and on any
  failure 'run' stops the game it started (killing it if it won't close). start and run refuse to touch a game that is already running unless -Force. With -Shots DIR, each stage is saved there.

  'goto -Screen <name>' clicks from the main menu to a screen (main, options, options-gameplay, options-graphics, options-sound,
  options-controls, single-mission, instant-action, campaign, multiplayer, pilot-record); it first waits (up to 90 s) until the main menu is
  showing, so it is safe right after 'start'. 'back -Screen options' clicks the Options Exit button. -Wait overrides the settle
  waits (3 s after a main-menu click, 2 s after a tab click). Then the cursor parks at (300,600).
  'wheel -Delta N [-X vx -Y vy]' moves the cursor to the virtual point (if given) and turns the mouse wheel N notches (positive = up).
  With -Campaign (run only; fly refuses it; -Backup DIR is required, outside the repo and the game folder) 'run' starts
  a NEW campaign instead of a Single Mission and flies its first mission; the debrief returns to the hangar,
  and the script exits from there. Before any input it copies the player's PilotData, Campaigns and Options.ini
  (Saved Games\ThirdWire\StrikeFighters2) to a timestamped folder in -Backup, with a SHA256 list, and restores
  them afterwards, printing 'campaign restore: identical' or the differing files. The backup is never deleted.
  The Campaign screen opens on the Load Campaign tab with the player's own save selected, so Accept is only
  clicked after the Create Campaign tab is verified active (blue text; otherwise it throws). While the game
  does not respond (creating the campaign), no input is sent. The saves are restored only after the game has exited
  (a live folder is renamed aside and removed after the copy worked); if the game is still running after 30 s the restore is skipped and
  run exits 1, as it does for a differing or failed restore.

.EXAMPLE
  .\tools\test\sf2drive.ps1 start; .\tools\test\sf2drive.ps1 focus
  .\tools\test\sf2drive.ps1 shot -Out <scratch>\shot.png               # also writes shot-small.png
  .\tools\test\sf2drive.ps1 key -Key ctrl+shift+t
  .\tools\test\sf2drive.ps1 hold -Key numpad4 -Ms 2000 -Out <scratch>\held.png
  .\tools\test\sf2drive.ps1 run -Seconds 30 -Shots <scratch>\drive   # launch, fly a Strike mission 30 s, debrief, quit; prints the log lines
  .\tools\test\sf2drive.ps1 fly -Seconds 30                             # from the main menu, back to the main menu
  .\tools\test\sf2drive.ps1 goto -Screen options-graphics; .\tools\test\sf2drive.ps1 wheel -Delta -3 -X 600 -Y 400
  .\tools\test\sf2drive.ps1 run -Campaign -Backup <scratch>\campaign-backup -Seconds 30 -Shots <scratch>\drive   # new campaign, first mission; saves restored
#>
param(
    [ValidateSet('start', 'focus', 'shot', 'away', 'stop', 'click', 'key', 'hold', 'fly', 'run', 'goto', 'back', 'wheel')] [string]$Action,
    [double]$X = 0, [double]$Y = 0,
    [string]$Key = '',
    [ValidateSet('main', 'options', 'options-gameplay', 'options-graphics', 'options-sound', 'options-controls', 'single-mission', 'instant-action', 'campaign', 'multiplayer', 'pilot-record')] [string]$Screen = 'main',
    [int]$Delta = 0,   # wheel: notches, positive = up
    [int]$Wait = -1,   # goto/back: seconds to settle after a click (default 3 after a menu click, 2 after a tab click)
    [int]$Ms = 1500,   # hold: how long the chord stays down
    [int]$Seconds = 90,
    [ValidateSet('Strike', 'CloseAirSupport', 'AirDefenseSuppression', 'ArmedRecon', 'AntiShipping', 'Recon')] [string]$MissionType = 'Strike',
    [string]$Shots = '',
    [string]$Out = '',
    [switch]$Force,   # start/run: close a game that is already running (it may be the user's) instead of refusing
    [string]$GameDir = (Split-Path (Get-ItemProperty 'HKLM:\SOFTWARE\WOW6432Node\ThirdWire\Strike Fighters 2').Path),
    [string]$DxvkLogs = '',
    [switch]$Campaign,   # run: start a new campaign and fly its first mission (needs -Backup)
    [string]$Backup = '' # with -Campaign: folder (outside the repo and the game folder) that receives the save backup
)
$ErrorActionPreference = 'Stop'
$game = $GameDir
Add-Type -AssemblyName System.Windows.Forms, System.Drawing

Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class D {
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr v);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, uint dx, uint dy, uint d, UIntPtr extra);
  [DllImport("user32.dll")] public static extern uint MapVirtualKey(uint code, uint type);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  // A synthetic Alt press lets this (background) process pass the foreground lock.
  public static bool Focus(IntPtr h) {
    keybd_event(0x12, 0, 0, UIntPtr.Zero); keybd_event(0x12, 0, 2, UIntPtr.Zero);
    return SetForegroundWindow(h);
  }
}
'@

function Save-Shot($x, $y, $w, $h, $path) {
    $b = New-Object System.Drawing.Bitmap $w, $h
    $g = [System.Drawing.Graphics]::FromImage($b)
    $g.CopyFromScreen($x, $y, 0, 0, (New-Object System.Drawing.Size $w, $h))
    $b.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $small = Join-Path (Split-Path $path) (([System.IO.Path]::GetFileNameWithoutExtension($path)) + '-small.png')
    $sh = [int]($h * 1280 / $w)
    $s = New-Object System.Drawing.Bitmap 1280, $sh
    $sg = [System.Drawing.Graphics]::FromImage($s)
    $sg.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $sg.DrawImage($b, 0, 0, 1280, $sh); $sg.Dispose()
    $s.Save($small, [System.Drawing.Imaging.ImageFormat]::Png)
    $s.Dispose(); $g.Dispose(); $b.Dispose()
    return $small
}
[void][D]::SetProcessDpiAwarenessContext([IntPtr](-4))

function Get-GameWindow {
    $p = Get-Process StrikeFighters2 -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $p) { throw 'game not running' }
    $p.Refresh(); return $p.MainWindowHandle
}

$scan = @{ esc = 0x01; enter = 0x1C; space = 0x39; tab = 0x0F; up = 0x48; down = 0x50; left = 0x4B; right = 0x4D; backspace = 0x0E; equals = 0x0D; minus = 0x0C; backslash = 0x2B; semicolon = 0x27
           f1 = 0x3B; f2 = 0x3C; f3 = 0x3D; f4 = 0x3E; f5 = 0x3F; f6 = 0x40; f7 = 0x41; f8 = 0x42; f9 = 0x43; f10 = 0x44; f11 = 0x57; f12 = 0x58
           lshift = 0x2A; lctrl = 0x1D; lalt = 0x38; numpadperiod = 0x53; numpadminus = 0x4A; numpadplus = 0x4E
           '1' = 0x02; '2' = 0x03; '3' = 0x04; '4' = 0x05; '5' = 0x06; '6' = 0x07; '7' = 0x08; '8' = 0x09; '9' = 0x0A; '0' = 0x0B
           q = 0x10; w = 0x11; e = 0x12; r = 0x13; t = 0x14; y = 0x15; u = 0x16; i = 0x17; o = 0x18; p = 0x19
           a = 0x1E; s = 0x1F; d = 0x20; f = 0x21; g = 0x22; h = 0x23; j = 0x24; k = 0x25; l = 0x26
           z = 0x2C; x = 0x2D; c = 0x2E; v = 0x2F; b = 0x30; n = 0x31; m = 0x32 }
# The numpad digits are not extended keys: numpad0..9 = 0x52 0x4F 0x50 0x51 0x4B 0x4C 0x4D 0x47 0x48 0x49.
$np = 0x52, 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49
for ($i = 0; $i -lt 10; $i++) { $scan["numpad$i"] = $np[$i] }
$alias = @{ shift = 'lshift'; ctrl = 'lctrl'; alt = 'lalt' }
function Get-KeyCode([string]$name) {
    $k = $name.Trim().ToLower()
    if ($alias.ContainsKey($k)) { $k = $alias[$k] }
    if (-not $scan.ContainsKey($k)) { throw "unknown key '$name'" }
    return $k
}
function Send-KeyEvent([string]$k, [bool]$up) {
    # KEYEVENTF_SCANCODE (8), plus KEYEVENTF_EXTENDEDKEY (1) for the arrow keys, plus KEYEVENTF_KEYUP (2).
    $ext = if ($k -in 'up', 'down', 'left', 'right') { 1 } else { 0 }
    $f = 8 -bor $ext; if ($up) { $f = $f -bor 2 }
    [D]::keybd_event(0, [byte]$scan[$k], $f, [UIntPtr]::Zero)
}
function Get-Chord([string]$chord) { @($chord -split '\+' | ForEach-Object { Get-KeyCode $_ }) }
function Press-Chord([string[]]$keys) { foreach ($k in $keys) { Send-KeyEvent $k $false; Start-Sleep -Milliseconds 40 } }
function Release-Chord([string[]]$keys) { for ($i = $keys.Count - 1; $i -ge 0; $i--) { Send-KeyEvent $keys[$i] $true; Start-Sleep -Milliseconds 40 } }
function Send-Key([string]$name) {
    $keys = Get-Chord $name
    Press-Chord $keys; Start-Sleep -Milliseconds 80
    Release-Chord $keys; Start-Sleep -Milliseconds 120
}
function Move-Virtual([double]$vx, [double]$vy) {
    $r = New-Object D+RECT; [void][D]::GetWindowRect((Get-GameWindow), [ref]$r)
    [void][D]::SetCursorPos([int]($r.L + $vx * ($r.R - $r.L) / 1024), [int]($r.T + $vy * ($r.B - $r.T) / 768))
}
$script:GateClicks = $false   # set in campaign mode: no click while the game is not responding
function Wait-Responding([int]$timeout = 180) {
    $end = (Get-Date).AddSeconds($timeout)
    while ($true) {
        $p = Get-Process StrikeFighters2 -ErrorAction SilentlyContinue | Select-Object -First 1
        if (-not $p) { throw 'game exited while waiting for it to respond' }
        $p.Refresh(); if ($p.Responding) { return }
        if ((Get-Date) -gt $end) { throw "game still not responding after ${timeout}s" }
        Start-Sleep -Seconds 1
    }
}
function Click-Virtual([double]$vx, [double]$vy) {
    if ($script:GateClicks) { Wait-Responding }
    $r = New-Object D+RECT; [void][D]::GetWindowRect((Get-GameWindow), [ref]$r)
    $sx = [int]($r.L + $vx * ($r.R - $r.L) / 1024); $sy = [int]($r.T + $vy * ($r.B - $r.T) / 768)
    [void][D]::SetCursorPos($sx - 6, $sy - 4); Start-Sleep -Milliseconds 120   # a small move first, so the game sees motion
    [void][D]::SetCursorPos($sx, $sy); Start-Sleep -Milliseconds 150
    [D]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 80
    [D]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 200
}

# ---- screen detection and the flight driver -------------------------------------------------
$logPath = Join-Path $game 'lazysf2.log'
$tvLogPath = Join-Path $game 'lazysf2-tacview.log'   # the Tacview exporter DLL's own log
function Get-FileLength([string]$path) { if (Test-Path $path) { (Get-Item $path).Length } else { 0 } }
# A mark is "<lazysf2.log length>,<lazysf2-tacview.log length>".
function Get-LogLength { "$(Get-FileLength $logPath),$(Get-FileLength $tvLogPath)" }
function Read-FileFrom([string]$path, [long]$from) {
    if (-not (Test-Path $path)) { return @() }
    $fs = [System.IO.File]::Open($path, 'Open', 'Read', 'ReadWrite')
    try {
        if ($from -gt $fs.Length) { $from = 0 }
        [void]$fs.Seek($from, 'Begin')
        (New-Object System.IO.StreamReader($fs)).ReadToEnd() -split "`r?`n" | Where-Object { $_ }
    } finally { $fs.Dispose() }
}
# New lines of both logs since the mark; the exporter's lines come after the patch's.
function Read-LogFrom([string]$mark) {
    $m = $mark -split ','
    $tvFrom = if ($m.Count -gt 1) { [long]$m[1] } else { 0 }
    Read-FileFrom $logPath ([long]$m[0])
    Read-FileFrom $tvLogPath $tvFrom
}
function Get-Frame {   # the game's monitor as a 1280x720 bitmap (the same space as the half-size shots)
    $scr = [System.Windows.Forms.Screen]::FromHandle((Get-GameWindow)).Bounds
    $b = New-Object System.Drawing.Bitmap $scr.Width, $scr.Height
    $g = [System.Drawing.Graphics]::FromImage($b); $g.CopyFromScreen($scr.X, $scr.Y, 0, 0, $scr.Size); $g.Dispose()
    $s = New-Object System.Drawing.Bitmap $b, 1280, 720; $b.Dispose(); return $s
}
function Count-Tan($bmp, $x0, $y0, $x1, $y1) {   # pixels of the menus' tan text colour in a 1280x720 rectangle
    $n = 0
    for ($y = $y0; $y -lt $y1; $y++) { for ($x = $x0; $x -lt $x1; $x++) {
        $c = $bmp.GetPixel($x, $y)
        if ($c.R -gt 170 -and $c.G -gt 160 -and $c.B -gt 80 -and $c.B -lt 170 -and ($c.R - $c.B) -gt 50 -and [math]::Abs($c.R - $c.G) -lt 25) { $n++ } } }
    $n
}
function Get-Screen {   # 'main', 'single', 'hangar', 'debrief' or 'other'
    $f = Get-Frame
    try {
        if ((Count-Tan $f 850 215 1130 260) -gt 150) { return 'main' }       # "Instant Action"
        if ((Count-Tan $f 1040 100 1165 125) -gt 60 -or (Count-Tan $f 750 100 885 125) -gt 60) { return 'single' }   # "Load Mission" or "Create Mission" tab (the selected one is blue)
        if ((Count-Tan $f 100 565 180 588) -gt 60) { return 'hangar' }       # "Loadout"
        if ((Count-Tan $f 520 100 580 125) -gt 8 -or (Count-Tan $f 55 640 110 662) -gt 30) { return 'debrief' }   # "Stats" tab or "Refly" (Exit shares Refly's spot, but its screens match first)
        return 'other'
    } finally { $f.Dispose() }
}
function Save-Stage([string]$dir, [string]$name) {
    if (-not $dir) { return }
    New-Item -ItemType Directory -Force $dir | Out-Null
    $scr = [System.Windows.Forms.Screen]::FromHandle((Get-GameWindow)).Bounds
    [void](Save-Shot $scr.X $scr.Y $scr.Width $scr.Height (Join-Path $dir "$name.png"))
}
function Wait-Screen([string]$want, [int]$timeout, [string]$dir, [string]$name) {
    $end = (Get-Date).AddSeconds($timeout)
    while ((Get-Date) -lt $end) {
        if (-not (Get-Process StrikeFighters2 -ErrorAction SilentlyContinue)) { throw "game exited while waiting for '$want'" }
        if ((Get-Screen) -eq $want) { Start-Sleep -Milliseconds 500; Save-Stage $dir $name; return }
        Start-Sleep -Milliseconds 700
    }
    Save-Stage $dir "$name-TIMEOUT"; throw "timed out after ${timeout}s waiting for the '$want' screen"
}
# Awards (e.g. a Purple Heart from an earlier flight) show one per visit on the way to the Single Mission screen;
# a click dismisses each. Click through them for up to 60 s until the Single Mission screen shows.
function Skip-Awards([string]$target = 'single') {
    $end = (Get-Date).AddSeconds(60)
    while ((Get-Date) -lt $end -and (Get-Screen) -ne $target) {
        Start-Sleep -Seconds 2
        if ((Get-Screen) -eq 'other') { Click-Virtual 512 700 }
    }
}
function Fly-Mission([int]$secs, [string]$dir, [string]$type) {
    [void][D]::Focus((Get-GameWindow))
    Wait-Screen 'main' 90 $dir '1-main'
    $mark = Get-LogLength
    Click-Virtual 790 330   # Single Mission
    Skip-Awards
    Wait-Screen 'single' 30 $dir '2-single-mission'
    Click-Virtual 653 120   # Create Mission tab
    # Mission Type dropdown: open it, then click the wanted row (rows are 15 px apart in the 1280x720 space).
    $types = 'Strike', 'CloseAirSupport', 'AirDefenseSuppression', 'ArmedRecon', 'AntiShipping', 'Recon'
    Click-Virtual 868 310
    Click-Virtual 800 ((313 + 15 * [array]::IndexOf($types, $type)) * 768 / 720)
    Start-Sleep -Milliseconds 500; Save-Stage $dir '3-mission-type'
    Click-Virtual 976 694   # Accept
    Wait-Screen 'hangar' 60 $dir '4-hangar'
    Fly-Flight $secs $dir $mark
    Click-Virtual 950 695   # Accept: back to the Single Mission screen
    Skip-Awards
    Wait-Screen 'single' 40 $dir '8-single-mission'
    Click-Virtual 48 694    # Exit: back to the main menu
    Wait-Screen 'main' 40 $dir '9-back-at-main'
}
# From the hangar: Fly!, wait for the flight to start, fly $secs, Esc, and wait for the debrief. Shared by Single Mission and Campaign.
function Fly-Flight([int]$secs, [string]$dir, [string]$mark) {
    Click-Virtual 960 694   # Fly!
    # The Tacview line marks the flight starting; without it (recording off) fall back to a fixed wait.
    $end = (Get-Date).AddSeconds(180); $started = $false
    while ((Get-Date) -lt $end) {
        if ((Read-LogFrom $mark) -match 'tacview: recording to') { $started = $true; break }
        if (-not (Get-Process StrikeFighters2 -ErrorAction SilentlyContinue)) { throw 'game exited while loading' }
        Start-Sleep -Milliseconds 700
    }
    if (-not $started) { Write-Warning 'no "tacview: recording to" line within 180 s; assuming the flight started' }
    Start-Sleep -Seconds 2; Save-Stage $dir '5-flight-start'
    Start-Sleep -Seconds $secs; Save-Stage $dir '6-flight-end'
    if ($script:GateClicks) { Wait-Responding }
    Send-Key esc   # in flight Esc goes straight to the debrief
    Wait-Screen 'debrief' 40 $dir '7-debrief'
}

# ---- campaign mode: save backup, restore and the flow ---------------------------------------
function Get-SavedGames {
    $v = (Get-ItemProperty 'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders' -ErrorAction SilentlyContinue).'{4C5C32FF-BB9D-43B0-B5B4-2D72E54EAAA4}'
    if ($v) { [Environment]::ExpandEnvironmentVariables($v) } else { Join-Path $env:USERPROFILE 'Saved Games' }
}
function Test-PathUnder([string]$path, [string]$root) {
    $a = [System.IO.Path]::GetFullPath($path).TrimEnd('\') + '\'
    $b = [System.IO.Path]::GetFullPath($root).TrimEnd('\') + '\'
    $a.StartsWith($b, [StringComparison]::OrdinalIgnoreCase)
}
function Get-SaveHashes([string]$base) {   # relative path -> SHA256 of every file in PilotData, Campaigns and Options.ini
    $h = @{}
    foreach ($n in 'PilotData', 'Campaigns', 'Options.ini') {
        $p = Join-Path $base $n
        if (-not (Test-Path -LiteralPath $p)) { continue }
        $files = if ((Get-Item -LiteralPath $p -Force).PSIsContainer) { Get-ChildItem -LiteralPath $p -Recurse -File -Force } else { Get-Item -LiteralPath $p -Force }
        foreach ($f in $files) { $h[$f.FullName.Substring($base.Length).TrimStart('\')] = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash }
    }
    $h
}
function Backup-Saves {
    $base = Join-Path (Get-SavedGames) 'ThirdWire\StrikeFighters2'
    if (-not (Test-Path -LiteralPath $base)) { throw "no saves folder at $base" }
    $dst = Join-Path $Backup (Get-Date -Format 'yyyyMMdd-HHmmss')
    New-Item -ItemType Directory -Path $dst | Out-Null
    foreach ($n in 'PilotData', 'Campaigns', 'Options.ini') {
        $p = Join-Path $base $n
        if (Test-Path -LiteralPath $p) { Copy-Item -LiteralPath $p -Destination (Join-Path $dst $n) -Recurse -Force }
    }
    $hashes = Get-SaveHashes $base
    $hashes.GetEnumerator() | Sort-Object Name | ForEach-Object { "$($_.Value)  $($_.Name)" } | Set-Content -LiteralPath (Join-Path $dst 'sha256.txt')
    Write-Host "campaign backup: $dst ($($hashes.Count) files)"
    [pscustomobject]@{ Base = $base; Dir = $dst; Hashes = $hashes }
}
$script:RestoreProblem = $false   # set by a DIFFERS result or a failed or skipped restore; makes run exit 1
function Restore-Saves($bk) {   # never deletes the live folder first: it is renamed aside until the copy has worked
    try {
        $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
        foreach ($n in 'PilotData', 'Campaigns') {
            $t = Join-Path $bk.Base $n
            $s = Join-Path $bk.Dir $n
            $old = $null
            if (Test-Path -LiteralPath $t) {
                $old = "$t.sf2drive-old-$stamp"
                Rename-Item -LiteralPath $t -NewName (Split-Path $old -Leaf)
            }
            try {
                if (Test-Path -LiteralPath $s) { Copy-Item -LiteralPath $s -Destination $t -Recurse -Force }
            } catch {
                $script:RestoreProblem = $true
                Write-Warning "restoring $n failed: $_"
                if ($old) {
                    try {
                        if (Test-Path -LiteralPath $t) { Remove-Item -LiteralPath $t -Recurse -Force }
                        Rename-Item -LiteralPath $old -NewName $n
                        Write-Warning "the previous $n folder was put back"
                    } catch { Write-Warning "could not put $old back: $_" }
                }
                throw
            }
            if ($old) {
                try { Remove-Item -LiteralPath $old -Recurse -Force }
                catch { $script:RestoreProblem = $true; Write-Warning "could not remove $old (a copy of what the test wrote, not your data): $_" }
            }
        }
        $s = Join-Path $bk.Dir 'Options.ini'
        if (Test-Path -LiteralPath $s) { Copy-Item -LiteralPath $s -Destination (Join-Path $bk.Base 'Options.ini') -Force }
        $now = Get-SaveHashes $bk.Base
        $diff = @(@($bk.Hashes.Keys) + @($now.Keys) | Sort-Object -Unique | Where-Object { $bk.Hashes[$_] -ne $now[$_] })
        if ($diff.Count -eq 0) { 'campaign restore: identical' }
        else { $script:RestoreProblem = $true; "campaign restore: DIFFERS in $($diff.Count) file(s):"; $diff }
    } catch { $script:RestoreProblem = $true; Write-Warning "campaign restore FAILED: $_ (the backup is intact at $($bk.Dir))" }
}
function Wait-Stable([int]$stable = 5, [int]$timeout = 180) {   # no input at all until the process responds for $stable s in a row
    $end = (Get-Date).AddSeconds($timeout); $ok = 0
    while ($ok -lt $stable) {
        if ((Get-Date) -gt $end) { throw "game not responding steadily within ${timeout}s" }
        $p = Get-Process StrikeFighters2 -ErrorAction SilentlyContinue | Select-Object -First 1
        if (-not $p) { throw 'game exited while creating the campaign' }
        $p.Refresh()
        if ($p.Responding) { $ok++ } else { $ok = 0 }
        Start-Sleep -Seconds 1
    }
}
function Assert-CreateTab($dir) {   # never Accept on the Load Campaign tab: it would load the player's own campaign
    $f = Get-Frame
    try {
        $create = Count-Tan $f 740 100 895 125   # active tab text is blue, inactive tan
        $load = Count-Tan $f 1035 100 1170 125
    } finally { $f.Dispose() }
    if ($create -ge 20 -or $load -le 60) {
        Save-Stage $dir 'campaign-tab-NOT-CREATE'
        throw "Create Campaign tab not verified active (tan in Create box $create, in Load box $load); not clicking Accept"
    }
}
function Test-CampaignScreen {   # the Create Campaign tab text is tan while the Load tab is active (the screen opens on Load); tan in either state
    $f = Get-Frame
    try { (Count-Tan $f 740 100 895 125) -gt 60 } finally { $f.Dispose() }
}
function Wait-CampaignScreen([int]$timeout, [string]$dir, [string]$name) {
    $end = (Get-Date).AddSeconds($timeout)
    while ((Get-Date) -lt $end) {
        if (-not (Get-Process StrikeFighters2 -ErrorAction SilentlyContinue)) { throw "game exited while waiting for the Campaign screen" }
        if (Test-CampaignScreen) { Start-Sleep -Milliseconds 500; Save-Stage $dir $name; return }
        Start-Sleep -Milliseconds 700
    }
    Save-Stage $dir "$name-TIMEOUT"; throw "timed out after ${timeout}s waiting for the Campaign screen"
}
function Fly-Campaign([int]$secs, [string]$dir) {
    $script:GateClicks = $true
    [void][D]::Focus((Get-GameWindow))
    Wait-Screen 'main' 90 $dir 'c1-main'
    $mark = Get-LogLength
    Click-Virtual 790 404   # Campaign
    Wait-CampaignScreen 30 $dir 'c2-campaign'
    Click-Virtual 653 120   # Create Campaign tab
    Start-Sleep -Milliseconds 1500
    Assert-CreateTab $dir
    Save-Stage $dir 'c3-create-tab'
    Click-Virtual 976 694   # Accept -> save-name popup
    Start-Sleep -Seconds 3; Save-Stage $dir 'c4-savename'
    Click-Virtual 562 446   # popup Accept
    Wait-Stable 5 180       # the game creates the campaign and may not respond for a while: send nothing
    # The campaign intro is a text panel over a picture ('other'); with no intro the hangar shows directly.
    $end = (Get-Date).AddSeconds(60); $s = ''
    while ((Get-Date) -lt $end) { $s = Get-Screen; if ($s -in 'other', 'hangar') { break }; Start-Sleep -Seconds 1 }
    Save-Stage $dir 'c5-intro'
    if ($s -eq 'other') { Click-Virtual 512 700 }
    Wait-Screen 'hangar' 60 $dir 'c6-hangar'
    Fly-Flight $secs $dir $mark
    Click-Virtual 950 695   # Accept: back to the hangar (next mission)
    Skip-Awards 'hangar'
    Wait-Screen 'hangar' 40 $dir 'c8-hangar-next'
    Click-Virtual 48 694    # Exit: back to the main menu
    Wait-Screen 'main' 40 $dir 'c9-back-at-main'
}
# Virtual click points (1024 x 768) per screen: the main-menu button, then an Options tab if any.
$menuButton = @{ options = 790, 600; 'single-mission' = 790, 330; 'instant-action' = 790, 254; campaign = 790, 404; multiplayer = 790, 478; 'pilot-record' = 790, 545 }   # 1.3: the Multiplayer button moves Pilot Record and Options down
$optionsTab = @{ gameplay = 597; graphics = 711; sound = 824; controls = 938 }
function Go-Screen([string]$name, [int]$wait) {
    [void][D]::Focus((Get-GameWindow))
    Wait-Screen 'main' 90 '' ''   # the main menu must be clickable; right after 'start' it is not for about 12 s
    if ($name -ne 'main') {
        $page = if ($name -like 'options-*') { $name.Substring(8) } else { '' }
        $btn = if ($page) { $menuButton['options'] } else { $menuButton[$name] }
        Click-Virtual $btn[0] $btn[1]
        Start-Sleep -Seconds $(if ($wait -ge 0) { $wait } else { 3 })
        if ($page) {
            Click-Virtual $optionsTab[$page] 120
            Start-Sleep -Seconds $(if ($wait -ge 0) { $wait } else { 2 })
        }
    }
    Move-Virtual 300 600
}
function Stop-Game([int]$OnlyId = 0) {
    Get-Process StrikeFighters2 -ErrorAction SilentlyContinue | Where-Object { -not $OnlyId -or $_.Id -eq $OnlyId } | ForEach-Object {
        [void]$_.CloseMainWindow()
        if (-not $_.WaitForExit(15000)) { Stop-Process -Id $_.Id -Force; 'force-stopped' } else { 'stopped' } }
}
function Assert-NoGame {   # never touch a game this script did not start, unless -Force
    $p = Get-Process StrikeFighters2 -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $p) { return }
    if (-not $Force) { throw "a game is already running (pid $($p.Id), started $($p.StartTime)); close it, or pass -Force" }
    Stop-Game | Out-Null
}
function Start-Game {
    Assert-NoGame
    Start-Process "$game\StrikeFighters2.exe" -WorkingDirectory $game | Out-Null
    for ($i = 0; $i -lt 60; $i++) {
        Start-Sleep 1; $p = Get-Process StrikeFighters2 -ErrorAction SilentlyContinue
        if ($p) { $p.Refresh(); if ($p.MainWindowHandle -ne 0) { break } }
    }
}

if ($Campaign) {
    if ($Action -notin 'fly', 'run') { throw '-Campaign applies to run only (fly -Campaign is not supported: use run -Campaign)' }
    if (-not $Backup) { throw '-Campaign needs -Backup <dir> (outside the repo and the game folder)' }
    $repoRoot = Split-Path (Split-Path $PSScriptRoot)
    foreach ($root in $repoRoot, $game) {
        if (Test-PathUnder $Backup $root) { throw "-Backup must be outside $root" }
        if (Test-PathUnder $root $Backup) { throw "-Backup must not contain $root" }
    }
    $Backup = [System.IO.Path]::GetFullPath($Backup)
}

switch ($Action) {
    'start' {
        if ($DxvkLogs) {
            $env:DXVK_LOG_PATH = $DxvkLogs
            $env:DXVK_HUD = 'devinfo,fps,api'
        }
        Start-Game
        "started, window=$((Get-GameWindow))"
    }
    'focus' { $h = Get-GameWindow; "focus: $([D]::Focus($h)), foreground is game: $([D]::GetForegroundWindow() -eq $h)" }
    'away' {
        # Focus the taskbar (a harmless, always-present window), so the game loses focus.
        $tray = [D]::FindWindow('Shell_TrayWnd', $null)
        "away: $([D]::Focus($tray)), foreground is game: $([D]::GetForegroundWindow() -eq (Get-GameWindow))"
    }
    'shot' {
        $h = Get-GameWindow; $r = New-Object D+RECT; [void][D]::GetWindowRect($h, [ref]$r)
        # Capture the monitor the game is on (fall back to the primary if minimised off-screen).
        $scr = [System.Windows.Forms.Screen]::FromHandle($h).Bounds
        $small = Save-Shot $scr.X $scr.Y $scr.Width $scr.Height $Out; "shot: $Out, $small window=($($r.L),$($r.T))-($($r.R),$($r.B)) screen=$scr"
    }
    'click' { [void][D]::Focus((Get-GameWindow)); Click-Virtual $X $Y; "click: virtual ($X,$Y)" }
    'key' { [void][D]::Focus((Get-GameWindow)); Send-Key $Key; "key: $Key" }
    'hold' {
        [void][D]::Focus((Get-GameWindow))
        $keys = Get-Chord $Key
        $small = ''
        Press-Chord $keys
        try {
            if ($Out) {
                Start-Sleep -Milliseconds ([math]::Max(0, $Ms - 300))
                $scr = [System.Windows.Forms.Screen]::FromHandle((Get-GameWindow)).Bounds
                $small = Save-Shot $scr.X $scr.Y $scr.Width $scr.Height $Out
                Start-Sleep -Milliseconds 300
            } else { Start-Sleep -Milliseconds $Ms }
        } finally { Release-Chord $keys }
        "hold: $Key for $Ms ms" + $(if ($Out) { ", shot: $Out, $small" } else { '' })
    }
    'stop' { Stop-Game }
    'goto' { Go-Screen $Screen $Wait; "goto: $Screen" }
    'back' {
        if ($Screen -ne 'options') { throw "back: only -Screen options is supported" }
        [void][D]::Focus((Get-GameWindow)); Click-Virtual 62 694
        Start-Sleep -Seconds $(if ($Wait -ge 0) { $Wait } else { 3 }); Move-Virtual 300 600
        'back: options'
    }
    'wheel' {
        [void][D]::Focus((Get-GameWindow))
        if ($PSBoundParameters.ContainsKey('X') -or $PSBoundParameters.ContainsKey('Y')) { Move-Virtual $X $Y; Start-Sleep -Milliseconds 150 }
        $dir = [math]::Sign($Delta)
        for ($i = 0; $i -lt [math]::Abs($Delta); $i++) {
            [D]::mouse_event(0x0800, 0, 0, [BitConverter]::ToUInt32([BitConverter]::GetBytes([int]($dir * 120)), 0), [UIntPtr]::Zero); Start-Sleep -Milliseconds 80
        }
        "wheel: $Delta at ($X,$Y)"
    }
    'fly' {
        if ($Campaign) { throw 'fly -Campaign is not supported: use run -Campaign, which starts and stops its own game' }
        Fly-Mission $Seconds $Shots $MissionType; 'fly: done, back at the main menu'
    }
    'run' {
        $ok = $false
        $mark = Get-LogLength
        $mine = 0
        $bk = $null
        try {
            if ($Campaign) { Assert-NoGame; $bk = Backup-Saves }
            Start-Game
            $mine = (Get-Process StrikeFighters2 -ErrorAction SilentlyContinue | Select-Object -First 1).Id
            if ($Campaign) { Fly-Campaign $Seconds $Shots } else { Fly-Mission $Seconds $Shots $MissionType }
            Click-Virtual 894 654   # EXIT on the main menu
            $p = Get-Process StrikeFighters2 -ErrorAction SilentlyContinue
            if ($p -and -not $p.WaitForExit(20000)) { Save-Stage $Shots '10-quit-TIMEOUT'; throw 'game did not quit after EXIT' }
            $ok = $true; 'run: done, the game quit from the main menu'
        }
        catch { Write-Warning "run failed: $_" }
        finally {
            if ($mine) { try { $r = Stop-Game $mine; if ($r) { "cleanup: $r" } } catch { Write-Warning "stopping the game failed: $_" } }
            if ($bk) {
                $end = (Get-Date).AddSeconds(30)
                # Campaign runs refuse a running game first, so any StrikeFighters2 left is the one this run started.
                $alive = { if ($mine) { Get-Process -Id $mine -ErrorAction SilentlyContinue } else { Get-Process StrikeFighters2 -ErrorAction SilentlyContinue } }
                while ((& $alive) -and (Get-Date) -lt $end) { Start-Sleep -Milliseconds 500 }
                if (& $alive) {
                    $script:RestoreProblem = $true
                    Write-Warning "campaign restore SKIPPED: the game is still running; the backup is intact at $($bk.Dir)"
                } else { Restore-Saves $bk }   # only after the game has exited
            }
        }
        '--- new lazysf2.log and lazysf2-tacview.log lines ---'
        Read-LogFrom $mark
        if (-not $ok -or $script:RestoreProblem) { exit 1 }
    }
}
