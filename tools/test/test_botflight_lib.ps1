# Tests for botflight-lib.ps1: made-up idle times and a made-up queue. No game, no input.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'botflight-lib.ps1')
$script:failures = 0

function Assert-That([bool]$Ok, [string]$What) {
    if (-not $Ok) { $script:failures++; Write-Host "FAIL: $What" }
}
# Runs Wait-FlightTurn with these idle readings (the last one stays) and returns what it did, in order.
function Get-Turn([double[]]$Idle, [bool]$Given = $true, [switch]$NoQueue, [double]$Minutes = 1, [double]$Need = 45) {
    $script:did = [System.Collections.Generic.List[string]]::new()
    $script:readings = [System.Collections.Generic.Queue[double]]::new($Idle)
    $script:given = $Given
    $queue = if ($NoQueue) { @{} } else {
        @{ Acquire = { $script:did.Add('acquire'); $script:given }; Release = { $script:did.Add('release') } }
    }
    try {
        Wait-FlightTurn -Idle $Need -Minutes $Minutes -PollMs 1 @queue -IdleSeconds {
            if ($script:readings.Count -gt 1) { $script:readings.Dequeue() } else { $script:readings.Peek() }
        }
        $script:did.Add('go')
    } catch { $script:did.Add("stop: $_") }
    $script:did -join ', '
}

$got = Get-Turn 0, 10, 50
Assert-That ($got -eq 'acquire, go') "queues only when the PC is idle: $got"
$got = Get-Turn 50, 2, 3, 60
Assert-That ($got -eq 'acquire, release, acquire, go') "gives the machine back when the PC is in use again: $got"
$got = Get-Turn 0 -Minutes 0.001
Assert-That ($got -eq 'stop: the PC stayed in use; nothing was started') "never queues when the PC stays in use: $got"
$got = Get-Turn 50 -Given $false
Assert-That ($got -eq 'acquire, stop: no turn on this machine; nothing was started') "stops without a turn: $got"
$got = Get-Turn 0, 50 -NoQueue
Assert-That ($got -eq 'go' -and $script:readings.Count -eq 1) "works without a queue: $got"
$got = Get-Turn 0 -Need 0
Assert-That ($got -eq 'acquire, go') "-Idle 0 does not wait for an idle PC: $got"

function New-Flight($Name, $Extra) { [pscustomobject]@{ Name = $Name; Extra = $Extra } }
$got = @(Get-CompareCommands -Out 'C:\s\run 1' -Flights (New-Flight a '--radar-mode P,1,2,3'), (New-Flight b '--gun-fire A,2,0,4'), (New-Flight c '--launch X'))
Assert-That (($got -join "`n") -eq (@(
            'python tools/test/flight_compare.py onoff "C:\s\run 1" a,b "C:\s\run 1\onoff.png"'
            'python tools/test/flight_compare.py rounds "C:\s\run 1" b'
            'python tools/test/flight_compare.py aim "C:\s\run 1" b --target "<your jet''s pilot name>"') -join "`n")) "commands for switched runs: $($got -join ' | ')"
$got = @(Get-CompareCommands -Out 'C:\s' -Flights (New-Flight a '--gun-fire A,2,0,4') -Sound)
Assert-That ($got[-1] -eq 'python tools/test/flight_compare.py sound "C:\s" a') "the sound command: $($got -join ' | ')"
$got = @(Get-CompareCommands -Out 'C:\s' -Flights (New-Flight c '--launch X') -Sound)
Assert-That (($got -join '|') -eq 'python tools/test/flight_compare.py sheet "C:\s" c "C:\s\sheet.png"') "a run without a switch: $($got -join ' | ')"

