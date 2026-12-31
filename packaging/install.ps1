# SPDX-License-Identifier: Apache-2.0
# Windows PowerShell 5.1 or PowerShell 7. Per-user install from an extracted release.
[CmdletBinding()]
param(
    [string]$Source,
    [string[]]$CubaseRoot,
    [string[]]$Connect = @(),
    [switch]$ProjectOnly,
    [switch]$NoCompanion,
    [switch]$Observe,
    [switch]$Detect, [switch]$Check, [switch]$Uninstall
)
$ErrorActionPreference = 'Stop'
# With powershell.exe -File, 5.1 sets PSScriptRoot after parameter binding.
if (-not $PSBoundParameters.ContainsKey('Source')) { $Source = $PSScriptRoot }
# The architecture of Windows itself. An emulated x64 process on Arm sees AMD64 in its own environment.
$machine = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment').PROCESSOR_ARCHITECTURE
if (-not [Environment]::Is64BitProcess -or $machine -notin 'AMD64','ARM64') {
    throw 'Use a 64-bit PowerShell session on Windows x64 or Windows on Arm.'
}
if (($Detect -and $Check) -or ($Uninstall -and ($Detect -or $Check))) { throw 'Choose only one action.' }
$clients = @($Connect -split ',' | Where-Object { $_ } | Sort-Object -Unique)
foreach ($client in $clients) {
    if ($client -notin 'codex','claude-code') { throw "Unknown client $client. Choose codex or claude-code." }
}

# Use the same discovery implementation as the companion; no major-version allowlist.
if (-not ('CubaseCompanion.HostDiscovery' -as [type])) {
    Add-Type -Path (Join-Path $PSScriptRoot 'HostDiscovery.cs')
}
$hostsFound = @([CubaseCompanion.HostDiscovery]::Find([string[]]$CubaseRoot))
foreach ($h in $hostsFound) {
    $build = (Get-Item -LiteralPath $h.executable).VersionInfo.FileVersion
    Write-Host "Cubase $($h.major) $build  $($h.executable)"
}
# Installation is not proof of host capability. The live status probe reports
# whether the host actually offers a project or insert entry point.
if (-not $hostsFound -and -not $Uninstall) { throw 'No Cubase installation found. Use -CubaseRoot for a custom installation.' }
if ($Detect) { return }
$baseDir = Join-Path $env:LOCALAPPDATA 'cubase-mcp'
$runtime = Join-Path $baseDir 'runtime'
$bridge = Join-Path $runtime 'cubase-mcp-stdio.exe'
$config = Join-Path $runtime 'hosts.json'
$vstDir = Join-Path $env:LOCALAPPDATA 'Programs\Common\VST3'
$bundle = Join-Path $vstDir 'CubaseMCP.vst3'
$binary = if ($machine -eq 'ARM64') { 'Contents\arm64x-win\CubaseMCP.vst3' } else { 'Contents\x86_64-win\CubaseMCP.vst3' }
$installed = Join-Path $bundle $binary
$state = if (Test-Path -LiteralPath $config) { Get-Content -LiteralPath $config -Raw | ConvertFrom-Json }

function Test-StatusBridge {
    param([string]$Program, [int]$Major, [switch]$RequireLive)
    $probeArgs = @('--status')
    if ($Major -gt 0) { $probeArgs += @('--cubase', [string]$Major) }
    $response = '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"cubase_status","arguments":{}}}' |
        & $Program @probeArgs | ConvertFrom-Json
    $s = $response.result.structuredContent
    if ($LASTEXITCODE -ne 0 -or $null -eq $s.connected) { throw "MCP self-test failed for Cubase $Major." }
    if ($s.connected -and $s.cubase.major -eq $Major) {
        Write-Host "Cubase $Major connected via $($s.cubase.entry), active project = $($s.project.open)"
    } else {
        Write-Host "Cubase $Major offline. $($s.note)"
        if ($RequireLive) { return $false }
    }
    return $true
}

if ($Check) {
    if (-not (Test-Path -LiteralPath $installed) -or -not $state) { throw 'Install MCP for Cubase first.' }
    $any = $false
    foreach ($h in $hostsFound) {
        if (Test-StatusBridge $bridge $h.major -RequireLive) { $any = $true }
    }
    if (-not $any) { throw 'No connected Cubase instance.' }
    return
}

if ($clients) {
    $helpers = Join-Path $PSScriptRoot 'windows_clients.ps1'
    if (!(Test-Path -LiteralPath $helpers)) { $helpers = Join-Path $PSScriptRoot 'companion\windows_clients.ps1' }
    . $helpers
}

function Assert-CompanionClosed {
    if (Get-Process 'Cubase MCP' -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -eq "$runtime\companion\Cubase MCP.exe" }) {
        throw 'Close the MCP for Cubase setup and diagnostics window first.'
    }
}

