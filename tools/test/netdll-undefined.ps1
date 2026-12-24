<#
.SYNOPSIS
  Builds lazysf2-netdll-link-check and prints the unresolved symbols of the multiplayer source group, then checks winmm against the group.

.DESCRIPTION
  lazysf2-netdll-link-check links the lazysf2_mp_netdll group, lazysf2_shared, lazysf2_net and MinHook, and none of the netcode
  DLL's own files. Its link errors are what the group takes from them. Each symbol is printed under the source file of the
  netcode DLL that defines it (found with dumpbin /symbols on its object files).

  The reverse check follows: every symbol that winmm's own object files (lazysf2.dir) take from the multiplayer objects
  (lazysf2_mp_netdll.dir), found with dumpbin /symbols (an undefined external in a winmm object that a multiplayer object defines and
  no winmm object defines), printed under the multiplayer file that defines it, with the winmm file that uses it. winmm.dll has none
  of multiplayer, so the count must be 0: the script exits 1 when it is not.

.EXAMPLE
  .\tools\test\netdll-undefined.ps1
  .\tools\test\netdll-undefined.ps1 -Out C:\scratch\05-link-check.txt
#>
param(
    [ValidateSet('Release', 'Debug')] [string]$Config = 'Release',
    [string]$Out
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path

if (-not $env:VCPKG_ROOT -or -not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw 'Visual Studio with the C++ x86/x64 toolset was not found.' }
    $env:Path = "$(Split-Path $vswhere);$env:Path"
    & (Join-Path $vs 'Common7\Tools\Launch-VsDevShell.ps1') -Arch x86 -HostArch amd64 -SkipAutomaticLocation | Out-Null
}

Push-Location $repo
try {
    cmake --preset x86 | Out-Null
    if ($LASTEXITCODE) { throw "configure failed ($LASTEXITCODE)" }
    # Both DLLs are built so that their objects exist; the link of the check itself is expected to fail.
    cmake --build --preset "x86-$($Config.ToLower())" --target lazysf2 lazysf2-netdll | Out-Null
    if ($LASTEXITCODE) { throw "winmm or netcode DLL build failed ($LASTEXITCODE)" }
    $log = cmake --build --preset "x86-$($Config.ToLower())" --target lazysf2-netdll-link-check 2>&1 | Out-String
} finally {
    Pop-Location
}

$rx = 'unresolved external symbol (?:"(?<d>.*?)" \((?<m>[^)\s]+)\)|(?<c>[^\s"]+))(?: referenced|\s+\[)'
$symbols = [ordered]@{}
foreach ($m in [regex]::Matches($log, $rx)) {
    $key = if ($m.Groups['m'].Success) { $m.Groups['m'].Value } else { $m.Groups['c'].Value }
    if (-not $symbols.Contains($key)) {
        $symbols[$key] = if ($m.Groups['d'].Success) { $m.Groups['d'].Value } else { $key }
    }
}

# Which object file of the netcode DLL defines each symbol.
$definers = @{}
$allObjs = Get-ChildItem -Path (Join-Path $repo 'build') -Recurse -Filter '*.obj' | Where-Object { $_.Name -notmatch '^(cmake|CMake)' }
$mpNames = @($allObjs | Where-Object { $_.FullName -match '\\lazysf2_mp_netdll\.dir\\' } | ForEach-Object { $_.BaseName })
# A file that moved to the multiplayer group leaves a stale object in the old folder: skip those.
$objs = $allObjs | Where-Object { $_.FullName -match '\\lazysf2\.dir\\' -and $mpNames -notcontains $_.BaseName }
$netObjs = $allObjs | Where-Object { $_.FullName -match '\\lazysf2-netdll\.dir\\' -and $mpNames -notcontains $_.BaseName }
foreach ($o in $netObjs) {
    foreach ($line in (dumpbin /symbols $o.FullName)) {
        if ($line -match '^\s*\w+\s+\w+\s+(SECT\w+|ABS)\s.*\bExternal\s+\|\s+(\S+)') {
            $definers[$Matches[2]] = $o.BaseName
        }
    }
}

$rows = foreach ($k in $symbols.Keys) {
    $file = if ($definers.ContainsKey($k)) { $definers[$k] } else { '(not in the netcode DLL objects)' }
    [pscustomobject]@{ File = $file; Symbol = $symbols[$k] }
}
$lines = [System.Collections.Generic.List[string]]::new()
$lines.Add("unresolved: $($symbols.Count)")
foreach ($g in ($rows | Group-Object File | Sort-Object Name)) {
    $lines.Add('')
    $lines.Add("$($g.Name) ($($g.Count))")
    foreach ($r in ($g.Group | Sort-Object Symbol)) { $lines.Add("  $($r.Symbol)") }
}

# Reverse check: winmm -> multiplayer.
$mpObjs = $allObjs | Where-Object { $_.FullName -match '\\lazysf2_mp_netdll\.dir\\' }
$symRx = '^\s*\w+\s+\w+\s+(?<sect>UNDEF|SECT\w+|ABS)\s.*\bExternal\s+\|\s+(?<n>\S+)(?:\s+\((?<d>.*)\))?\s*$'
$mpDef = @{}
foreach ($o in $mpObjs) {
    foreach ($line in (dumpbin /symbols $o.FullName)) {
        if ($line -match $symRx -and $Matches['sect'] -ne 'UNDEF') { $mpDef[$Matches['n']] = $o.BaseName }
    }
}
$winDef = @{}; $winUse = @{}; $winDemangled = @{}
foreach ($o in $objs) {
    foreach ($line in (dumpbin /symbols $o.FullName)) {
        if ($line -notmatch $symRx) { continue }
        $n = $Matches['n']
        if ($Matches['sect'] -eq 'UNDEF') {
            if (-not $winUse.ContainsKey($n)) { $winUse[$n] = [System.Collections.Generic.SortedSet[string]]::new() }
            [void]$winUse[$n].Add($o.BaseName)
            if ($Matches['d']) { $winDemangled[$n] = $Matches['d'] }
        } else { $winDef[$n] = $true }
    }
}
$rev = foreach ($n in $winUse.Keys) {
    if ($mpDef.ContainsKey($n) -and -not $winDef.ContainsKey($n)) {
        [pscustomobject]@{ File = $mpDef[$n]; Symbol = $(if ($winDemangled.ContainsKey($n)) { $winDemangled[$n] } else { $n }); Users = ($winUse[$n] -join ', ') }
    }
}
$lines.Add('')
$lines.Add('----')
$lines.Add("reverse (winmm objects -> multiplayer objects, must be 0): $(@($rev).Count)")
foreach ($g in ($rev | Group-Object File | Sort-Object Name)) {
    $lines.Add('')
    $lines.Add("$($g.Name) ($($g.Count))")
    foreach ($r in ($g.Group | Sort-Object Symbol)) { $lines.Add("  $($r.Symbol)   <- $($r.Users)") }
}
if ($Out) { Set-Content -Path $Out -Value $lines -Encoding utf8 }
$lines
if (@($rev).Count) { exit 1 }
exit 0
