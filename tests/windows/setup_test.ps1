# SPDX-License-Identifier: Apache-2.0
# Production setup runs only on an ephemeral GitHub-hosted Windows runner.
# For a local test build use -TestBuild on package_windows.ps1 and here.
[CmdletBinding()]
param([string]$Output = 'dist', [ValidateSet('x64','arm64')][string]$Architecture = 'x64', [switch]$TestBuild, [switch]$CheckSignature)
$ErrorActionPreference = 'Stop'
$folder = if ($Architecture -eq 'arm64') { 'arm64x-win' } else { 'x86_64-win' }
if (-not $TestBuild -and ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted')) {
    throw 'Use an isolated -TestBuild outside GitHub-hosted runners.'
}
$key = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\JohannHartmann.CubaseMCP_is1'
$dir = (Resolve-Path -LiteralPath $Output).Path
$setup = Join-Path $dir "CubaseMCP-windows-$Architecture-Setup.exe"
$registered = Test-Path -LiteralPath $key
if ($TestBuild -and (Get-Item -LiteralPath $setup).VersionInfo.FileDescription.Trim() -ne 'MCP for Cubase isolated setup test') {
    throw 'Expected an isolated setup test build.'
}
if ($registered -and !$TestBuild) { throw 'Existing setup registration. Refusing test.' }
$root = Join-Path (Resolve-Path .).Path ('build\wizard ' + [guid]::NewGuid().ToString('N'))
$oldLocal = $env:LOCALAPPDATA
$oldRoaming = $env:APPDATA
$oldCodex = $env:CODEX_HOME
$oldProfile = $env:USERPROFILE
$oldHome = $env:HOME
$oldPath = $env:PATH
$agy = Join-Path $oldLocal 'agy\bin\agy.exe'
$oldCommon = $env:CommonProgramFiles
$hostsDir = Join-Path $root 'Steinberg'
$app = Join-Path $root 'user\cubase-mcp'
$runtime = Join-Path $app 'runtime'
$plugin = Join-Path $root 'user\Programs\Common\VST3\CubaseMCP.vst3'
$manifest = Join-Path $runtime 'hosts.json'
$companion = Join-Path $runtime 'companion\Cubase MCP.exe'
$uninstall = Join-Path $app 'setup\unins000.exe'

function Invoke-SetupTest([string]$Name, [string]$File, [string]$Options, [switch]$ExpectFailure) {
    $log = Join-Path $root "$Name.log"
    $flags = '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /LOG="' + $log + '" ' + $Options
    $process = Start-Process -FilePath $File -ArgumentList $flags -WindowStyle Hidden -PassThru
    if (-not $process.WaitForExit(90000)) { throw "$Name timed out. See $log" }
    Write-Host "$Name exit $($process.ExitCode)"
    if (($process.ExitCode -ne 0) -ne [bool]$ExpectFailure) {
        Get-Content -LiteralPath $log -Tail 22 | Out-Host
        throw "Unexpected exit in $Name. See $log"
    }
}

