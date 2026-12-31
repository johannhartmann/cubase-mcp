# SPDX-License-Identifier: Apache-2.0
[CmdletBinding()]
param([string]$Build = 'build/win', [string]$Output = 'dist',
      [ValidateSet('x64','arm64')][string]$Architecture = 'x64',
      [string]$Compiler, [switch]$TestBuild, [string]$SigningThumbprint, [switch]$AzureSigning)
$ErrorActionPreference = 'Stop'
if ($AzureSigning -and $SigningThumbprint) { throw 'Select only one signing provider.' }
$root = Split-Path $PSScriptRoot -Parent
if ($TestBuild -and -not $Compiler) { throw 'TestBuild needs an Inno compiler.' }
if ((Get-Content "$root\CMakeLists.txt" -Raw) -notmatch 'project\(CubaseMCP VERSION (\d+\.\d+\.\d+) ') { throw 'Missing CMake version.' }
$version = $Matches[1]
# scripts/build_windows_arm.ps1 keeps the two passes of the Arm build in separate directories.
$arm = $Architecture -eq 'arm64'
$bundle = Join-Path $Build $(if ($arm) { 'arm64ec\VST3\Release\CubaseMCP.vst3' } else { 'VST3\Release\CubaseMCP.vst3' })
$bridge = Join-Path $Build $(if ($arm) { 'arm64\bin\Release\cubase-mcp-stdio.exe' } else { 'bin\Release\cubase-mcp-stdio.exe' })
$binary = if ($arm) { 'Contents\arm64x-win\CubaseMCP.vst3' } else { 'Contents\x86_64-win\CubaseMCP.vst3' }
if (-not (Test-Path -LiteralPath $bridge)) { $bridge = Join-Path $Build 'bin\cubase-mcp-stdio.exe' }
$stage = Join-Path $Build ('package-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path "$stage\licenses",$Output -Force | Out-Null
& "$PSScriptRoot\build_companion.ps1" -Output "$stage\companion" -Version $version
Copy-Item -LiteralPath $bundle -Destination $stage -Recurse -Force
Copy-Item -LiteralPath $bridge,"$root\packaging\install.ps1","$root\packaging\HostDiscovery.cs","$root\packaging\DisplayName.cs","$root\docs\windows.md","$root\packaging\pkg-scripts\select-tracks.xml" -Destination $stage
Copy-Item -LiteralPath "$root\LICENSE","$root\NOTICE","$root\packaging\licenses\COMPONENTS.txt" -Destination "$stage\licenses"
Copy-Item -LiteralPath "$root\third_party\nlohmann\LICENSE.MIT" -Destination "$stage\licenses\nlohmann-json-LICENSE.MIT"
Copy-Item -LiteralPath "$root\third_party\vst3sdk\LICENSE.txt" -Destination "$stage\licenses\vst3sdk-LICENSE.txt"
$signArgs = @()
if ($SigningThumbprint -or $AzureSigning) {
    $tool = Get-ChildItem "$([Environment]::GetFolderPath('ProgramFilesX86'))\Windows Kits\10\bin\*\x64\signtool.exe" |
        Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
    if (-not $tool) { throw 'Windows SDK signtool.exe not found.' }
    if ($AzureSigning) {
        . "$PSScriptRoot\azure_signing.ps1"
        $config = New-ArtifactSigningConfig
        $flags = @('sign','/fd','SHA256','/tr','http://timestamp.acs.microsoft.com','/td','SHA256',
                   '/dlib',$config.Dlib,'/dmdf',$config.Metadata)
    } else {
        if ($SigningThumbprint -notmatch '^[0-9a-f]{40}$') { throw 'Invalid signing certificate thumbprint.' }
        $flags = @('sign','/sha1',$SigningThumbprint,'/fd','SHA256','/tr','http://timestamp.digicert.com','/td','SHA256')
    }
    $options = ($flags | ForEach-Object { if ($_ -match '\s') { '$q' + $_ + '$q' } else { $_ } }) -join ' '
    $signArgs = @('--define=Sign=1', ('--signtool=authenticode=$q' + $tool + '$q ' + $options + ' $f'))
    foreach ($file in "$stage\cubase-mcp-stdio.exe", "$stage\CubaseMCP.vst3\$binary", "$stage\companion\Cubase MCP.exe") {
        & $tool @flags $file
        if ($LASTEXITCODE) { throw "Signing failed for $file" }
        & $tool verify /pa $file
        if ($LASTEXITCODE) { throw "Signature verification failed for $file" }
        if ($AzureSigning) { Assert-ReleaseSignature $file }
    }
}
$zip = Join-Path $Output "CubaseMCP-windows-$Architecture.zip"
Compress-Archive -Path "$stage\*" -DestinationPath $zip -Force
$files = @($zip)
if ($Compiler) {
    $payload = (Resolve-Path -LiteralPath $stage).Path
    $dir = (Resolve-Path -LiteralPath $Output).Path
    $setup = Join-Path $dir "CubaseMCP-windows-$Architecture-Setup.exe"
    if ($TestBuild) { $signArgs += '--define=TestBuild=1' }
    & $Compiler --quiet --no-ide-signtools "--output-dir=$dir" "--define=Payload=$payload" "--define=Version=$version" "--define=Architecture=$Architecture" @signArgs "$root\packaging\windows.iss"
    if ($LASTEXITCODE -or -not (Test-Path -LiteralPath $setup)) { throw 'Inno Setup compilation failed.' }
    if ($SigningThumbprint -or $AzureSigning) {
        & $tool verify /pa $setup
        if ($LASTEXITCODE) { throw 'Setup signature verification failed.' }
        if ($AzureSigning) { Assert-ReleaseSignature $setup }
    }
    $files += $setup
}
$sums = foreach ($path in $files) {
    (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() + '  ' + (Split-Path $path -Leaf)
}
$sums | Set-Content -LiteralPath (Join-Path $Output "SHA256SUMS-windows-$Architecture") -Encoding ascii
$sums
