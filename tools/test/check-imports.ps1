<#
.SYNOPSIS
  Fails if a DLL imports winmm.dll.

.DESCRIPTION
  Runs dumpbin /imports on the given DLL and exits 1 if winmm.dll is among the imported modules. The netcode DLL must
  not import winmm (ENet's calls go through src/net/enet_winmm_shim.cpp). It is not for
  winmm.dll itself, which exports winmm.

.EXAMPLE
  .\tools\test\check-imports.ps1 build\Release\net\LazySF2PatchNet.dll
#>
param([Parameter(Mandatory)] [string]$Dll)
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
if ($modules | Where-Object { $_ -ieq 'winmm.dll' }) { Write-Error "$Dll imports winmm.dll"; exit 1 }
'no winmm import'
