<#
.SYNOPSIS
  One-command x86 build. Produces build\<Config>\winmm.dll.

.DESCRIPTION
  The last line is "BUILD OK", or an error that ends in "BUILD FAILED: <reason>". The error also stops a script that calls this one.

.EXAMPLE
  .\build.ps1             # Release
  .\build.ps1 -Config Debug
  .\build.ps1 -Target lazysf2-net-tests   # only the tests, for quick red-green cycles
#>
param([ValidateSet('Release', 'Debug')] [string]$Config = 'Release', [string]$Target)
$ErrorActionPreference = 'Stop'

Push-Location $PSScriptRoot
try {
    # Enter the Visual Studio developer shell (x86 target) unless we are already in one.
    if (-not $env:VCPKG_ROOT -or -not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
        $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if (-not $vs) { throw 'Visual Studio with the C++ x86/x64 toolset was not found.' }
        $env:Path = "$(Split-Path $vswhere);$env:Path"   # Launch-VsDevShell needs vswhere on PATH
        & (Join-Path $vs 'Common7\Tools\Launch-VsDevShell.ps1') -Arch x86 -HostArch amd64 -SkipAutomaticLocation | Out-Null
    }
    cmake --preset x86
    if ($LASTEXITCODE) { throw "configure failed ($LASTEXITCODE)" }
    if ($Target) { cmake --build --preset "x86-$($Config.ToLower())" --target $Target }
    else { cmake --build --preset "x86-$($Config.ToLower())" }
    if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
    Write-Host 'BUILD OK'
} catch {
    throw "BUILD FAILED: $_"
} finally {
    Pop-Location
}