# Move only complete managed directories. Never delete a project, preference file or backup.
function Assert-RegularPath([string]$Path) {
    $item = Get-Item -LiteralPath $Path -Force -ErrorAction SilentlyContinue
    if ($item -and ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Refusing to replace a linked installation at $Path."
    }
}
foreach ($p in $baseDir,$runtime,$vstDir,$bundle) { Assert-RegularPath $p }
$previous = Join-Path $baseDir ('backup-' + [guid]::NewGuid().ToString('N'))
if ($Uninstall) {
    Assert-CompanionClosed
    if (-not $state -or $state.product -ne 'cubase-mcp') { throw 'No managed user installation found.' }
    if ((Get-FileHash -LiteralPath $installed).Hash -ne $state.pluginHash -or
        (Get-FileHash -LiteralPath $bridge).Hash -ne $state.bridgeHash) { throw 'Installed files changed. Preserving them.' }
    if (Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Path -in $state.hosts.executable }) {
        throw 'Quit Cubase before uninstalling.'
    }
    New-Item -ItemType Directory -Path $previous | Out-Null
    Move-Item -LiteralPath $bundle -Destination $previous
    try { Move-Item -LiteralPath $runtime -Destination $previous }
    catch { Move-Item -LiteralPath "$previous\CubaseMCP.vst3" -Destination $bundle; throw }
    Write-Host "Uninstalled. Backup in $previous. Client entries are retained."
    return
}

$sourceBundle = Join-Path $Source 'CubaseMCP.vst3'
$sourceBridge = Join-Path $Source 'cubase-mcp-stdio.exe'
if (-not (Test-Path -LiteralPath "$sourceBundle\$binary" -PathType Leaf)) {
    $wanted = if ($machine -eq 'ARM64') { 'arm64' } else { 'x64' }
    throw "This package is for another processor. Use the CubaseMCP-windows-$wanted download."
}
$pluginHash = (Get-FileHash -LiteralPath "$sourceBundle\$binary").Hash
$bridgeHash = (Get-FileHash -LiteralPath $sourceBridge).Hash
if (Test-Path -LiteralPath "$env:CommonProgramFiles\VST3\CubaseMCP.vst3") { throw 'A system-wide MCP for Cubase is already installed. Avoid duplicate VST3 classes.' }
if ((Test-Path -LiteralPath $runtime) -and ($state.product -ne 'cubase-mcp' -or
    (Get-FileHash -LiteralPath $bridge).Hash -ne $state.bridgeHash)) { throw "Unknown or changed runtime at $runtime." }
$oldHash = if (Test-Path -LiteralPath $installed) { (Get-FileHash -LiteralPath $installed).Hash }
           elseif (Test-Path -LiteralPath $bundle) { 'other files' }
if ($oldHash -and $oldHash -ne $pluginHash -and ($state.product -ne 'cubase-mcp' -or $oldHash -ne $state.pluginHash)) {
    throw "Unknown or changed plug-in at $bundle. Preserving it."
}
$replacePlugin = $oldHash -ne $pluginHash
if ($replacePlugin -and (Get-Process -ErrorAction SilentlyContinue |
    Where-Object { $_.Path -in $hostsFound.executable })) { throw 'Quit Cubase before installing a different VST3 build.' }
