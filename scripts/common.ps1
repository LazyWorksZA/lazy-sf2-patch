# Shared helpers for install.ps1 / uninstall.ps1.
$ManifestName = 'lazysf2.manifest.txt'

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
