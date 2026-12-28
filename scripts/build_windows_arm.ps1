# SPDX-License-Identifier: Apache-2.0
# Build the Arm64X plug-in and the Arm64 bridge for Windows on Arm, and test them when this machine can run them.
# Needs the MSVC ARM64 and ARM64EC build tools (17.11 or later) and CMake 3.25+.
[CmdletBinding()]
param([string]$Build = 'build/arm', [string]$Output = 'dist-arm', [switch]$SkipTests)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$native = Join-Path $Build 'arm64'
$hybrid = Join-Path $Build 'arm64ec'

function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE) { throw "$Program failed with exit code $LASTEXITCODE." }
}
function Assert-Machine([string]$Path, [string]$Expected) {
    # Read all output first: selecting in the pipeline stops dumpbin early and leaves a random exit code.
    $headers = & $dumpbin /nologo /headers $Path
    if ($LASTEXITCODE) { throw "dumpbin failed for $Path with exit code $LASTEXITCODE." }
    $header = ($headers | Select-String ' machine \(' | Select-Object -First 1).Line.Trim()
    if ($header -ne $Expected) { throw "$Path is '$header', expected '$Expected'." }
    Write-Host "$(Split-Path $Path -Leaf): $header"
}

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$dumpbin = & $vswhere -latest -products '*' -find 'VC\Tools\MSVC\**\bin\Host*\*\dumpbin.exe' | Select-Object -First 1
if (-not $dumpbin) { throw 'Install the Visual Studio C++ build tools.' }

# The Arm64 pass comes first: the Arm64EC pass links its objects into the same DLL.
Invoke-Checked cmake @('-S', $root, '-B', $native, '-A', 'ARM64')
Invoke-Checked cmake @('--build', $native, '--config', 'Release', '--parallel', '4')
$nativePath = (Resolve-Path -LiteralPath $native).Path
Invoke-Checked cmake @('-S', $root, '-B', $hybrid, '-A', 'ARM64EC', "-DCUBASE_MCP_ARM64_BUILD=$nativePath")
Invoke-Checked cmake @('--build', $hybrid, '--config', 'Release', '--parallel', '4')

$bundle = Join-Path $hybrid 'VST3\Release\CubaseMCP.vst3'
$bridge = Join-Path $native 'bin\Release\cubase-mcp-stdio.exe'
Assert-Machine "$bundle\Contents\arm64x-win\CubaseMCP.vst3" 'AA64 machine (ARM64) (ARM64X)'
Assert-Machine $bridge 'AA64 machine (ARM64)'

if (-not $SkipTests) {
    foreach ($dir in $native, $hybrid) {
        Invoke-Checked ctest @('--test-dir', $dir, '-C', 'Release', '--output-on-failure')
    }
}

New-Item -ItemType Directory -Path $Output -Force | Out-Null
Copy-Item -LiteralPath $bundle -Destination $Output -Recurse -Force
Copy-Item -LiteralPath $bridge -Destination $Output -Force
Write-Host "Built $Output"