try {
    $env:LOCALAPPDATA = Join-Path $root 'user'
    $env:APPDATA = Join-Path $root 'roaming'
    $env:CODEX_HOME = Join-Path $root 'codex'
    $env:USERPROFILE = Join-Path $root 'profile'
    $env:HOME = $env:USERPROFILE
    $skills = "$env:USERPROFILE\.agents\skills"
    $agyConfig = "$env:USERPROFILE\.gemini\config\mcp_config.json"
    $env:CommonProgramFiles = Join-Path $root 'common'
    New-Item -ItemType Directory -Path $env:LOCALAPPDATA,$env:CommonProgramFiles | Out-Null
    $options = '/CUBASEROOT="' + $hostsDir + '"'
    Invoke-SetupTest 'unsupported' $setup $options -ExpectFailure
    if ((Test-Path $app) -or (Test-Path $plugin)) { throw 'Unexpected installation without a detected host.' }
    New-Item -ItemType File -Path "$hostsDir\Cubase 99\Cubase 99.exe" -Force | Out-Null
    New-Item -ItemType File -Path "$env:LOCALAPPDATA\Programs\Claude\Claude.exe","$env:LOCALAPPDATA\Google\Gemini\Gemini.exe" -Force | Out-Null
    New-Item -ItemType File -Path "$env:LOCALAPPDATA\Programs\antigravity\Antigravity.exe" -Force | Out-Null
    if (Test-Path -LiteralPath $agy -PathType Leaf) {
        New-Item -ItemType Directory -Path "$env:LOCALAPPDATA\agy\bin" -Force | Out-Null
        Copy-Item -LiteralPath $agy -Destination "$env:LOCALAPPDATA\agy\bin"
    }
    $claude = "$env:APPDATA\Claude\claude_desktop_config.json"
    New-Item -ItemType Directory -Path "$env:APPDATA\Claude" | Out-Null
    $prefs = '{"preferences":{"keep":true},"mcpServers":{"other":{"command":"keep","args":[]}}}'
    [IO.File]::WriteAllText($claude, $prefs)
    # Exercise the wizard's actual Windows PowerShell 5.1 process. Claude
    # writes to stderr and exits 1 on a first install with no server entry.
    $cli = Join-Path $root 'claude.cmd'
    @'
@echo off
if "%2"=="get" (
    if exist "%~dp0added.txt" exit /b 0
    echo No MCP server found with name: %3 1>&2
    exit /b 1
)
if not "%2"=="add" exit /b 2
>>"%~dp0added.txt" echo %*
'@ | Set-Content -LiteralPath $cli -Encoding ASCII
    $env:PATH = "$root;$oldPath"
    if ((Get-Command claude -CommandType Application | Select-Object -First 1).Source -ne $cli) {
        throw 'Test Claude CLI not found first on PATH.'
    }
    Invoke-SetupTest 'install' $setup "$options /LANG=de /TASKS=observe,claude"
    if (Test-Path -LiteralPath $companion) { throw 'Companion opt-out ignored.' }
    $expectedAdd = 'mcp add --scope user --transport stdio cubase-mcp-99 -- "' + $runtime + '\cubase-mcp-stdio.exe" --cubase 99'
    if ([IO.File]::ReadAllText("$root\added.txt").Trim() -cne $expectedAdd) {
        throw 'Claude Code first registration failed.'
    }
    if ([IO.File]::ReadAllText($claude) -cne $prefs) { throw 'Desktop opt-out ignored.' }
    $toml = "$env:CODEX_HOME\config.toml"
    if (Test-Path $toml) { throw 'ChatGPT opt-out ignored.' }
    if ((Test-Path $skills) -or (Test-Path $agyConfig)) { throw 'Skills or Antigravity opt-out ignored.' }
    if ($CheckSignature) {
        . "$PSScriptRoot\..\..\scripts\azure_signing.ps1"
        Assert-ReleaseSignature $uninstall
    }
    $state = Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json
    if ($state.hosts.Count -ne 1 -or $state.hosts[0].major -ne 99 -or
        $state.pluginHash -ne (Get-FileHash "$plugin\Contents\$folder\CubaseMCP.vst3").Hash -or
        $state.bridgeHash -ne (Get-FileHash "$runtime\cubase-mcp-stdio.exe").Hash -or
        -not (Test-Path -LiteralPath $uninstall)) { throw 'Incomplete setup.' }
    if (-not $TestBuild -and -not (Test-Path -LiteralPath $key)) { throw 'Missing uninstall registration.' }
    if ($TestBuild -and (Test-Path -LiteralPath $key) -ne $registered) { throw 'Test setup changed uninstall registration.' }
    $policy = Join-Path $app 'access.json'
    if ((Get-Content $policy -Raw | ConvertFrom-Json).default -ne 'observe') { throw 'Observe task failed.' }
    Set-Content -LiteralPath $policy -Value '{"default":"observe","marker":"keep"}'
    # A changed managed plug-in cannot be silently replaced or uninstalled.
    $module = Join-Path $plugin "Contents\$folder\CubaseMCP.vst3"
    $original = [IO.File]::ReadAllBytes($module)
    [IO.File]::WriteAllText($module, 'local change')
    Invoke-SetupTest 'changed' $setup $options -ExpectFailure
    if ([IO.File]::ReadAllText($module) -ne 'local change') { throw 'Overwrote a changed VST3.' }
    [IO.File]::WriteAllBytes($module, $original)
    [IO.File]::WriteAllText($claude,'{broken')
    Invoke-SetupTest 'bad-profile' $setup "$options /TASKS=desktop,claude"
    if ([IO.File]::ReadAllText("$root\added.txt").Trim() -cne $expectedAdd) {
        throw 'Setup registered an existing Claude Code server twice.'
    }
    if ([IO.File]::ReadAllText($claude) -cne '{broken' -or
        (Get-Content "$root\bad-profile.log" -Raw) -notmatch 'Invalid Claude JSON') {
        throw 'Invalid client configuration must be preserved and reported.'
    }
    [IO.File]::WriteAllText($claude,$prefs)
    New-Item -ItemType Directory -Path (Split-Path $agyConfig) -Force | Out-Null
    [IO.File]::WriteAllText($agyConfig,$prefs)
    Invoke-SetupTest 'upgrade' $setup "$options /LANG=en"
    if (!(Test-Path -LiteralPath $companion)) { throw 'Missing companion.' }
    if ($CheckSignature) { Assert-ReleaseSignature $companion }
    $report = Join-Path $root 'companion.log'
    $check = Start-Process -FilePath $companion -ArgumentList ('--test "' + $report + '"') -WindowStyle Hidden -PassThru
    if (!$check.WaitForExit(30000) -or $check.ExitCode -or !(Test-Path -LiteralPath $report)) {
        throw "Companion self-test failed. See $report"
    }
    Get-Content -LiteralPath $report
    $helper = Join-Path $runtime 'companion\windows_assistants.ps1'
    $states = & $helper -Action Status | ConvertFrom-Json
    if ($states.desktop -ne 'connected' -or $states.antigravity -ne 'connected' -or $states.gemini -ne 'unavailable') {
        throw 'Companion client detection failed.'
    }
    # A fresh profile after setup. Use the same host and PowerShell as the tray app.
    $later = Join-Path $root 'later'
    try {
        $env:APPDATA = $later
        $env:LOCALAPPDATA = Join-Path $later 'local'
        $newRuntime = "$env:LOCALAPPDATA\cubase-mcp\runtime"
        [IO.Directory]::CreateDirectory("$env:LOCALAPPDATA\Programs\Claude") | Out-Null
        [IO.Directory]::CreateDirectory($newRuntime) | Out-Null
        New-Item -ItemType File -Path "$env:LOCALAPPDATA\Programs\Claude\Claude.exe" | Out-Null
        Copy-Item -LiteralPath "$runtime\cubase-mcp-stdio.exe" -Destination $newRuntime
        $newProfile = Join-Path $later 'Claude\claude_desktop_config.json'
        [IO.Directory]::CreateDirectory((Split-Path $newProfile)) | Out-Null
        [IO.File]::WriteAllText($newProfile, $prefs)
        $opts = @('-NoProfile','-NonInteractive','-ExecutionPolicy','RemoteSigned','-File',$helper)
        [IO.File]::WriteAllText($newProfile, '{invalid')
        $broken = & powershell.exe @opts -Action Status | ConvertFrom-Json
        if ($broken.desktop -ne 'error' -or !$broken.diagnostics.desktop.message -or
            $broken.diagnostics.desktop.operation -ne 'read configuration' -or !$broken.diagnostics.desktop.code) {
            throw 'Lost assistant configuration error details.'
        }
        [IO.File]::WriteAllText($newProfile, $prefs)
        $before = & powershell.exe @opts -Action Status | ConvertFrom-Json
        if ($before.desktop -ne 'available' -or [IO.File]::ReadAllText($newProfile) -cne $prefs) {
            throw 'Companion status modified the new client.'
        }
        $after = & powershell.exe @opts -Action Connect -Client desktop | ConvertFrom-Json
        $saved = [IO.File]::ReadAllText($newProfile) | ConvertFrom-Json
        if ($after.desktop -ne 'connected' -or !$saved.preferences.keep -or
            $saved.mcpServers.'cubase-mcp'.command -ne "$newRuntime\cubase-mcp-stdio.exe") {
            throw 'Companion registration for a later assistant failed.'
        }
    } finally {
        $env:APPDATA = Join-Path $root 'roaming'
        $env:LOCALAPPDATA = Join-Path $root 'user'
    }
    $agyData = [IO.File]::ReadAllText($agyConfig) | ConvertFrom-Json
    if ($agyData.mcpServers.'cubase-mcp'.serverUrl -cne 'http://127.0.0.1:7720/mcp' -or
        $agyData.mcpServers.'cubase-mcp'.disabled -or $agyData.mcpServers.other.command -cne 'keep' -or
        !$agyData.preferences.keep) { throw 'Incorrect Antigravity configuration.' }
    $source = (Resolve-Path "$PSScriptRoot\..\..\.agents\skills").Path
    $expected = @(Get-ChildItem -LiteralPath $source -Directory -Filter 'cubase-*')
    foreach ($skill in $expected) {
        foreach ($file in (Get-ChildItem -LiteralPath $skill.FullName -Recurse -File -Include '*.md','*.py')) {
            $copy = Join-Path $skills $file.FullName.Substring($source.Length+1)
            if ((Get-FileHash -LiteralPath $copy).Hash -ne (Get-FileHash -LiteralPath $file.FullName).Hash) {
                throw "Skill mismatch at $copy."
            }
        }
    }
    Write-Host "Verified $($expected.Count) packaged skills and Antigravity registration."
    $client = [IO.File]::ReadAllText($claude) | ConvertFrom-Json
    $entry = $client.mcpServers.'cubase-mcp'
    if (!$client.preferences.keep -or $client.mcpServers.other.command -ne 'keep' -or
        $entry.command -ne "$runtime\cubase-mcp-stdio.exe" -or $entry.args.Count -ne 0) {
        throw 'Default Claude Desktop registration failed.'
    }
    if ((Get-Content "$root\upgrade.log" -Raw) -notmatch 'gemini') { throw 'Missing Gemini detection.' }
    $hasCodex = (Get-Content "$root\upgrade.log" -Raw) -match 'chatgpt'
    if ($hasCodex -and (!(Test-Path $toml) -or [IO.File]::ReadAllText($toml) -notmatch '\[mcp_servers.cubase-mcp\]')) {
        throw 'Default ChatGPT registration failed.'
    }
    $backups = @(Get-ChildItem "$claude.cubase-mcp-*.bak")
    if ($backups.Count -ne 1 -or [IO.File]::ReadAllText($backups[0].FullName) -cne $prefs) { throw 'Missing Claude backup.' }
    Invoke-SetupTest 'repeat' $setup $options
    if (@(Get-ChildItem "$agyConfig.cubase-mcp-*.bak").Count -ne 1) { throw 'Antigravity backup or idempotence failed.' }
    $edited = "$skills\cubase-listening\SKILL.md"
    [IO.File]::AppendAllText($edited,'local edit')
    if (@(Get-ChildItem "$claude.cubase-mcp-*.bak").Count -ne 1) { throw 'Repeated registration changed Claude.' }
    if ((Get-Content $policy -Raw | ConvertFrom-Json).marker -ne 'keep') { throw 'Access policy changed.' }
    Invoke-SetupTest 'uninstall' $uninstall ''
    $agyData = [IO.File]::ReadAllText($agyConfig) | ConvertFrom-Json
    if ($agyData.mcpServers.'cubase-mcp' -or !$agyData.preferences.keep -or $agyData.mcpServers.other.command -ne 'keep') {
        throw 'Antigravity cleanup failed.'
    }
    if (@(Get-ChildItem -LiteralPath $skills -Directory).Count -ne 1 -or ![IO.File]::ReadAllText($edited).EndsWith('local edit')) {
        throw 'Skill cleanup failed or lost local edits.'
    }
    if ($hasCodex -and (Test-Path $toml) -and [IO.File]::ReadAllText($toml) -match 'cubase-mcp') {
        throw 'ChatGPT cleanup failed.'
    }
    $client = [IO.File]::ReadAllText($claude) | ConvertFrom-Json
    if ($client.mcpServers.'cubase-mcp' -or !$client.preferences.keep -or $client.mcpServers.other.command -ne 'keep') {
        throw 'Claude cleanup failed.'
    }
    if ((Test-Path $runtime) -or (Test-Path $plugin) -or ((Test-Path $key) -ne $registered) -or -not (Test-Path $policy)) {
        throw 'Uninstall left managed files or removed preferences.'
    }
    Write-Host 'Windows setup tests passed.'
} finally {
    $env:LOCALAPPDATA = $oldLocal
    $env:APPDATA = $oldRoaming
    $env:CODEX_HOME = $oldCodex
    $env:USERPROFILE = $oldProfile
    $env:HOME = $oldHome
    $env:PATH = $oldPath
    $env:CommonProgramFiles = $oldCommon
}
