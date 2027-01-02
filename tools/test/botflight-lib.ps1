# Functions of botflight.ps1 that need no game. Tests: test_botflight_lib.ps1.

# Waits until the PC has been idle for $Idle seconds, then queues for the machine with $Acquire (true: it is ours). If the PC is in
# use again by then, gives the machine back with $Release and starts over: nobody waits for this flight while a person works.
function Wait-FlightTurn {
    param(
        [Parameter(Mandatory)] [scriptblock]$IdleSeconds,
        [Parameter(Mandatory)] [double]$Idle,
        [Parameter(Mandatory)] [double]$Minutes,
        [scriptblock]$Acquire,
        [scriptblock]$Release,
        [int]$PollMs = 3000
    )
    $end = (Get-Date).AddMinutes($Minutes)
    while ($true) {
        while ((& $IdleSeconds) -lt $Idle) {
            if ((Get-Date) -gt $end) { throw 'the PC stayed in use; nothing was started' }
            Start-Sleep -Milliseconds $PollMs
        }
        if (-not $Acquire) { return }
        if (-not (& $Acquire)) { throw 'no turn on this machine; nothing was started' }
        if ((& $IdleSeconds) -ge $Idle) { return }
        & $Release
    }
}

# The flight_compare.py commands that fit these runs. Its switch times are those of --radar-mode and --gun-fire.
function Get-CompareCommands {
    param([Parameter(Mandatory)] [string]$Out, [Parameter(Mandatory)] [object[]]$Flights, [switch]$Sound)
    $tool = 'python tools/test/flight_compare.py'
    $switched = @($Flights | Where-Object { $_.Extra -match '--(radar-mode|gun-fire)\b' }).Name -join ','
    $guns = @($Flights | Where-Object { $_.Extra -match '--gun-fire\b' }).Name -join ','
    if (-not $switched) { return "$tool sheet `"$Out`" $($Flights.Name -join ',') `"$Out\sheet.png`"" }
    "$tool onoff `"$Out`" $switched `"$Out\onoff.png`""
    if ($guns) {
        "$tool rounds `"$Out`" $guns"
        "$tool aim `"$Out`" $guns --target `"<your jet's pilot name>`""
    }
    if ($Sound) { "$tool sound `"$Out`" $switched" }
}

# The keys of -Keys ("seconds:key,seconds:key/milliseconds") in order of time. Ms is how long to hold it, 0 for a press.
function Get-KeyPlan {
    param([string]$Keys, [double]$Seconds = 1e9)
    $plan = foreach ($k in $Keys -split ',' | Where-Object { $_ }) {
        if ($k -notmatch '^\s*(\d+(?:\.\d+)?):([^\s/]+)(?:/([1-9]\d{0,3}|10000))?\s*$') {
            throw "-Keys: '$k' is not seconds:key or seconds:key/milliseconds (at most 10000)"
        }
        $at = [double]::Parse($Matches[1], [cultureinfo]::InvariantCulture)
        $ms = [int]$Matches[3]
        if ($at + $ms / 1000 -ge $Seconds) { throw "-Keys: '$k' is after the end of the flight, or held past it" }
        [pscustomobject]@{ At = $at; Key = $Matches[2]; Ms = $ms }
    }
    $plan | Sort-Object At -Stable
}

# Takes the keys that are due at $Now out of the plan and returns them.
function Get-DueKeys {
    param([Parameter(Mandatory)] [AllowEmptyCollection()] [System.Collections.Generic.List[object]]$Plan, [Parameter(Mandatory)] [double]$Now)
    while ($Plan.Count -and $Plan[0].At -le $Now) { $Plan[0]; $Plan.RemoveAt(0) }
}

# The points of -SeatClicks ("x,y;x,y", on the 1024 x 768 menu).
function Get-ClickPoints {
    param([string]$Clicks)
    foreach ($c in $Clicks -split ';') {
        if ($c -notmatch '^\s*(\d+(?:\.\d+)?),(\d+(?:\.\d+)?)\s*$') { throw "-SeatClicks: '$c' is not x,y" }
        $x, $y = $Matches[1, 2] | ForEach-Object { [double]::Parse($_, [cultureinfo]::InvariantCulture) }
        if ($x -ge 1024 -or $y -ge 768) { throw "-SeatClicks: '$c' is outside 1024 x 768" }
        [pscustomobject]@{ X = $x; Y = $y }
    }
}

# Throws unless the newest seat check in these log lines is "ok" for the seat "flight,member". The lobby can miss a click, and the pilot
# then flies from another seat than the run says.
function Assert-Seat {
    param([string[]]$Lines, [string]$Seat)
    $check = $Lines | Where-Object { $_ -match 'world: seat check: ' } | Select-Object -Last 1
    if (-not $check) { throw 'no seat check in the log' }
    if ($check -notmatch 'flight (\d+) member (\d+) .*: ok$' -or "$($Matches[1]),$($Matches[2])" -ne $Seat) {
        throw "the log says '$($check -replace '^.*seat check: ')', not seat $Seat"
    }
}

# What changed between two folders with copies of the pilot records. Throws unless exactly one record got new results.
function Show-RecordChange {
    param([string]$Before, [string]$After)
    $changed = @(foreach ($f in Get-ChildItem $After -Filter *.plt) {
            $was = Join-Path $Before $f.Name
            if (-not (Test-Path -LiteralPath $was)) { throw "$($f.Name) is new: no record to compare it with" }
            if ((Get-FileHash -LiteralPath $was).Hash -ne (Get-FileHash -LiteralPath $f.FullName).Hash) { $f }
        })
    if ($changed.Count -ne 1) { throw "$($changed.Count) pilot records changed at Accept, not 1" }
    python -I (Join-Path $PSScriptRoot 'pilot_record.py') (Join-Path $Before $changed[0].Name) $changed[0].FullName 2>&1 | ForEach-Object { "$_" }
    if ($LASTEXITCODE) { throw "pilot_record.py could not show what $($changed[0].Name) got" }
}

# Starts the game and puts its process id in $Id, also when the start fails half-way. 0 when sf2drive.ps1 refused because a game was
# running already: that one is the user's, and the clean-up must leave it alone.
function Start-OwnGame {
    param([Parameter(Mandatory)] [scriptblock]$Start, [Parameter(Mandatory)] [scriptblock]$CurrentId, [Parameter(Mandatory)] [ref]$Id)
    $Id.Value = 0
    try { & $Start | Out-Null } catch {
        if ("$_" -notmatch 'already running') { $Id.Value = [int](& $CurrentId) }
        throw
    }
    $Id.Value = [int](& $CurrentId)
}

# Runs every step of an ordered name-to-scriptblock table, also after one that fails; names each failure and sets $Failed.
function Invoke-EachStep {
    param([Parameter(Mandatory)] $Steps, [Parameter(Mandatory)] [ref]$Failed)
    foreach ($name in $Steps.Keys) {
        try { & $Steps[$name] } catch { $Failed.Value = $true; "FAILED: ${name}: $_" }
    }
}
