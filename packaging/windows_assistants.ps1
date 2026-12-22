# SPDX-License-Identifier: Apache-2.0
# Status is read-only. Connect reuses the installer's ownership and backup rules.
[CmdletBinding()]
param([ValidateSet('Status','Connect')][string]$Action='Status',
      [ValidateSet('all','desktop','chatgpt','antigravity','claude-code','codex')][string]$Client='all')
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\windows_clients.ps1"
. "$PSScriptRoot\windows_skills.ps1"
$apps = Find-DesktopClients
$bridge = "$env:LOCALAPPDATA\cubase-mcp\runtime\cubase-mcp-stdio.exe"
$connect = $Action -eq 'Connect'
if ($connect -and !(Test-Path -LiteralPath $bridge -PathType Leaf)) { throw 'Install the Cubase MCP bridge first.' }
if (Get-Command claude -CommandType Application -ErrorAction SilentlyContinue) {
    $apps['claude-code'] = if ($env:CLAUDE_CONFIG_DIR) { "$env:CLAUDE_CONFIG_DIR\.claude.json" } else { "$env:USERPROFILE\.claude.json" }
}
if (!$apps.chatgpt -and (Get-Command codex -CommandType Application -ErrorAction SilentlyContinue)) {
    $apps.codex = (Get-ClientCommand codex)
}
function Get-ConnectionState($id) {
    if (!$apps.ContainsKey($id)) { return 'absent' }
    if (!$apps[$id]) { return 'unavailable' }
    $path = if ($id -eq 'claude-code') { $apps[$id] } else { Get-DesktopConfig $id $apps }
    $content = Read-DesktopConfig $path
    if ($id -in 'chatgpt','codex') {
        if ($content -match '(?m)^\s*\[mcp_servers\.["'']?cubase-mcp(-16)?["'']?\]') { return 'connected' }
    } elseif ($content) {
        $servers = ($content | ConvertFrom-Json).mcpServers
        if ($servers.'cubase-mcp' -or $servers.'cubase-mcp-16') { return 'connected' }
    }
    return 'available'
}
$result = [ordered]@{}
$shared = $false
foreach ($id in 'chatgpt','desktop','antigravity','claude-code','codex','gemini') {
    if ($id -eq 'codex' -and $apps.chatgpt) { continue }
    try {
        $state = Get-ConnectionState $id
        if ($connect -and $Client -in 'all',$id -and $state -in 'available','connected') {
            if ($state -eq 'available') {
                if ($id -in 'claude-code','codex') { $null = Set-ClientConnection $id 'cubase-mcp-16' 16 6>$null }
                else { $null = Update-DesktopClient $id $apps }
                $state = Get-ConnectionState $id
            }
            if ($id -eq 'claude-code') { Update-CubaseSkills -ClaudeCode }
            if ($id -in 'codex','chatgpt','antigravity') { $shared = $true }
        }
        $result[$id] = $state
    } catch { $result[$id] = 'error' }
}
if ($shared) {
    try { Update-CubaseSkills } catch { $result['skills'] = 'error' }
}
$result | ConvertTo-Json -Compress
