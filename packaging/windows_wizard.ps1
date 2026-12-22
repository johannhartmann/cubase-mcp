# SPDX-License-Identifier: Apache-2.0
# Narrow, file-based interface to the x64 wizard. Keep paths and error messages
# in Unicode even when Windows PowerShell uses a legacy console code page.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Detect','Clients','Install','Uninstall')][string]$Action,
    [Parameter(Mandatory)][string]$Report,
    [string]$CubaseRoot,
    [string]$Clients,
    [switch]$NoCompanion,
    [switch]$Observe
)
$ErrorActionPreference = 'Stop'
# Setup can inherit PowerShell 7's module path. Load the Windows PowerShell
# implementation of Get-FileHash even when launched from a pwsh terminal.
$env:PSModulePath = "$PSHOME\Modules"
Import-Module "$PSHOME\Modules\Microsoft.PowerShell.Utility\Microsoft.PowerShell.Utility.psd1"
$backend = Join-Path $PSScriptRoot 'install.ps1'
. "$PSScriptRoot\windows_clients.ps1"
. "$PSScriptRoot\windows_skills.ps1"
$params = @{ProjectOnly=$true; NoCompanion=$NoCompanion}
if ($CubaseRoot) { $params.CubaseRoot = $CubaseRoot }
try {
    if ($Action -eq 'Clients') {
        (Find-DesktopClients).Keys | Set-Content -LiteralPath $Report -Encoding UTF8
    } elseif ($Action -eq 'Detect') {
        $found = & $backend @params -Detect 6>&1
        $found | ForEach-Object { "$_" } | Set-Content -LiteralPath $Report -Encoding UTF8
    } elseif ($Action -eq 'Uninstall') {
        & $backend -Uninstall
        $warnings = foreach ($client in 'chatgpt','desktop','antigravity','skills','claude-skills') {
            try {
                if ($client -in 'skills','claude-skills') {
                    Update-CubaseSkills -ClaudeCode:($client -eq 'claude-skills') -Remove
                    continue
                }
                if (!$apps) { $apps = Find-DesktopClients }
                Update-DesktopClient $client $apps -Remove
            }
            catch { "$client - $($_.Exception.Message)" }
        }
        if ($warnings) { $warnings | Set-Content -LiteralPath $Report -Encoding UTF8 }
    } else {
        & $backend @params -Observe:$Observe
        # Client registration is optional. A missing CLI must not orphan a
        # successful install by preventing creation of the uninstaller.
        $warnings = foreach ($client in ($Clients -split ',' | Where-Object { $_ })) {
            try {
                if ($client -in 'skills','claude-skills') {
                    Update-CubaseSkills -ClaudeCode:($client -eq 'claude-skills')
                }
                elseif ($client -in 'chatgpt','desktop','antigravity') {
                    if (!$apps) { $apps = Find-DesktopClients }
                    Update-DesktopClient $client $apps
                }
                else { & $backend @params -Connect $client | Out-Null }
            }
            catch { "$client - $($_.Exception.Message)" }
        }
        if ($warnings) { $warnings | Set-Content -LiteralPath $Report -Encoding UTF8 }
    }
    exit 0
} catch {
    $_.Exception.Message | Set-Content -LiteralPath $Report -Encoding UTF8
    exit 1
}
