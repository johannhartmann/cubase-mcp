# SPDX-License-Identifier: Apache-2.0
# Build against the Windows inbox .NET Framework. No additional runtime for musicians.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Output, [Parameter(Mandatory)][version]$Version)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$csc = & $vswhere -latest -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild\Current\Bin\Roslyn\csc.exe' | Select-Object -First 1
if (!$csc) { throw 'Install Visual Studio Build Tools with MSBuild and Roslyn.' }
$ref = "${env:ProgramFiles(x86)}\Reference Assemblies\Microsoft\Framework\.NETFramework\v4.8"
$refs = 'mscorlib','System','System.Core','System.Net.Http','System.Web.Extensions','WindowsBase','PresentationCore',
        'PresentationFramework','System.Xaml','System.Drawing','System.Windows.Forms','System.Xml'
$argsRef = $refs | ForEach-Object { "/reference:$ref\$_.dll" }
$src = Get-ChildItem "$root\companion\Windows\*.cs" -File | ForEach-Object FullName
$src += "$root\packaging\HostDiscovery.cs","$root\packaging\DisplayName.cs"
# .NET resolves a relative path against the directory of the process, not the one of PowerShell.
$dir = [IO.Directory]::CreateDirectory($PSCmdlet.GetUnresolvedProviderPathFromPSPath($Output)).FullName
$metadata = Join-Path (Split-Path $dir) ('CompanionVersion-' + [guid]::NewGuid().ToString('N') + '.cs')
'[assembly:System.Reflection.AssemblyVersion("' + $Version + '.0")]' | Set-Content $metadata -Encoding ascii
try {
    & $csc /nologo /target:winexe /platform:x64 /optimize+ /deterministic /nostdlib /langversion:latest /codepage:65001 @argsRef "/resource:$root\packaging\ui-languages.json,ui-languages.json" "/win32icon:$root\packaging\icons\Cubase-MCP.ico" "/out:$dir\Cubase MCP.exe" $metadata @src
    if ($LASTEXITCODE) { throw 'Windows companion build failed.' }
} finally { [IO.File]::Delete($metadata) }
Copy-Item -LiteralPath "$root\packaging\windows_clients.ps1","$root\packaging\windows_skills.ps1","$root\packaging\windows_assistants.ps1" -Destination $dir
$skills = "$root\.agents\skills"
foreach ($folder in Get-ChildItem $skills -Directory -Filter 'cubase-*') {
    foreach ($file in Get-ChildItem $folder.FullName -Recurse -File -Include '*.md','*.py') {
        $dest = Join-Path "$dir\skills" $file.FullName.Substring($skills.Length+1)
        [IO.Directory]::CreateDirectory((Split-Path $dest)) | Out-Null
        Copy-Item -LiteralPath $file.FullName -Destination $dest
    }
}
