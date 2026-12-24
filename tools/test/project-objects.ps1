# Object files of one MSBuild project, for the check scripts. Dot-source it.

<#
.SYNOPSIS
  Returns the .obj files in ObjectDir that belong to the sources listed in Project (ClCompile entries).

.DESCRIPTION
  An object counts when its base name equals the base name of a listed source. Objects of files that were removed or
  moved from the project, and so have no listed source, are left out.
#>
function Get-ProjectObjects {
    param([Parameter(Mandatory)] [string]$Project, [Parameter(Mandatory)] [string]$ObjectDir)
    if (-not (Test-Path -LiteralPath $Project -PathType Leaf)) { throw "project not found: $Project" }
    $xml = [xml](Get-Content -LiteralPath $Project -Raw)
    $ns = [System.Xml.XmlNamespaceManager]::new($xml.NameTable)
    $ns.AddNamespace('m', 'http://schemas.microsoft.com/developer/msbuild/2003')
    $sources = @($xml.SelectNodes('//m:ClCompile/@Include', $ns) | ForEach-Object { [System.IO.Path]::GetFileNameWithoutExtension($_.Value) })
    if (-not $sources.Count) { throw "no ClCompile sources in project: $Project" }
    $objects = @(Get-ChildItem -LiteralPath $ObjectDir -Filter '*.obj' -File -ErrorAction SilentlyContinue |
        Where-Object { $sources -contains $_.BaseName })
    if (-not $objects.Count) { throw "no object files for the sources of $Project in $ObjectDir" }
    return $objects
}
