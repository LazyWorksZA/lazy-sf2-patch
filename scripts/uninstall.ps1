<#
.SYNOPSIS
  Removes every file listed in the game folder's lazysf2.manifest.txt, returning the game to stock.
#>
param([string]$GameDir, [string]$OptionsIni)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

$GameDir = Resolve-GameDir $GameDir
$manifest = Join-Path $GameDir $ManifestName
if (-not (Test-Path $manifest)) { Write-Host "Nothing to uninstall: no $ManifestName in $GameDir"; return }

foreach ($name in Get-Content $manifest) {
    $name = $name.Trim()
    # Only plain file names in the game folder, plus the exporter and netcode DLL under Core and the lobby archive under Menu.
    if (-not $name) { continue }
    if ($name -ieq $ExporterRelPath) { $name = $ExporterRelPath }
    elseif ($name -ieq $NetDllRelPath) { $name = $NetDllRelPath }
    elseif ($name -ieq $LobbyCatRelPath) { $name = $LobbyCatRelPath }
    elseif ($name -match '[\\/]|\.\.') { continue }
    $p = Join-Path $GameDir $name
    if (Test-Path $p) { Remove-Item $p -Force; Write-Host "Removed $p" }
}

# Empty the game's NetworkLayerDLL key if it still names our (now removed) DLL.
Write-Host (Update-NetworkKey (Join-Path $GameDir 'StrikeFighters2.ini') $false)

# Release the game's exporter key if it still names our (now removed) DLL, for the current user.
$ini = $OptionsIni
if (-not $ini) {
    try {
        $saved = (New-Object -ComObject Shell.Application).NameSpace('shell:SavedGames')
        if ($saved) { $ini = Join-Path $saved.Self.Path 'ThirdWire\StrikeFighters2\Options.ini' }
    } catch { Write-Warning "Could not find the Saved Games folder: $($_.Exception.Message)" }
}
if ($ini) { Write-Host (Clear-ExporterKey $ini) } else { Write-Warning 'Saved Games folder not found; ExporterDLL not changed.' }
