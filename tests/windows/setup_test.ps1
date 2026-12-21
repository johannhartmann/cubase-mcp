# SPDX-License-Identifier: Apache-2.0
# Production setup runs only on an ephemeral GitHub-hosted Windows runner.
# For a local test build use -TestBuild on package_windows.ps1 and here.
[CmdletBinding()]
param([string]$Output = 'dist', [switch]$TestBuild, [switch]$CheckSignature)
$ErrorActionPreference = 'Stop'
if (-not $TestBuild -and ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted')) {
    throw 'Use an isolated -TestBuild outside GitHub-hosted runners.'
}
$key = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\JohannHartmann.CubaseMCP_is1'
if (Test-Path -LiteralPath $key) { throw 'Existing setup registration. Refusing test.' }
$dir = (Resolve-Path -LiteralPath $Output).Path
$setup = Join-Path $dir 'CubaseMCP-windows-x64-Setup.exe'
$root = Join-Path (Resolve-Path .).Path ('build\wizard ' + [guid]::NewGuid().ToString('N'))
$oldLocal = $env:LOCALAPPDATA
$oldCommon = $env:CommonProgramFiles
$hostsDir = Join-Path $root 'Steinberg'
$app = Join-Path $root 'user\cubase-mcp'
$runtime = Join-Path $app 'runtime'
$plugin = Join-Path $root 'user\Programs\Common\VST3\CubaseMCP.vst3'
$manifest = Join-Path $runtime 'hosts.json'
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
    $env:CommonProgramFiles = Join-Path $root 'common'
    New-Item -ItemType Directory -Path $env:LOCALAPPDATA,$env:CommonProgramFiles | Out-Null
    New-Item -ItemType File -Path "$hostsDir\Cubase 15\Cubase15.exe" -Force | Out-Null
    $options = '/CUBASEROOT="' + $hostsDir + '"'
    Invoke-SetupTest 'unsupported' $setup $options -ExpectFailure
    if ((Test-Path $app) -or (Test-Path $plugin)) { throw 'Unexpected installation for Cubase 15 alone.' }
    New-Item -ItemType File -Path "$hostsDir\Cubase 16\Cubase 16.exe" -Force | Out-Null
    Invoke-SetupTest 'install' $setup "$options /LANG=de /TASKS=observe"
    if ($CheckSignature) {
        . "$PSScriptRoot\..\..\scripts\azure_signing.ps1"
        Assert-ReleaseSignature $uninstall
    }
    $state = Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json
    if ($state.hosts.Count -ne 1 -or $state.hosts[0].major -ne 16 -or
        $state.pluginHash -ne (Get-FileHash "$plugin\Contents\x86_64-win\CubaseMCP.vst3").Hash -or
        $state.bridgeHash -ne (Get-FileHash "$runtime\cubase-mcp-stdio.exe").Hash -or
        -not (Test-Path -LiteralPath $uninstall)) { throw 'Incomplete setup.' }
    if (-not $TestBuild -and -not (Test-Path -LiteralPath $key)) { throw 'Missing uninstall registration.' }
    if ($TestBuild -and (Test-Path -LiteralPath $key)) { throw 'Test setup wrote an uninstall entry.' }
    $policy = Join-Path $app 'access.json'
    if ((Get-Content $policy -Raw | ConvertFrom-Json).default -ne 'observe') { throw 'Observe task failed.' }
    Set-Content -LiteralPath $policy -Value '{"default":"observe","marker":"keep"}'
    # A changed managed plug-in cannot be silently replaced or uninstalled.
    $module = Join-Path $plugin 'Contents\x86_64-win\CubaseMCP.vst3'
    $original = [IO.File]::ReadAllBytes($module)
    [IO.File]::WriteAllText($module, 'local change')
    Invoke-SetupTest 'changed' $setup $options -ExpectFailure
    if ([IO.File]::ReadAllText($module) -ne 'local change') { throw 'Overwrote a changed VST3.' }
    [IO.File]::WriteAllBytes($module, $original)
    Invoke-SetupTest 'upgrade' $setup "$options /LANG=en"
    if ((Get-Content $policy -Raw | ConvertFrom-Json).marker -ne 'keep') { throw 'Access policy changed.' }
    Invoke-SetupTest 'uninstall' $uninstall ''
    if ((Test-Path $runtime) -or (Test-Path $plugin) -or (Test-Path $key) -or -not (Test-Path $policy)) {
        throw 'Uninstall left managed files or removed preferences.'
    }
    Write-Host 'Windows setup tests passed.'
} finally {
    $env:LOCALAPPDATA = $oldLocal
    $env:CommonProgramFiles = $oldCommon
}
