# Shared helpers for install.ps1, uninstall.ps1 and installer\build-manual-zip.ps1.
$ManifestName = 'lazysf2.manifest.txt'

function Resolve-GameDir([string]$GameDir) {
    if (-not $GameDir) {
        $key = 'HKLM:\SOFTWARE\WOW6432Node\ThirdWire\Strike Fighters 2'
        $exe = (Get-ItemProperty $key -ErrorAction SilentlyContinue).Path
        if (-not $exe) { throw "Game folder not found in the registry ($key); pass -GameDir." }
        $GameDir = Split-Path $exe
    }
    if (-not (Test-Path -LiteralPath (Join-Path $GameDir 'StrikeFighters2.exe'))) {
        throw "StrikeFighters2.exe not found in $GameDir"
    }
    return $GameDir
}

# Same rule as ModInstaller.IsOurDll: a PE image of at most 32 MB holding both markers. A link or an
# unreadable file is not ours.
function Test-OurDll([string]$Path) {
    try {
        $item = Get-Item -LiteralPath $Path -Force -ErrorAction Stop
        if (($item.Attributes -band [System.IO.FileAttributes]::ReparsePoint) -or $item.Length -lt 0x40 -or $item.Length -gt 32MB) { return $false }
        $bytes = [System.IO.File]::ReadAllBytes($item.FullName)
        if ($bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) { return $false }
        $pe = [System.BitConverter]::ToInt32($bytes, 0x3C)
        if ($pe -lt 0 -or $pe -gt $bytes.Length - 4) { return $false }
        if ($bytes[$pe] -ne 0x50 -or $bytes[$pe + 1] -ne 0x45 -or $bytes[$pe + 2] -ne 0 -or $bytes[$pe + 3] -ne 0) { return $false }
        $latin1 = [System.Text.Encoding]::GetEncoding(28591)
        $text = $latin1.GetString($bytes)
        $logName = $latin1.GetString([System.Text.Encoding]::Unicode.GetBytes('lazysf2.log'))
        return $text.Contains('proxy: forwarded %d/%d winmm exports') -and $text.Contains($logName)
    } catch {
        return $false
    }
}

# The one file the mod keeps in a game subfolder: the Tacview exporter the game loads through [MotionExporter] ExporterDLL.
$ExporterRelPath = 'Core\LazySF2PatchTacview.dll'
$ExporterName = 'LazySF2PatchTacview'