# The keys of -Keys: in order of time, each given once.
$plan = Get-KeyPlan '24:f7,8.5:shift+f7'
Assert-That (($plan | ForEach-Object { "$($_.At) $($_.Key)" }) -join '|' -eq '8.5 shift+f7|24 f7') "the key plan: $($plan | Out-String)"
Assert-That (@(Get-KeyPlan '').Count -eq 0) 'no keys, no plan'
$err = ''; try { Get-KeyPlan '24:f7,f8' } catch { $err = "$_" }
Assert-That ($err -match "'f8'") "a key without a time is refused: $err"
$err = ''; try { Get-KeyPlan '70:f7' -Seconds 62 } catch { $err = "$_" }
Assert-That ($err -match "'70:f7' is after the end") "a key after the flight is refused: $err"
$plan = [System.Collections.Generic.List[object]]::new(); $plan.AddRange([object[]]@(Get-KeyPlan '8:a,9:b,20:c'))
$got = (@(Get-DueKeys $plan 9.2).Key -join ',') + ' then ' + (@(Get-DueKeys $plan 9.3).Key -join ',')
Assert-That ($got -eq 'a,b then ') "each key is due once: $got"

$err = ''; try { Get-KeyPlan '60:alt+left/3000' -Seconds 62 } catch { $err = "$_" }
Assert-That ($err -match 'after the end') "a key held past the end is refused: $err"
$plan = @(Get-KeyPlan '7:alt+left/3000,8:f5')
Assert-That (($plan | ForEach-Object { "$($_.Key) $($_.Ms)" }) -join '|' -eq 'alt+left 3000|f5 0') "a key can be held: $($plan | Out-String)"
foreach ($bad in '7:alt+left/', '7:alt+left/3s', '7:/300', '7:f5/0', '7:f5/20000') {
    $err = ''; try { Get-KeyPlan $bad } catch { $err = "$_" }
    Assert-That ($err -match 'is not seconds:key') "$bad is refused: $err"
}

# The clicks of -SeatClicks, in order.
$got = (Get-ClickPoints '400,284;108,348.5' | ForEach-Object { "$($_.X)/$($_.Y)" }) -join '|'
Assert-That ($got -eq '400/284|108/348.5') "the seat clicks: $got"
foreach ($bad in '', '400', '400,284;', '1100,10', '10,800') {
    $err = ''; try { $null = Get-ClickPoints $bad } catch { $err = "$_" }
    Assert-That ($err -match '^-SeatClicks') "'$bad' is refused: $err"
}

# The game is ours only when our start did it: a user's game must never be stopped.
$refusal = "a game is already running (pid 7, started now); close it, or pass -Force"
Assert-That ((Get-Content -Raw (Join-Path $PSScriptRoot 'sf2drive.ps1')) -match 'throw "a game is already running') 'sf2drive.ps1 still refuses with this text'
$id = 5; $err = ''
try { Start-OwnGame -Start { throw $refusal } -CurrentId { 7 } -Id ([ref]$id) } catch { $err = "$_" }
Assert-That ($id -eq 0 -and $err -match 'already running') "a refused start: the game is not ours: $id, $err"
$id = 0; $err = ''
try { Start-OwnGame -Start { throw 'no window' } -CurrentId { 8 } -Id ([ref]$id) } catch { $err = "$_" }
Assert-That ($id -eq 8 -and $err -match 'no window') "a start that fails later: the game is ours: $id, $err"
$id = 0
Start-OwnGame -Start { } -CurrentId { 9 } -Id ([ref]$id)
Assert-That ($id -eq 9) "a good start: $id"

# The clean-up runs every step, also after one that fails.
$script:did = [System.Collections.Generic.List[string]]::new()
$bad = $false
$said = @(Invoke-EachStep ([ordered]@{ one = { $script:did.Add('1') }; two = { throw 'locked' }; three = { $script:did.Add('3') } }) -Failed ([ref]$bad))
Assert-That (($script:did -join ',') -eq '1,3') "every step runs: $($script:did -join ',')"
Assert-That (($said -join '|') -eq 'FAILED: two: locked') "the failed step is named: $($said -join '|')"
$flag = $false; [void](Invoke-EachStep ([ordered]@{ a = { throw 'x' } }) -Failed ([ref]$flag))
Assert-That $flag 'a failed step sets the flag'
$flag = $false; [void](Invoke-EachStep ([ordered]@{ a = { 'fine' } }) -Failed ([ref]$flag))
Assert-That (-not $flag) 'no failed step, no flag'

if ($script:failures) { Write-Host "$($script:failures) FAILED"; exit 1 }
Write-Host 'ALL PASSED'
