# SPDX-License-Identifier: Apache-2.0
[CmdletBinding()]
param([string]$Build = 'build/win', [string]$Output = 'dist',
      [string]$Compiler, [switch]$TestBuild, [string]$SigningThumbprint)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if ($TestBuild -and -not $Compiler) { throw 'TestBuild needs an Inno compiler.' }
if ((Get-Content "$root\CMakeLists.txt" -Raw) -notmatch 'project\(CubaseMCP VERSION (\d+\.\d+\.\d+) ') { throw 'Missing CMake version.' }
$version = $Matches[1]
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
$signArgs = @()
if ($SigningThumbprint) {
    if ($SigningThumbprint -notmatch '^[0-9a-f]{40}$') { throw 'Invalid signing certificate thumbprint.' }
    $tool = Get-ChildItem "$([Environment]::GetFolderPath('ProgramFilesX86'))\Windows Kits\10\bin\*\x64\signtool.exe" |
        Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
    if (-not $tool) { throw 'Windows SDK signtool.exe not found.' }
    $options = "sign /sha1 $SigningThumbprint /fd SHA256 /tr http://timestamp.digicert.com /td SHA256"
    $signArgs = @('--define=Sign=1', ('--signtool=authenticode=$q' + $tool + '$q ' + $options + ' $f'))
    $flags = $options.Split(' ')
    foreach ($file in "$stage\cubase-mcp-stdio.exe", "$stage\CubaseMCP.vst3\Contents\x86_64-win\CubaseMCP.vst3") {
        & $tool @flags $file
        if ($LASTEXITCODE) { throw "Signing failed for $file" }
        & $tool verify /pa $file
        if ($LASTEXITCODE) { throw "Signature verification failed for $file" }
    }
}
$zip = Join-Path $Output 'CubaseMCP-windows-x64.zip'
Compress-Archive -Path "$stage\*" -DestinationPath $zip -Force
$files = @($zip)
if ($Compiler) {
    $payload = (Resolve-Path -LiteralPath $stage).Path
    $dir = (Resolve-Path -LiteralPath $Output).Path
    $setup = Join-Path $dir 'CubaseMCP-windows-x64-Setup.exe'
    if ($TestBuild) { $signArgs += '--define=TestBuild=1' }
    & $Compiler --quiet --no-ide-signtools "--output-dir=$dir" "--define=Payload=$payload" "--define=Version=$version" @signArgs "$root\packaging\windows.iss"
    if ($LASTEXITCODE -or -not (Test-Path -LiteralPath $setup)) { throw 'Inno Setup compilation failed.' }
    if ($SigningThumbprint) {
        & $tool verify /pa $setup
        if ($LASTEXITCODE) { throw 'Setup signature verification failed.' }
    }
    $files += $setup
}
$sums = foreach ($path in $files) {
    (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() + '  ' + (Split-Path $path -Leaf)
}
$sums | Set-Content -LiteralPath (Join-Path $Output 'SHA256SUMS-windows') -Encoding ascii
$sums