# Same rule as exporter_key_is_ours in src\exporter_key.h: the bare name, with .dll, or a path to either.
function Test-ExporterIsOurs([string]$Value) {
    $v = $Value.Trim(' ')
    $i = $v.LastIndexOfAny([char[]]@('\', '/'))
    if ($i -ge 0) { $v = $v.Substring($i + 1) }
    return ($v -ieq $ExporterName) -or ($v -ieq "$ExporterName.dll")
}

# Empties [MotionExporter] ExporterDLL in an Options.ini if it names our DLL. Keeps the file's encoding (UTF-16 with a
# BOM, UTF-8 or ANSI) and every other byte of text. Returns a message; never throws.
function Clear-ExporterKey([string]$IniPath) {
    try {
        if (-not (Test-Path -LiteralPath $IniPath)) { return "Warning: $IniPath not found; ExporterDLL not changed." }
        $bytes = [System.IO.File]::ReadAllBytes($IniPath)
        $bom = 0
        if ($bytes.Length -ge 2 -and $bytes[0] -eq 0xFF -and $bytes[1] -eq 0xFE) { $enc = New-Object System.Text.UnicodeEncoding($false, $true); $bom = 2 }
        elseif ($bytes.Length -ge 2 -and $bytes[0] -eq 0xFE -and $bytes[1] -eq 0xFF) { $enc = New-Object System.Text.UnicodeEncoding($true, $true); $bom = 2 }
        elseif ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) { $enc = New-Object System.Text.UTF8Encoding($true); $bom = 3 }
        else { $enc = [System.Text.Encoding]::GetEncoding(1252) }
        $text = $enc.GetString($bytes, $bom, $bytes.Length - $bom)
        $section = $false
        $changed = $false
        $lines = [regex]::Split($text, '(?<=\n)')
        for ($n = 0; $n -lt $lines.Count; $n++) {
            $line = $lines[$n]
            if ($line -match '^\s*\[([^\]]*)\]') { $section = ($Matches[1].Trim() -ieq 'MotionExporter'); continue }
            if ($section -and $line -match '^(\s*ExporterDLL\s*=)(.*?)(\r?\n?)$' -and (Test-ExporterIsOurs $Matches[2])) {
                $lines[$n] = $Matches[1] + $Matches[3]
                $changed = $true
            }
        }
        if (-not $changed) { return "ExporterDLL in $IniPath does not name our DLL; left as is." }
        $out = New-Object System.IO.MemoryStream
        if ($bom) { $out.Write($bytes, 0, $bom) }
        $body = $enc.GetBytes(($lines -join ''))
        $out.Write($body, 0, $body.Length)
        [System.IO.File]::WriteAllBytes($IniPath, $out.ToArray())
        return "Cleared [MotionExporter] ExporterDLL in $IniPath"
    } catch {
        return "Warning: could not clear ExporterDLL in ${IniPath}: $($_.Exception.Message)"
    }
}

# The netcode DLL (Core), the lobby archive (Menu) and the game ini key that loads the DLL.
$NetDllRelPath = 'Core\LazySF2PatchNet.dll'
$LobbyCatRelPath = 'Menu\LazySF2PatchLobby.cat'
$NetDllName = 'LazySF2PatchNet'

# Everything the mod may have in the game folder, in the manifest's order. Same list as ModInstaller.ManagedFiles.
# The DLLs write the logs at runtime. lazysf2.ini and lazysf2-net.log are from older versions; they are listed so that
# uninstall removes a leftover. The three texts come with a manual install.
$ManagedFiles = @('winmm.dll', $ExporterRelPath, $NetDllRelPath, $LobbyCatRelPath, 'lazysf2.ini', 'lazysf2.log',
                  'lazysf2-tacview.log', 'lazysf2-net.log', 'LazySF2Patch-README.txt', 'LazySF2Patch-LICENSE.txt',
                  'LazySF2Patch-THIRD_PARTY_NOTICES.txt', $ManifestName)

# Same rule as ModInstaller.NetKeyIsOurs: the bare name, with .dll, or a path to either.
function Test-NetKeyIsOurs([string]$Value) {
    $v = $Value.Trim(' ')
    $i = $v.LastIndexOfAny([char[]]@('\', '/'))
    if ($i -ge 0) { $v = $v.Substring($i + 1) }
    return ($v -ieq $NetDllName) -or ($v -ieq "$NetDllName.dll")
}

# Sets ($Set) or clears (-not $Set) [System] NetworkLayerDLL in the game folder's StrikeFighters2.ini, like
# GameIni.cs: keeps encoding, BOM, line endings and every other byte. Set fills an empty or missing key and leaves
# one naming another DLL alone ("multiplayer off"); clear empties it only when it names our DLL. Returns a message; never throws.
function Update-NetworkKey([string]$IniPath, [bool]$Set) {
    try {
        if (-not (Test-Path -LiteralPath $IniPath)) { return "network key: $IniPath not found$(if ($Set) { ', multiplayer off' })" }
        $bytes = [System.IO.File]::ReadAllBytes($IniPath)
        $bom = 0
        if ($bytes.Length -ge 2 -and $bytes[0] -eq 0xFF -and $bytes[1] -eq 0xFE) { $enc = New-Object System.Text.UnicodeEncoding($false, $false); $bom = 2 }
        elseif ($bytes.Length -ge 2 -and $bytes[0] -eq 0xFE -and $bytes[1] -eq 0xFF) { $enc = New-Object System.Text.UnicodeEncoding($true, $false); $bom = 2 }
        elseif ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) { $enc = New-Object System.Text.UTF8Encoding($false); $bom = 3 }
        else { $enc = [System.Text.Encoding]::GetEncoding(28591) }
        $text = $enc.GetString($bytes, $bom, $bytes.Length - $bom)
        $nl = if ($text.Contains("`r`n") -or -not $text.Contains("`n")) { "`r`n" } else { "`n" }
        $lines = [System.Collections.Generic.List[string]]([regex]::Split($text, '(?<=\n)'))
        $inSection = $false
        $sectionLine = -1
        $done = $false
        for ($n = 0; $n -lt $lines.Count; $n++) {
            if ($lines[$n] -match '^\s*\[([^\]]*)\]') {
                $inSection = ($Matches[1].Trim() -ieq 'System')
                if ($inSection -and $sectionLine -lt 0) { $sectionLine = $n }
                continue
            }
            if (-not $inSection -or $lines[$n] -notmatch '^(\s*NetworkLayerDLL\s*=)(.*?)(\r?\n?)$') { continue }
            $head = $Matches[1]; $value = $Matches[2]; $tail = $Matches[3]
            if (Test-NetKeyIsOurs $value) {
                if ($Set) { return 'network key: [System] NetworkLayerDLL already names our DLL' }
                $lines[$n] = $head + $tail; $done = $true
            } elseif ($Set) {
                if ($value.Trim().Length -ne 0) { return 'network key: [System] NetworkLayerDLL names another DLL, left alone; multiplayer off' }
                $lines[$n] = $head + $NetDllName + $tail; $done = $true; break
            }
        }
        if (-not $done -and $Set) {
            if ($sectionLine -ge 0) {
                if (-not $lines[$sectionLine].EndsWith("`n")) { $lines[$sectionLine] += $nl }
                $lines.Insert($sectionLine + 1, "NetworkLayerDLL=$NetDllName$nl")
            } else {
                if ($lines.Count -gt 0 -and $lines[$lines.Count - 1].Length -gt 0 -and -not $lines[$lines.Count - 1].EndsWith("`n")) { $lines[$lines.Count - 1] += $nl }
                $lines.Add("[System]$nl"); $lines.Add("NetworkLayerDLL=$NetDllName$nl")
            }
            $done = $true
        }
        if (-not $done) { return "network key: NetworkLayerDLL in $IniPath does not name our DLL; left as is" }
        $out = New-Object System.IO.MemoryStream
        if ($bom) { $out.Write($bytes, 0, $bom) }
        $body = $enc.GetBytes(($lines -join ''))
        $out.Write($body, 0, $body.Length)
        [System.IO.File]::WriteAllBytes($IniPath, $out.ToArray())
        return "network key: $(if ($Set) { 'set' } else { 'cleared' }) [System] NetworkLayerDLL in $IniPath"
    } catch {
        return "network key: could not update ${IniPath}: $($_.Exception.Message)$(if ($Set) { '; multiplayer off' })"
    }
}
