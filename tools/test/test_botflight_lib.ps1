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
            'python tools/test/flight_compare.py rounds "C:\s\run 1" b') -join "`n")) "commands for switched runs: $($got -join ' | ')"
$got = @(Get-CompareCommands -Out 'C:\s' -Flights (New-Flight a '--gun-fire A,2,0,4') -Sound)
Assert-That ($got[-1] -eq 'python tools/test/flight_compare.py sound "C:\s" a') "the sound command: $($got -join ' | ')"
$got = @(Get-CompareCommands -Out 'C:\s' -Flights (New-Flight c '--launch X') -Sound)
Assert-That (($got -join '|') -eq 'python tools/test/flight_compare.py sheet "C:\s" c "C:\s\sheet.png"') "a run without a switch: $($got -join ' | ')"

if ($script:failures) { Write-Host "$($script:failures) FAILED"; exit 1 }
Write-Host 'ALL PASSED'
