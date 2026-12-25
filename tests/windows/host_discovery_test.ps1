# SPDX-License-Identifier: Apache-2.0
$ErrorActionPreference = 'Stop'
Add-Type -Path "$PSScriptRoot/../../packaging/HostDiscovery.cs"
$root = Join-Path ([IO.Path]::GetTempPath()) ('cubase-host-discovery-' + [guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($root) | Out-Null
try {
    foreach ($v in 15,16,17,99) {
        $dir = [IO.Directory]::CreateDirectory("$root/Steinberg/Cubase $v").FullName
        [IO.File]::WriteAllText("$dir/Cubase $v.exe", '')
    }
    [IO.File]::WriteAllText("$root/Steinberg/Cubase 99/Cubase MCP.exe", '')
    $hosts = [CubaseCompanion.HostDiscovery]::Find(@($root))
    if (($hosts.major -join ',') -ne '15,16,17,99') { throw 'Unknown versions were filtered out.' }
    if ($hosts | Where-Object { $_.entry -ne 'unverified' }) { throw 'Version number was taken as capability evidence.' }
    if ([CubaseCompanion.HostDiscovery]::Major('CUBASE99.EXE') -ne 99) { throw 'Compact/case-insensitive name failed.' }
    if ([CubaseCompanion.HostDiscovery]::IsExecutable('Cubase MCP.exe')) { throw 'Unrelated application accepted.' }
    $direct = [CubaseCompanion.HostDiscovery]::Find(@("$root/Steinberg/Cubase 99/Cubase 99.exe"))
    if ($direct.Count -ne 1 -or $direct[0].major -ne 99) { throw 'Explicit executable failed.' }
    & "$PSScriptRoot/../../packaging/install.ps1" -CubaseRoot "$root/Steinberg/Cubase 99" -ProjectOnly -Detect
    $plain = [IO.Directory]::CreateDirectory("$root/Custom/Cubase").FullName
    [IO.File]::WriteAllText("$plain/Cubase.exe", '')
    $unnumbered = [CubaseCompanion.HostDiscovery]::Find(@($plain))
    if ($unnumbered.Count -ne 1 -or $unnumbered[0].major -ne 0 -or $unnumbered[0].server -ne 'cubase-mcp') {
        throw 'Unnumbered host must remain discoverable without an invented version.'
    }
    'Host discovery: unknown versions, explicit paths and capability separation passed.'
} finally {
    # Only the unique temporary fixture directory created above.
    if (([IO.Path]::GetFullPath($root)).StartsWith([IO.Path]::GetTempPath(), [StringComparison]::OrdinalIgnoreCase)) {
        Remove-Item -LiteralPath $root -Recurse -Force
    }
}
