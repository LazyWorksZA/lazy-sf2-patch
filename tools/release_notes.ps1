<#
.SYNOPSIS
  Gives the changelog's entries for one release. Exit code 1 when there are none, or when "## Unreleased" still has entries.

.PARAMETER Key
  The whole version token of the heading: 1.3.0 never finds 1.3.0-alpha, nor the other way round.

.EXAMPLE
  .\tools\release_notes.ps1 -Key 1.3.0-alpha
#>
param([Parameter(Mandatory)] [string]$Key, [string]$Changelog = (Join-Path $PSScriptRoot '..\CHANGELOG.md'))
$ErrorActionPreference = 'Stop'
$text = Get-Content -Raw -LiteralPath $Changelog
function Get-Sections([string]$Heading) {
    [regex]::Matches($text, "(?msi)^## \[?$([regex]::Escape($Heading))\]?(?=[ \t]|\r?$)[^\n]*(?:\n|\z)(.*?)(?=^## |\z)") | ForEach-Object { $_.Groups[1].Value.Trim() }
}
$entry = '(?m)^[ \t]*[^#\s]'   # any text but a subheading
if (@(Get-Sections 'Unreleased') -match $entry) { throw "Unreleased still has entries: move them under ""## $Key"" in CHANGELOG.md" }
$notes = @(Get-Sections $Key)
if ($notes.Count -gt 1) { throw "CHANGELOG.md has more than one ""## $Key""" }
if ("$notes" -notmatch $entry) { throw "CHANGELOG.md has no entries under ""## $Key""" }
$notes[0]
