# Shared helpers for install.ps1, uninstall.ps1 and installer\build-manual-zip.ps1.
$ManifestName = 'lazysf2.manifest.txt'
# Everything the mod may have in the game folder, in the manifest's order. Same list as ModInstaller.ManagedFiles.
# lazysf2.log is written by the DLL at runtime. lazysf2.ini held the mouse setting in older versions; it is listed so
# that uninstall removes a leftover. The three texts come with a manual install.
$ManagedFiles = @('winmm.dll', 'lazysf2.ini', 'lazysf2.log', 'LazySF2Patch-README.txt', 'LazySF2Patch-LICENSE.txt',
                  'LazySF2Patch-THIRD_PARTY_NOTICES.txt', $ManifestName)

function Resolve-GameDir([string]$GameDir) {
    if (-not $GameDir) {
        $key = 'HKLM:\SOFTWARE\WOW6432Node\ThirdWire\Strike Fighters 2'
        $exe = (Get-ItemProperty $key -ErrorAction SilentlyContinue).Path
        if (-not $exe) { throw "Game folder not found in the registry ($key); pass -GameDir." }
        $GameDir = Split-Path $exe
    }
    if (-not (Test-Path (Join-Path $GameDir 'StrikeFighters2.exe'))) {
        throw "StrikeFighters2.exe not found in $GameDir"
    }
    return $GameDir
}
