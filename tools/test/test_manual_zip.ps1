<#
.SYNOPSIS
  Checks the manual install zip: its contents, and that installing and removing with it leaves nothing behind.

.DESCRIPTION
  Needs a finished build (build\Release). Works in a temp folder that stands in for the game folder; the game is not touched.

.EXAMPLE
  .\tools\test\test_manual_zip.ps1
#>
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$script:failed = 0
function Test-Same($Got, $Want, [string]$What) {
    $ok = ($Got -join '|') -ceq ($Want -join '|')
    Write-Host "  [$(if ($ok) { 'ok' } else { 'FAIL' })] $What"
    if (-not $ok) { Write-Host "    got:  $($Got -join ', ')`n    want: $($Want -join ', ')"; $script:failed++ }
}

$docs = 'LazySF2Patch-LICENSE.txt', 'LazySF2Patch-README.txt', 'LazySF2Patch-THIRD_PARTY_NOTICES.txt'
$work = Join-Path ([IO.Path]::GetTempPath()) "lazysf2-zip-$([IO.Path]::GetRandomFileName())"
$built = [ordered]@{   # in the zip, and in build\Release
    'Core\LazySF2PatchNet.dll'     = 'net\LazySF2PatchNet.dll'
    'Core\LazySF2PatchTacview.dll' = 'LazySF2PatchTacview.dll'
    'Menu\LazySF2PatchLobby.cat'   = 'LazySF2PatchLobby.cat'
    'winmm.dll'                    = 'winmm.dll'
}
$optionsIni = Join-Path $work 'Options.ini'   # never the player's own
$manual = Join-Path $work 'manual'
$dev = Join-Path $work 'dev'
try {
    foreach ($d in $manual, $dev) {
        New-Item -ItemType Directory $d, (Join-Path $d 'Core') | Out-Null
        Set-Content (Join-Path $d 'StrikeFighters2.exe') 'stands in for the game'
    }
    & (Join-Path $repo 'installer\build-manual-zip.ps1') -Version 9.8.7 -OutDir $work | Out-Null
    Test-Same (Get-ChildItem $work -Filter *.zip).Name 'Lazy-SF2-Patch-9.8.7-Manual.zip' 'the zip has the version in its name'

    Expand-Archive (Join-Path $work 'Lazy-SF2-Patch-9.8.7-Manual.zip') $manual
    $files = Get-ChildItem $manual -Recurse -File | ForEach-Object { [IO.Path]::GetRelativePath($manual, $_.FullName) } | Sort-Object
    Test-Same $files (@($built.Keys) + 'lazysf2.manifest.txt' + 'StrikeFighters2.exe' + $docs | Sort-Object) 'it holds the mod files in their folders, the manifest and the three texts'
    foreach ($f in $built.Keys) {
        Test-Same (Get-FileHash (Join-Path $manual $f)).Hash (Get-FileHash (Join-Path $repo "build\Release\$($built[$f])")).Hash "$f is the built one"
    }

    & (Join-Path $repo 'scripts\install.ps1') -GameDir $dev 6>$null | Out-Null
    foreach ($f in $built.Keys) {
        Test-Same (Get-FileHash (Join-Path $dev $f) -ErrorAction SilentlyContinue).Hash (Get-FileHash (Join-Path $manual $f)).Hash "install.ps1 installs the same $f"
    }
    $listed = Get-Content (Join-Path $manual 'lazysf2.manifest.txt')
    Test-Same $listed (Get-Content (Join-Path $dev 'lazysf2.manifest.txt')) 'its manifest is the one install.ps1 writes'
    Test-Same @($files | Where-Object { $_ -ne 'StrikeFighters2.exe' -and $listed -notcontains $_ }) @() 'the manifest lists every file of the zip'

    foreach ($d in $docs) {
        $bytes = [IO.File]::ReadAllBytes((Join-Path $manual $d))
        $text = [Text.Encoding]::UTF8.GetString($bytes)
        # Notepad on Windows 7 shows bare LF as one long line, and reads UTF-8 without a BOM as ANSI.
        Test-Same ([regex]::Matches($text, '(?<!\r)\n').Count) 0 "$d has Windows line endings"
        Test-Same (($bytes[0..2] | ForEach-Object { $_.ToString('X2') }) -join ' ') 'EF BB BF' "$d starts with a UTF-8 BOM"
    }
    $readme = Get-Content -Raw (Join-Path $manual $docs[1])
    Test-Same ($readme -match '9\.8\.7' -and $readme -notmatch '\{version\}') $true 'the README names the version'

    $steps = $readme.Substring($readme.IndexOf('4. Delete these files'))
    Test-Same @($listed | Where-Object { $steps -notmatch "(?m)^   $([regex]::Escape($_))( |\r?$)" }) @() 'the README names every file to delete'

    # The settings as the README says to write them; uninstall.ps1 must know them as ours.
    $key = ($readme -split "`r`n" | Where-Object { $_ -match '^\s*NetworkLayerDLL=' } | Select-Object -First 1) -replace '^\s+'
    Test-Same $key 'NetworkLayerDLL=LazySF2PatchNet' 'the README gives the line that turns multiplayer on'
    $gameIni = Join-Path $manual 'StrikeFighters2.ini'
    Set-Content $gameIni '[System]', $key
    Set-Content $optionsIni '[MotionExporter]', 'ExporterDLL=LazySF2PatchTacview'
    foreach ($log in 'lazysf2.log', 'lazysf2-tacview.log') { Set-Content (Join-Path $manual $log) 'written by the mod' }
    & (Join-Path $repo 'scripts\uninstall.ps1') -GameDir $manual -OptionsIni $optionsIni 6>$null | Out-Null
    Test-Same (Get-ChildItem $manual -Recurse -File).Name @('StrikeFighters2.exe', 'StrikeFighters2.ini') 'uninstall.ps1 removes a manual install completely'
    Test-Same (Get-Content $gameIni) @('[System]', 'NetworkLayerDLL=') 'and empties the multiplayer line'
    Test-Same (Get-Content $optionsIni) @('[MotionExporter]', 'ExporterDLL=') 'and the recorder line'
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}
if ($script:failed) { Write-Host "$($script:failed) check(s) FAILED"; exit 1 }
Write-Host 'ALL PASSED'
exit 0