foreach ($client in $clients) { $null = Get-ClientCommand $client }
# Never replace an existing access policy. Set the requested policy before
# exposing a plug-in that would otherwise default to full local access.
$firstInstall = -not (Test-Path -LiteralPath $baseDir) -and -not (Test-Path -LiteralPath $bundle)
if ($Observe -or $firstInstall) {
    New-Item -ItemType Directory -Force -Path $baseDir | Out-Null
    $access = Join-Path $baseDir 'access.json'
    Assert-RegularPath $access
    if (-not (Test-Path -LiteralPath $access)) {
        $policy = if ($Observe) { '{"default":"observe"}' } else { '{"default":"assist"}' }
        $bytes = [Text.Encoding]::UTF8.GetBytes($policy)
        $stream = [IO.File]::Open($access, 'CreateNew', 'Write', 'None')
        try { $stream.Write($bytes, 0, $bytes.Length) } finally { $stream.Dispose() }
    }
}
$servers = [ordered]@{}
foreach ($h in $hostsFound) {
    $servers[$h.server] = [ordered]@{command=$bridge; args=$(if ($h.major -gt 0) { @('--cubase', [string]$h.major) } else { @() })}
}
$manifest = [ordered]@{product='cubase-mcp'; pluginHash=$pluginHash; bridgeHash=$bridgeHash; hosts=$hostsFound; mcpServers=$servers}
if (!$NoCompanion -and (Test-Path -LiteralPath "$Source\companion\Cubase MCP.exe" -PathType Leaf)) {
    $manifest.companionHash = (Get-FileHash -LiteralPath "$Source\companion\Cubase MCP.exe").Hash
    $manifest.helperHashes = @(Get-ChildItem -LiteralPath "$Source\companion" -Filter '*.ps1' | Sort-Object Name |
        ForEach-Object { (Get-FileHash -LiteralPath $_.FullName).Hash })
}
$json = $manifest | ConvertTo-Json -Depth 6
$replaceRuntime = -not $state -or $json -ne (Get-Content -LiteralPath $config -Raw).Trim()
if ($replacePlugin -or $replaceRuntime) {
    Assert-CompanionClosed
    New-Item -ItemType Directory -Force -Path $baseDir,$vstDir | Out-Null
    $stage = Join-Path $baseDir ('staging-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path "$stage\runtime" -Force | Out-Null
    Copy-Item -LiteralPath $sourceBridge -Destination "$stage\runtime"
    if ($manifest.companionHash) {
        Copy-Item -LiteralPath "$Source\companion" -Destination "$stage\runtime" -Recurse
    }
    # Keep a locally installed standalone encoder on upgrade. New installations
    # can use tools\ffmpeg.exe outside the managed runtime.
    $encoder = Join-Path $runtime 'ffmpeg.exe'
    if (Test-Path -LiteralPath $encoder -PathType Leaf) {
        Assert-RegularPath $encoder
        Copy-Item -LiteralPath $encoder -Destination "$stage\runtime"
    }
    Copy-Item -LiteralPath "$Source\licenses" -Destination "$stage\runtime" -Recurse
    $json | Set-Content -LiteralPath "$stage\runtime\hosts.json" -Encoding UTF8
    if ($replacePlugin) { Copy-Item -LiteralPath $sourceBundle -Destination $stage -Recurse -Force }
    foreach ($h in $hostsFound) { $null = Test-StatusBridge "$stage\runtime\cubase-mcp-stdio.exe" $h.major }
    $moves = @()
    try {
        foreach ($dest in @($runtime,$bundle)) {
            if ($dest -eq $bundle -and -not $replacePlugin) { continue }
            $leaf = Split-Path $dest -Leaf
            if (Test-Path -LiteralPath $dest) {
                New-Item -ItemType Directory -Path $previous -Force | Out-Null
                Move-Item -LiteralPath $dest -Destination "$previous\$leaf"
                $moves += @{from="$previous\$leaf"; to=$dest}
            }
            Move-Item -LiteralPath "$stage\$leaf" -Destination $dest
            $moves += @{from=$dest; to="$stage\$leaf"}
        }
        if ((Get-FileHash -LiteralPath $installed).Hash -ne $pluginHash -or
            (Get-FileHash -LiteralPath $bridge).Hash -ne $bridgeHash) { throw 'Verification failed.' }
    } catch {
        [array]::Reverse($moves)
        foreach ($move in $moves) { Move-Item -LiteralPath $move.from -Destination $move.to }
        throw
    }
    [IO.Directory]::Delete($stage, $false)
} else { Write-Host 'The installed files and configuration are current.' }
Write-Host "Installed $bundle and $bridge"
# Cubase discovers Project Logical Editor presets at startup.
try {
    $presetRoot = Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'Steinberg\Cubase\User Presets\Project Logical Editor'
    $preset = Join-Path $presetRoot 'MCP for Cubase - Select tracks.xml'
    if (-not (Test-Path -LiteralPath $preset)) {
        [void][IO.Directory]::CreateDirectory($presetRoot)
        [IO.File]::Copy((Join-Path $Source 'select-tracks.xml'), $preset, $false)
    }
} catch { Write-Warning "Selection preset unavailable. $($_.Exception.Message)" }
# Cubase keeps the plug-in name from the first activation. An old label must not fail the installation.
try {
    if (-not ('CubaseCompanion.DisplayName' -as [type])) {
        $xml = if ($PSVersionTable.PSVersion.Major -le 5) { @{ReferencedAssemblies='System.Xml'} } else { @{} }
        Add-Type -Path (Join-Path $Source 'DisplayName.cs') @xml
    }
    $names = [CubaseCompanion.DisplayName]::Update($env:APPDATA, [Func[bool]] { [CubaseCompanion.HostDiscovery]::Running() })
    foreach ($copy in $names.Backups) { Write-Host "Updated the plug-in name in the Cubase preferences. Backup: $copy" }
    foreach ($message in $names.Errors) { Write-Warning "Could not update the plug-in name. $message" }
    if ($names.CubaseOpen) { Write-Warning 'Cubase still shows the old plug-in name. Quit Cubase and use Check display name under Troubleshooting.' }
} catch { Write-Warning "Could not update the plug-in name. $($_.Exception.Message)" }
foreach ($h in $hostsFound) {
    Write-Host 'Activate MCP for Cubase under Project Plug-ins if your host offers it. Run the live check to verify its capabilities.'
    foreach ($client in $clients) { Set-ClientConnection $client $h.server $h.major }
    $null = Test-StatusBridge $bridge $h.major
}
Write-Host "Client commands and detected versions saved in $config"
