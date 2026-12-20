# SPDX-License-Identifier: Apache-2.0
[CmdletBinding()]
param([string]$Build = 'build/win', [string]$Output = 'dist')
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$bundle = Join-Path $Build 'VST3\Release\CubaseMCP.vst3'
$bridge = Join-Path $Build 'bin\Release\cubase-mcp-stdio.exe'
if (-not (Test-Path -LiteralPath $bridge)) { $bridge = Join-Path $Build 'bin\cubase-mcp-stdio.exe' }
$stage = Join-Path $Build ('package-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path "$stage\licenses",$Output -Force | Out-Null
Copy-Item -LiteralPath $bundle -Destination $stage -Recurse -Force
Copy-Item -LiteralPath $bridge,"$root\packaging\install.ps1","$root\docs\windows.md" -Destination $stage
Copy-Item -LiteralPath "$root\LICENSE","$root\NOTICE","$root\packaging\licenses\COMPONENTS.txt" -Destination "$stage\licenses"
Copy-Item -LiteralPath "$root\third_party\nlohmann\LICENSE.MIT" -Destination "$stage\licenses\nlohmann-json-LICENSE.MIT"
Copy-Item -LiteralPath "$root\third_party\vst3sdk\LICENSE.txt" -Destination "$stage\licenses\vst3sdk-LICENSE.txt"
$zip = Join-Path $Output 'CubaseMCP-windows-x64.zip'
Compress-Archive -Path "$stage\*" -DestinationPath $zip -Force
Get-FileHash -LiteralPath $zip | Format-List Path,Hash
