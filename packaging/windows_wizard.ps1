# SPDX-License-Identifier: Apache-2.0
# Narrow, file-based interface to the x64 wizard. Keep paths and error messages
# in Unicode even when Windows PowerShell uses a legacy console code page.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Detect','Install','Uninstall')][string]$Action,
    [Parameter(Mandatory)][string]$Report,
    [string]$CubaseRoot,
    [string]$Clients,
    [switch]$Observe
)
$ErrorActionPreference = 'Stop'
# Setup can inherit PowerShell 7's module path. Load the Windows PowerShell
# implementation of Get-FileHash even when launched from a pwsh terminal.
$env:PSModulePath = "$PSHOME\Modules"
Import-Module "$PSHOME\Modules\Microsoft.PowerShell.Utility\Microsoft.PowerShell.Utility.psd1"
$backend = Join-Path $PSScriptRoot 'install.ps1'
$params = @{ProjectOnly=$true}
if ($CubaseRoot) { $params.CubaseRoot = $CubaseRoot }
try {
    if ($Action -eq 'Detect') {
        $found = & $backend @params -Detect 6>&1
        $found | ForEach-Object { "$_" } | Set-Content -LiteralPath $Report -Encoding UTF8
    } elseif ($Action -eq 'Uninstall') {
        & $backend -Uninstall
    } else {
        & $backend @params -Observe:$Observe
        # Client registration is optional. A missing CLI must not orphan a
        # successful install by preventing creation of the uninstaller.
        $warnings = foreach ($client in ($Clients -split ',' | Where-Object { $_ })) {
            try { & $backend @params -Connect $client | Out-Null }
            catch { "$client - $($_.Exception.Message)" }
        }
        if ($warnings) { $warnings | Set-Content -LiteralPath $Report -Encoding UTF8 }
    }
    exit 0
} catch {
    $_.Exception.Message | Set-Content -LiteralPath $Report -Encoding UTF8
    exit 1
}
