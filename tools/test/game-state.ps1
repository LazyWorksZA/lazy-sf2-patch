<#
Saves the player's state before a live test and puts it back afterwards.
  game-state.ps1 save    -Out <new folder outside the repo> [-GameDir] [-SavedDir] [-LocalDir]
  game-state.ps1 restore -From <that folder>                [-GameDir] [-SavedDir] [-LocalDir]
restore keeps every file it replaces or removes in <From>\after\.
restore uses the folders recorded at save time unless overridden. -ProcessNames is for the tests.
#>
param(
    [Parameter(Mandatory, Position = 0)][ValidateSet('save', 'restore')][string]$Command,
    [string]$Out,
    [string]$From,
    [string]$GameDir,
    [string]$SavedDir,
    [string]$LocalDir,
    [string[]]$ProcessNames = @('StrikeFighters2', 'lazysf2-bot')
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\..\scripts\common.ps1')
$Groups = 'game', 'saved', 'local'

function Get-FullPath([string]$Path) {
    return $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path).TrimEnd('\')
}

function Assert-NotRunning {
    $running = @(Get-Process -Name $ProcessNames -ErrorAction SilentlyContinue)
    if ($running.Count) { throw "Still running: $(($running.ProcessName | Sort-Object -Unique) -join ', ')" }
}

# -Out must not put the player's files into a repository, or into a folder that save reads.
function Assert-OutFolder([string]$OutDir, $Folders) {
    if (Test-Path -LiteralPath $OutDir) {
        if (-not (Test-Path -LiteralPath $OutDir -PathType Container) -or @(Get-ChildItem -LiteralPath $OutDir -Force).Count) {
            throw "-Out exists and is not empty: $OutDir"
        }
    }
    for ($dir = $OutDir; $dir; $dir = Split-Path -Parent $dir) {
        if (Test-Path -LiteralPath (Join-Path $dir '.git')) { throw "-Out is inside the repository $dir" }
    }
    foreach ($folder in $Folders.Values) {
        if ("$OutDir\".StartsWith("$folder\", [System.StringComparison]::OrdinalIgnoreCase)) { throw "-Out is inside $folder" }
    }
}

function Get-Sha([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash }

# The children of a folder, or nothing if it does not exist.
function Get-Entries([string]$Dir) {
    if (Test-Path -LiteralPath $Dir -PathType Container) { Get-ChildItem -LiteralPath $Dir -Force }
}

function Test-Link($Item) { return [bool]($Item.Attributes -band [System.IO.FileAttributes]::ReparsePoint) }

# Stops if the root or any existing part of the path below it is a reparse point.
function Assert-NoLink([string]$Root, [string]$Relative) {
    $path = $Root
    foreach ($part in @('') + @($Relative -split '\\')) {
        if ($part) { $path = Join-Path $path $part }
        if (-not (Test-Path -LiteralPath $path)) { return }
        if (Test-Link (Get-Item -LiteralPath $path -Force)) { throw "Refusing to follow the reparse point $path" }
    }
}

# Every file below Root\Prefix, as paths relative to Root. A reparse point stops the run.
function Get-Tree([string]$Root, [string]$Prefix) {
    Assert-NoLink $Root $Prefix
    $dir = if ($Prefix) { Join-Path $Root $Prefix } else { $Root }
    foreach ($item in Get-Entries $dir) {
        $rel = if ($Prefix) { "$Prefix\$($item.Name)" } else { $item.Name }
        if (Test-Link $item) { throw "Refusing to follow the reparse point $($item.FullName)" }
        if ($item.PSIsContainer) { Get-Tree $Root $rel } else { $rel }
    }
}

# The files that save copies and restore owns, per group, relative to the group's folder.
function Get-GroupFiles([string]$Group, [string]$Root) {
    Assert-NoLink $Root ''
    if ($Group -eq 'local') { return Get-Tree $Root '' }
    if ($Group -eq 'saved') {
        foreach ($name in 'Options.ini', 'Version.ini') {
            Assert-NoLink $Root $name
            if (Test-Path -LiteralPath (Join-Path $Root $name) -PathType Leaf) { $name }
        }
        return Get-Tree $Root 'PilotData'
    }
    foreach ($sub in '', 'Core', 'Menu') {
        Assert-NoLink $Root $sub
        $dir = if ($sub) { Join-Path $Root $sub } else { $Root }
        foreach ($item in Get-Entries $dir) {
            if ($item.PSIsContainer) { continue }
            $wanted = if ($sub) { $item.Name -like 'LazySF2Patch*' }
                else { $item.Name -like 'lazysf2*' -or $item.Name -eq 'StrikeFighters2.ini' -or $item.Name -eq 'winmm.dll' }
            if (-not $wanted) { continue }
            if (Test-Link $item) { throw "Refusing to follow the reparse point $($item.FullName)" }
            if ($sub) { "$sub\$($item.Name)" } else { $item.Name }
        }
    }
}

# Every file in the game folder with its size. A reparse point is listed (size -1) and not entered.
function Get-Listing([string]$Root, [string]$Prefix) {
    $dir = if ($Prefix) { Join-Path $Root $Prefix } else { $Root }
    foreach ($item in Get-Entries $dir) {
        $rel = if ($Prefix) { "$Prefix\$($item.Name)" } else { $item.Name }
        if (Test-Link $item) { [pscustomobject]@{ path = $rel; size = -1 } }
        elseif ($item.PSIsContainer) { Get-Listing $Root $rel }
        else { [pscustomobject]@{ path = $rel; size = $item.Length } }
    }
}

function Get-TacviewNames([string]$Root) {
    Assert-NoLink $Root 'Tacview'
    foreach ($item in Get-Entries (Join-Path $Root 'Tacview')) {
        if (-not $item.PSIsContainer) { $item.Name }
    }
}

function Copy-Over([string]$Source, [string]$Target) {
    [void][System.IO.Directory]::CreateDirectory((Split-Path -Parent $Target))
    # CopyFile refuses to overwrite a read-only or hidden file.
    if ([System.IO.File]::Exists($Target)) { [System.IO.File]::SetAttributes($Target, [System.IO.FileAttributes]::Normal) }
    [System.IO.File]::Copy($Source, $Target, $true)
}

function Save-State {
    if (-not $Out) { throw 'save needs -Out.' }
    Assert-NotRunning
    $outDir = Get-FullPath $Out
    $folders = [ordered]@{
        game  = Get-FullPath (Resolve-GameDir $GameDir)
        saved = Get-FullPath $(if ($SavedDir) { $SavedDir } else { "$env:USERPROFILE\Saved Games\ThirdWire\StrikeFighters2" })
        local = Get-FullPath $(if ($LocalDir) { $LocalDir } else { "$env:LOCALAPPDATA\LazySF2Patch" })
    }
    if (-not (Test-Path -LiteralPath $folders.saved -PathType Container)) { throw "Saved Games folder not found: $($folders.saved)" }
    Assert-OutFolder $outDir $folders

    [void][System.IO.Directory]::CreateDirectory($outDir)
    $files = @()
    foreach ($group in $Groups) {
        foreach ($rel in @(Get-GroupFiles $group $folders[$group])) {
            $source = Join-Path $folders[$group] $rel
            $copy = Join-Path $outDir "$group\$rel"
            $hash = Get-Sha $source
            Copy-Over $source $copy
            if ((Get-Sha $copy) -ne $hash) { throw "The copy of $source does not match." }
            $files += [pscustomobject]@{ group = $group; path = $rel; size = (Get-Item -LiteralPath $copy -Force).Length; sha256 = $hash }
        }
    }
    $state = [ordered]@{
        folders = $folders
        files   = @($files)
        listing = @(Get-Listing $folders.game '')
        tacview = @(Get-TacviewNames $folders.saved)
    }
    # Written last: a save that stopped half way cannot be restored from.
    [System.IO.File]::WriteAllText((Join-Path $outDir 'state.json'), (ConvertTo-Json $state -Depth 4))
    Write-Host "saved: $($files.Count) files to $outDir"
}

# Moves a file into <From>\after\, never over an earlier one, and returns where it went.
function Move-Aside([string]$Source, [string]$Target) {
    [void][System.IO.Directory]::CreateDirectory((Split-Path -Parent $Target))
    $free = $Target
    for ($n = 1; Test-Path -LiteralPath $free; $n++) { $free = "$Target.$n" }
    [System.IO.File]::Move($Source, $free)
    return $free
}

function Restore-State {
    if (-not $From) { throw 'restore needs -From.' }
    Assert-NotRunning
    $fromDir = Get-FullPath $From
    $state = [System.IO.File]::ReadAllText((Join-Path $fromDir 'state.json')) | ConvertFrom-Json
    $overrides = @{ game = $GameDir; saved = $SavedDir; local = $LocalDir }
    $folders = @{}
    foreach ($group in $Groups) {
        $dir = if ($overrides[$group]) { $overrides[$group] } else { $state.folders.$group }
        $folders[$group] = Get-FullPath $dir
    }
    $folders.game = Get-FullPath (Resolve-GameDir $folders.game)
    $files = @($state.files)

    # Look before changing anything: every saved copy, the current files of every group, and every target's path.
    foreach ($file in $files) {
        $rel = "$($file.group)\$($file.path)"
        if ($Groups -notcontains $file.group -or $file.path -match '(^|\\)\.\.(\\|$)|:|^\\') { throw "state.json has a bad path: $rel" }
        Assert-NoLink $fromDir $rel
        $copy = Join-Path $fromDir $rel
        if (-not (Test-Path -LiteralPath $copy -PathType Leaf)) { throw "The saved copy is missing: $copy" }
        if ((Get-Item -LiteralPath $copy -Force).Length -ne $file.size -or (Get-Sha $copy) -ne $file.sha256) { throw "The saved copy differs: $copy" }
    }
    $known = @{}
    foreach ($file in $files) {
        $known["$($file.group)\$($file.path)"] = $true
        Assert-NoLink $folders[$file.group] $file.path
    }
    $new = @()
    foreach ($group in $Groups) {
        foreach ($rel in @(Get-GroupFiles $group $folders[$group])) {
            if (-not $known["$group\$rel"]) { $new += @{ group = $group; path = $rel } }
        }
    }
    $oldTacview = @{}
    foreach ($name in @($state.tacview)) { $oldTacview[$name] = $true }
    foreach ($name in @(Get-TacviewNames $folders.saved)) {
        if (-not $oldTacview[$name]) { $new += @{ group = 'saved'; path = "Tacview\$name" } }
    }

    $problems = @()
    foreach ($file in $new) {
        $source = Join-Path $folders[$file.group] $file.path
        try { $null = Move-Aside $source (Join-Path $fromDir "after\$($file.group)\$($file.path)") }
        catch { $problems += "not moved: $source ($($_.Exception.Message))" }
    }
    foreach ($file in $files) {
        $target = Join-Path $folders[$file.group] $file.path
        $kept = $null
        try {
            if (Test-Path -LiteralPath $target -PathType Leaf) {
                if ((Get-Sha $target) -eq $file.sha256) { continue }
                $kept = Move-Aside $target (Join-Path $fromDir "after\$($file.group)\$($file.path)")
            }
            Copy-Over (Join-Path $fromDir "$($file.group)\$($file.path)") $target
        } catch {
            $where = if ($kept) { "; the file that was there is now $kept" }
            $problems += "not restored: $target ($($_.Exception.Message))$where"
        }
    }

    foreach ($file in $files) {
        $target = Join-Path $folders[$file.group] $file.path
        if (-not (Test-Path -LiteralPath $target -PathType Leaf)) { $problems += "missing: $target" }
        elseif ((Get-Sha $target) -ne $file.sha256) { $problems += "differs: $target" }
    }
    $now = @{}
    foreach ($entry in @(Get-Listing $folders.game '')) { $now[$entry.path] = $entry.size }
    foreach ($entry in @($state.listing)) {
        if (-not $known["game\$($entry.path)"]) {
            if (-not $now.ContainsKey($entry.path)) { $problems += "missing from the game folder: $($entry.path)" }
            elseif ($now[$entry.path] -ne $entry.size) { $problems += "size differs in the game folder: $($entry.path)" }
        }
        $now.Remove($entry.path)
    }
    foreach ($path in @($now.Keys | Sort-Object)) { $problems += "new in the game folder: $path" }
    $tacview = @(Get-TacviewNames $folders.saved)
    foreach ($name in $oldTacview.Keys) {
        if ($tacview -notcontains $name) { $problems += "missing Tacview recording: $name" }
    }

    if ($problems.Count) {
        foreach ($line in $problems) { Write-Host $line }
        exit 1
    }
    Write-Host "restored: $($files.Count) files verified"
}

try {
    if ($Command -eq 'save') { Save-State } else { Restore-State }
    exit 0
} catch {
    Write-Host "$Command stopped: $($_.Exception.Message)"
    exit 1
}
