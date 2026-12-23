<#
.SYNOPSIS
  Development install: copies the built winmm.dll next to StrikeFighters2.exe, the Tacview recorder and the netcode DLL into Core, the lobby archive into Menu, and records every
  file the mod may create in lazysf2.manifest.txt, so uninstall.ps1 can remove exactly those files.
  Players use the MSI from installer\build-installer.ps1 instead. All settings are in the game's
  Options (Graphics: Display Mode, Screen; Controls: Mouse Pointer).

.EXAMPLE
  .\scripts\install.ps1                       # game folder from the registry, Release build
  .\scripts\install.ps1 -GameDir 'D:\SF2' -Config Debug
#>
param(
    [string]$GameDir,
    [ValidateSet('Release', 'Debug')] [string]$Config = 'Release'
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

$GameDir = Resolve-GameDir $GameDir
$src = Join-Path (Split-Path $PSScriptRoot) "build\$Config\winmm.dll"
if (-not (Test-Path $src)) { throw "Build output not found: $src (run .\build.ps1 first)" }

$manifest = Join-Path $GameDir $ManifestName
$dst = Join-Path $GameDir 'winmm.dll'
if ((Test-Path $dst) -and -not (Test-Path $manifest)) {
    throw "$dst already exists and was not installed by this mod (no $ManifestName). Not overwriting it."
}

$exporterSrc = Join-Path (Split-Path $PSScriptRoot) "build\$Config\LazySF2PatchTacview.dll"
if (-not (Test-Path $exporterSrc)) { throw "Build output not found: $exporterSrc (run .\build.ps1 first)" }
$exporterDst = Join-Path $GameDir $ExporterRelPath
if (-not (Test-Path (Split-Path $exporterDst))) { throw "$(Split-Path $exporterDst) not found: is this the game folder?" }

$netSrc = Join-Path (Split-Path $PSScriptRoot) "build\$Config\net\LazySF2PatchNet.dll"
if (-not (Test-Path $netSrc)) { throw "Build output not found: $netSrc (run .\build.ps1 first)" }
# The lobby archive is built with the mod; skipped quietly if a build has none.
$catSrc = Join-Path (Split-Path $PSScriptRoot) "build\$Config\LazySF2PatchLobby.cat"

Copy-Item $src $dst -Force
Copy-Item $exporterSrc $exporterDst -Force
Copy-Item $netSrc (Join-Path $GameDir $NetDllRelPath) -Force
if (Test-Path $catSrc) {
    $menu = Join-Path $GameDir 'Menu'
    New-Item -ItemType Directory -Force $menu | Out-Null
    Copy-Item $catSrc (Join-Path $GameDir $LobbyCatRelPath) -Force
}
# Everything the mod may create in the game folder; lazysf2.log is written by the DLL at runtime.
# (lazysf2.ini held the mouse setting in older versions; listed so uninstall removes a leftover.)
@('winmm.dll', 'lazysf2.ini', 'lazysf2.log', $ExporterRelPath, $NetDllRelPath, $LobbyCatRelPath, 'lazysf2-tacview.log', 'lazysf2-net.log', $ManifestName) | Set-Content -Path $manifest -Encoding utf8
Write-Host (Update-NetworkKey (Join-Path $GameDir 'StrikeFighters2.ini') $true)
Write-Host "Installed $Config build to $GameDir"
Write-Host "Log after a run: $(Join-Path $GameDir 'lazysf2.log')"
