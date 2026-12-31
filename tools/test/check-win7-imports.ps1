<#
.SYNOPSIS
  Fails if a DLL imports a function that Windows 7 does not have and the C++ library is known to bring in.

.DESCRIPTION
  Windows cannot load a DLL with such an import on Windows 7. src/win7_imports.* replaces them. Runs dumpbin /imports on each
  DLL, and exits 1 if one imports a forbidden function, or if no imports could be read.

.EXAMPLE
  .\tools\test\check-win7-imports.ps1 build\Release\winmm.dll [another.dll ...]
#>
param(
    [Parameter(Mandatory, Position = 0, ValueFromRemainingArguments)] [string[]]$Dll,
    [string[]]$Forbid = @('GetSystemTimePreciseAsFileTime', 'CreateFile2')
)
$ErrorActionPreference = 'Stop'
if (-not (Get-Command dumpbin.exe -ErrorAction SilentlyContinue)) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw 'Visual Studio with the C++ x86/x64 toolset was not found.' }
    $env:Path = "$(Split-Path $vswhere);$env:Path"
    & (Join-Path $vs 'Common7\Tools\Launch-VsDevShell.ps1') -Arch x86 -HostArch amd64 -SkipAutomaticLocation | Out-Null
}
$bad = 0
foreach ($d in $Dll) {
    if (-not (Test-Path -LiteralPath $d)) { throw "not found: $d" }
    $lines = dumpbin /nologo /imports (Resolve-Path -LiteralPath $d).Path
    if ($LASTEXITCODE) { throw "dumpbin failed on $d ($LASTEXITCODE)" }
    # A function line is its hint (hex) and its name; a delay-loaded one has an address before them.
    $names = @($lines | Where-Object { $_ -match '^\s+(?:[0-9A-F]{8}\s+)?[0-9A-F]{1,4}\s+([A-Za-z_?@]\S*)\s*$' } | ForEach-Object { $Matches[1] })
    if ($names -notcontains 'GetProcAddress') { throw "could not read the imports of ${d}: GetProcAddress is not among the $($names.Count) names" }
    $found = @($Forbid | Where-Object { $names -contains $_ })
    if ($found) { Write-Host "${d}: imports $($found -join ', '), which Windows 7 does not have"; $bad++ }
    else { Write-Host "${d}: $($names.Count) functions imported by name, none of $($Forbid -join ', ')" }
}
if ($bad) { exit 1 }
exit 0
