# SPDX-License-Identifier: Apache-2.0
param([ValidateSet('x64','arm64')][string]$Architecture = 'x64',
      [string]$Archive = "dist/CubaseMCP-windows-$Architecture.zip")
$ErrorActionPreference = 'Stop'
$folder, $otherFolder = if ($Architecture -eq 'arm64') { 'arm64x-win','x86_64-win' } else { 'x86_64-win','arm64x-win' }
$root = Join-Path (Resolve-Path .).Path ('build\installer test ' + [guid]::NewGuid().ToString('N'))
$oldLocal = $env:LOCALAPPDATA
$oldRoaming = $env:APPDATA
$oldCommon = $env:CommonProgramFiles
$oldCodex = $env:CODEX_HOME
try {
    $env:LOCALAPPDATA = "$root\user"
    $env:APPDATA = "$root\roaming"
    $env:CommonProgramFiles = "$root\common"
    $env:CODEX_HOME = "$root\codex"
    $setup = "$root\package\install.ps1"
    Expand-Archive -LiteralPath $Archive -DestinationPath "$root\package"
    $runtime = "$root\user\cubase-mcp\runtime"
    $plugin = "$root\user\Programs\Common\VST3\CubaseMCP.vst3"
    $app = "$root\Steinberg"
    $failed = $false
    try { & $setup -CubaseRoot $app } catch { $failed = $_.Exception.Message -like 'No Cubase*' }
    if (-not $failed -or (Test-Path -LiteralPath $runtime)) { throw 'Expected no detected hosts.' }
    foreach ($v in 15,16,17,99) {
        $name = if ($v -eq 16) { 'Cubase 16.exe' } else { "Cubase$v.exe" }
        New-Item -ItemType File -Path "$app\Cubase $v\$name" -Force | Out-Null
        $names = "$env:APPDATA\Steinberg\Cubase ${v}_64\VstPlugInfoV4.xml"
        New-Item -ItemType Directory -Path (Split-Path $names) -Force | Out-Null
        Set-Content $names '<a><obj class="VstPlugInfo"><string name="uid" value="5B7E2A116C4D4F0A9E3B1C770F1A2B3C"/><string name="name" value="Cubase MCP"/></obj></a>' -Encoding ASCII
        if ($v -eq 16) {
            # Direct -File invocation must resolve the extracted ZIP on 5.1.
            & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File $setup -CubaseRoot "$app\Cubase $v"
            if ($LASTEXITCODE) { throw 'Windows PowerShell ZIP installation failed.' }
        } else {
            & $setup -CubaseRoot "$app\Cubase $v"
        }
        # Even with an isolated APPDATA the installer defers preferences while a host runs.
        $expectedName = if ([CubaseCompanion.HostDiscovery]::Running()) { 'Cubase MCP' } else { 'MCP for Cubase' }
        if (-not (Get-Content $names -Raw).Contains('value="' + $expectedName + '"')) {
            throw "Unexpected display name in the Cubase preferences, expected $expectedName."
        }
        $policy = Join-Path $env:LOCALAPPDATA 'cubase-mcp\access.json'
        if ($v -eq 15) {
            if ((Get-Content $policy -Raw | ConvertFrom-Json).default -ne 'assist') { throw 'New install must select assist' }
            Move-Item $policy "$root\initial.json"
        } elseif ($v -eq 16) {
            if (Test-Path $policy) { throw 'Upgrade added a policy' }
            Set-Content $policy '{"default":"paused","clients":{"test":"full"},"keys":{"test":"fixture-only-123456"},"allow":["save"]}' -Encoding ASCII
            $policyHash = (Get-FileHash -LiteralPath $policy).Hash
        } elseif ((Get-FileHash -LiteralPath $policy).Hash -ne $policyHash) { throw 'Upgrade replaced policy or client keys' }
        $m = Get-Content "$runtime\hosts.json" -Raw | ConvertFrom-Json
        if ($m.bridgeHash -ne (Get-FileHash -LiteralPath "$runtime\cubase-mcp-stdio.exe").Hash) {
            throw 'Manifest contains an invalid bridge hash.'
        }
        if ($m.hosts.Count -ne 1 -or $m.hosts[0].major -ne $v) { throw 'Wrong single-host detection.' }
        if ($v -eq 15) {
            # Stand-in file only. The installer must preserve but never execute it.
            Set-Content -LiteralPath "$runtime\ffmpeg.exe" -Value 'test encoder'
        }
    }
    & $setup -CubaseRoot $app
    if ((Get-Content -LiteralPath "$runtime\ffmpeg.exe" -Raw).Trim() -ne 'test encoder') {
        throw 'Lost standalone FFmpeg during update.'
    }
    $state = Get-Content "$runtime\hosts.json" -Raw | ConvertFrom-Json
    if ($state.hosts.Count -ne 4 -or @($state.hosts | Where-Object entry -ne 'unverified').Count -ne 0 -or
        $state.mcpServers.'cubase-mcp-15'.args[1] -ne '15' -or $state.mcpServers.'cubase-mcp-16'.args[1] -ne '16' -or $state.mcpServers.'cubase-mcp-99'.args[1] -ne '99') {
        throw 'Wrong version-independent host routing.'
    }
    if (Test-Path "$root\user\Programs\Common\VST3\CubaseMCPProbe.vst3") { throw 'Probe leaked into release.' }
    $stamp = (Get-Item "$runtime\hosts.json").LastWriteTimeUtc
    & $setup -CubaseRoot $app
    if ((Get-Item "$runtime\hosts.json").LastWriteTimeUtc -ne $stamp) { throw 'Unnecessary reinstallation.' }
    & $setup -CubaseRoot $app -Uninstall
    if ((Test-Path $runtime) -or (Test-Path $plugin)) { throw 'Uninstall failed.' }
    foreach ($existing in $folder,$otherFolder) {
        New-Item -ItemType File -Path "$plugin\Contents\$existing\CubaseMCP.vst3" -Force | Out-Null
        $failed = $false
        try { & $setup -CubaseRoot $app } catch { $failed = $_.Exception.Message -like 'Unknown or changed plug-in*' }
        if (-not $failed) { throw "Unmanaged plug-in in $existing was not protected." }
        Remove-Item -LiteralPath $plugin -Recurse
    }
    # The package of the other architecture is refused before anything is written.
    Rename-Item -LiteralPath "$root\package\CubaseMCP.vst3\Contents\$folder" -NewName $otherFolder
    $failed = $false
    try { & $setup -CubaseRoot $app } catch { $failed = $_.Exception.Message -like "*CubaseMCP-windows-$Architecture download*" }
    if (-not $failed -or (Test-Path $runtime) -or (Test-Path $plugin)) { throw 'A package for another processor was not refused.' }
    Write-Host 'Windows installer tests passed.'
} finally {
    $env:LOCALAPPDATA = $oldLocal
    $env:APPDATA = $oldRoaming
    $env:CommonProgramFiles = $oldCommon
    $env:CODEX_HOME = $oldCodex
}
