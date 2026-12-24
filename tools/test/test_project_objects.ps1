# Tests for project-objects.ps1. Uses fake project and object folders in a fresh temp directory only.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'project-objects.ps1')
$root = Join-Path ([System.IO.Path]::GetTempPath()) "project objects [test] $([guid]::NewGuid().ToString('N').Substring(0,8))"
$script:failures = 0

function Assert-That([bool]$Ok, [string]$What) {
    if (-not $Ok) { $script:failures++; Write-Host "FAIL: $What" }
}
function Set-File([string]$Path, [string]$Text = 'x') {
    [void][System.IO.Directory]::CreateDirectory((Split-Path -Parent $Path))
    [System.IO.File]::WriteAllText($Path, $Text)
}
function New-Project([string]$Sources) {
    $xml = @"
<?xml version="1.0" encoding="utf-8"?>
<Project DefaultTargets="Build" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">
  <ItemGroup>
$Sources
  </ItemGroup>
</Project>
"@
    $path = Join-Path $root "p$([guid]::NewGuid().ToString('N').Substring(0,6))\app.vcxproj"
    Set-File $path $xml
    return $path
}
function Get-Names($Files) { @($Files | ForEach-Object { $_.Name } | Sort-Object) }

try {
    $obj = Join-Path $root 'obj'

    # Listed sources (.cpp in a subfolder, .c at top level) return their objects; a leftover object does not.
    Set-File "$obj\alpha.obj"
    Set-File "$obj\beta.obj"
    Set-File "$obj\old.obj"
    $proj = New-Project @'
    <ClCompile Include="C:\src\sub\alpha.cpp" />
    <ClCompile Include="C:\src\beta.c" />
'@
    $got = Get-Names (Get-ProjectObjects -Project $proj -ObjectDir $obj)
    Assert-That (($got -join ',') -eq 'alpha.obj,beta.obj') "listed sources, .c and .cpp: got [$($got -join ',')]"
    Assert-That (-not ($got -contains 'old.obj')) 'leftover object is not returned'
    $first = @(Get-ProjectObjects -Project $proj -ObjectDir $obj)[0]
    Assert-That ($first -is [System.IO.FileInfo]) 'returns FileInfo objects'

    # A listed source without an object is skipped; the other objects still come back.
    $proj2 = New-Project @'
    <ClCompile Include="gamma.cpp" />
    <ClCompile Include="alpha.cpp" />
'@
    $got2 = Get-Names (Get-ProjectObjects -Project $proj2 -ObjectDir $obj)
    Assert-That (($got2 -join ',') -eq 'alpha.obj') "missing object is skipped: got [$($got2 -join ',')]"

    # Missing project throws and names it.
    $missing = Join-Path $root 'nope\missing.vcxproj'
    $err = $null
    try { Get-ProjectObjects -Project $missing -ObjectDir $obj | Out-Null } catch { $err = "$_" }
    Assert-That ($err -match 'missing\.vcxproj') "missing project throws, naming it: $err"

    # Project without sources throws and names it.
    $empty = New-Project ''
    $err = $null
    try { Get-ProjectObjects -Project $empty -ObjectDir $obj | Out-Null } catch { $err = "$_" }
    Assert-That ($err -match 'app\.vcxproj') "no sources throws, naming the project: $err"

    # Sources listed, but no object in the folder: throws and names the project.
    $noObj = Join-Path $root 'empty-obj'
    [void][System.IO.Directory]::CreateDirectory($noObj)
    $err = $null
    try { Get-ProjectObjects -Project $proj -ObjectDir $noObj | Out-Null } catch { $err = "$_" }
    Assert-That ($err -match 'app\.vcxproj') "no object present throws, naming the project: $err"
}
finally {
    if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
}
if ($script:failures) { Write-Host "FAILED ($script:failures)"; exit 1 }
Write-Host 'ALL PASSED'
exit 0
