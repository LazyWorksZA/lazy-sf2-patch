<#
.SYNOPSIS
  Builds Lazy-SF2-Patch-<version>-Manual.zip: the mod's files for a manual install, to extract into the game folder.

.DESCRIPTION
  Needs a finished build (build.ps1). tools\test\test_manual_zip.ps1 checks the result.

.EXAMPLE
  .\installer\build-manual-zip.ps1 -Version 1.2.6 -OutDir build
#>
param(
    [Parameter(Mandatory)] [string]$Version,
    [Parameter(Mandatory)] [string]$OutDir
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
. (Join-Path $root 'scripts\common.ps1')

$stage = Join-Path ([IO.Path]::GetTempPath()) "lazysf2-manual-$([IO.Path]::GetRandomFileName())"
New-Item -ItemType Directory $stage | Out-Null
try {
    $release = Join-Path $root 'build\Release'
    foreach ($sub in 'Core', 'Menu') { New-Item -ItemType Directory (Join-Path $stage $sub) | Out-Null }
    Copy-Item (Join-Path $release 'winmm.dll') $stage
    Copy-Item (Join-Path $release 'LazySF2PatchTacview.dll') (Join-Path $stage $ExporterRelPath)
    Copy-Item (Join-Path $release 'net\LazySF2PatchNet.dll') (Join-Path $stage $NetDllRelPath)
    Copy-Item (Join-Path $release 'LazySF2PatchLobby.cat') (Join-Path $stage $LobbyCatRelPath)
    $ManagedFiles | Set-Content (Join-Path $stage $ManifestName) -Encoding utf8

    # Windows 7's Notepad needs CRLF, and a BOM to read UTF-8.
    $texts = @{
        'LazySF2Patch-README.txt'              = Join-Path $PSScriptRoot 'manual-readme.txt'
        'LazySF2Patch-LICENSE.txt'             = Join-Path $root 'LICENSE'
        'LazySF2Patch-THIRD_PARTY_NOTICES.txt' = Join-Path $root 'THIRD_PARTY_NOTICES.md'
    }
    foreach ($name in $texts.Keys) {
        $text = [IO.File]::ReadAllText($texts[$name]).Replace('{version}', $Version) -replace '\r?\n', "`r`n"
        [IO.File]::WriteAllText((Join-Path $stage $name), $text, [Text.UTF8Encoding]::new($true))
    }

    New-Item -ItemType Directory -Force $OutDir | Out-Null
    $zip = Join-Path $OutDir "Lazy-SF2-Patch-$Version-Manual.zip"
    Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip -Force
    Write-Host "Built: $zip"
} finally {
    Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
}
