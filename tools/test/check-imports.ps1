<#
.SYNOPSIS
  Fails if a DLL imports a forbidden module (default winmm.dll).

.DESCRIPTION
  Runs dumpbin /imports on the given DLL and exits 1 if a forbidden module is among the imported ones. The netcode DLL must
  not import winmm (ENet's calls go through src/net/enet_winmm_shim.cpp). winmm.dll itself, which exports winmm, must import
  no ws2_32 (it has no networking: ENet is in the netcode DLL).

.EXAMPLE
  .\tools\test\check-imports.ps1 build\Release\net\LazySF2PatchNet.dll
  .\tools\test\check-imports.ps1 build\Release\winmm.dll -Forbid ws2_32.dll
#>
param([Parameter(Mandatory)] [string]$Dll, [string[]]$Forbid = @('winmm.dll'))
$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $Dll)) { throw "not found: $Dll" }
if (-not (Get-Command dumpbin.exe -ErrorAction SilentlyContinue)) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw 'Visual Studio with the C++ x86/x64 toolset was not found.' }
    $env:Path = "$(Split-Path $vswhere);$env:Path"
    & (Join-Path $vs 'Common7\Tools\Launch-VsDevShell.ps1') -Arch x86 -HostArch amd64 -SkipAutomaticLocation | Out-Null
}
$modules = @(dumpbin /imports (Resolve-Path -LiteralPath $Dll).Path |
    Where-Object { $_ -match '^\s{4}(\S+\.dll)\s*$' } | ForEach-Object { $Matches[1] })
$modules | ForEach-Object { "import: $_" }
foreach ($f in $Forbid) {
    if ($modules | Where-Object { $_ -ieq $f }) { Write-Error "$Dll imports $f"; exit 1 }
}
"no forbidden import ($($Forbid -join ', '))"
