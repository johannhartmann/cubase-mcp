# SPDX-License-Identifier: Apache-2.0
# Run in the wizard's Windows PowerShell. Use only disposable client profiles.
param([string]$Build = 'build/win')
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\..\..\packaging\windows_clients.ps1"
. "$PSScriptRoot\..\..\packaging\windows_skills.ps1"
$apps = Find-DesktopClients
$root = Join-Path (Resolve-Path $Build).Path ('desktop test ' + [guid]::NewGuid().ToString('N'))
$builtBridge = Join-Path $Build 'bin\Release\cubase-mcp-stdio.exe'
if (!(Test-Path -LiteralPath $builtBridge)) { $builtBridge = Join-Path $Build 'bin\cubase-mcp-stdio.exe' }
$oldLocal = $env:LOCALAPPDATA
$oldRoaming = $env:APPDATA
$oldCodex = $env:CODEX_HOME
$oldProfile = $env:USERPROFILE
$oldHome = $env:HOME
function Assert-Desktop($Condition, $Message) {
    if (!$Condition) { throw $Message }
    Write-Host "ok $Message"
}
try {
    $env:LOCALAPPDATA = "$root\local"
    $env:APPDATA = "$root\roaming"
    $env:CODEX_HOME = "$root\codex"
    $env:USERPROFILE = "$root\profile"
    $env:HOME = $env:USERPROFILE
    $dir = "$env:LOCALAPPDATA\cubase-mcp"
    $bridge = "$dir\runtime\cubase-mcp-stdio.exe"
    $config = "$env:CODEX_HOME\config.toml"
    $path = "$env:APPDATA\Claude\claude_desktop_config.json"
    New-Item -ItemType Directory -Path "$dir\runtime",$env:CODEX_HOME -Force | Out-Null
    Copy-Item -LiteralPath $builtBridge -Destination $bridge
    Assert-Desktop (!(Find-DesktopClients).ContainsKey('desktop')) 'no registration from a stale profile'
    $store = "$root\store"
    $name = 'claude_desktop_config.json'
    function Add-StoreProfile($Dir, [switch]$Empty) {
        New-Item -ItemType Directory -Path $Dir -Force | Out-Null
        if (!$Empty) { [IO.File]::WriteAllText("$Dir\$name", '{}') }
    }
    Assert-Desktop ((Find-StoreClaudeConfig 'Claude_x' "$store\local" "$store\roaming") -eq '') 'no Store profile, no guess'
    Add-StoreProfile "$store\roaming\Claude" -Empty
    Assert-Desktop ((Find-StoreClaudeConfig 'Claude_x' "$store\local" "$store\roaming") -eq '') 'an empty roaming folder is no Store profile'
    Add-StoreProfile "$store\roaming\Claude"
    Assert-Desktop ((Find-StoreClaudeConfig 'Claude_x' "$store\local" "$store\roaming") -eq "$store\roaming\Claude\$name") 'Store app with the shared roaming profile'
    $packaged = "$store\local\Packages\Claude_x\LocalCache\Roaming\Claude"
    Add-StoreProfile $packaged -Empty
    Assert-Desktop ((Find-StoreClaudeConfig 'Claude_x' "$store\local" "$store\roaming") -eq "$packaged\$name") 'the package profile comes before the roaming one'
    $clients = @{desktop=$path}
    $rejected = $false
    try { Update-DesktopClient desktop @{desktop=''} } catch { $rejected = $true }
    Assert-Desktop ($rejected -and !(Test-Path $path)) 'do not guess a missing Store profile'
    Update-DesktopClient desktop $clients
    $command = (Read-DesktopConfig $path | ConvertFrom-Json).mcpServers.'cubase-mcp'
    Assert-Desktop ($command.command -eq $bridge -and $command.args.Count -eq 0) 'new Claude profile'
    $custom = '{"mcpServers":{"cubase-mcp-16":{"command":"manual","args":[]}}}'
    [IO.File]::WriteAllText($path,$custom)
    Update-DesktopClient desktop $clients -Remove
    Update-DesktopClient desktop $clients
    Assert-Desktop ((Read-DesktopConfig $path) -ceq $custom -and !(Test-Path "$dir\managed-desktop.json")) 'keep edited or pre-existing Claude server'
    foreach ($bad in '{','[]','{"mcpServers":42}','{"mcpServers":[]}') {
        [IO.File]::WriteAllText($path,$bad)
        $rejected = $false
        try { Update-DesktopClient desktop $clients } catch { $rejected = $true }
        Assert-Desktop ($rejected -and (Read-DesktopConfig $path) -ceq $bad) 'keep invalid Claude JSON'
    }
    $utf = 'Gr' + [char]0xfc + [char]0xdf + 'e'
    [IO.File]::WriteAllText($path, ('{"text":"' + $utf + '","nested":[[1,2]],"flag":true}'))
    Update-DesktopClient desktop $clients
    Update-DesktopClient desktop $clients -Remove
    $data = Read-DesktopConfig $path | ConvertFrom-Json
    Assert-Desktop ($data.text -ceq $utf -and $data.nested[0][1] -eq 2 -and $data.flag) 'preserve Unicode and nested settings'

    $ag = @{antigravity='json'}
    $mc = Get-DesktopConfig antigravity $ag
    Update-DesktopClient antigravity $ag
    $entry = (Read-DesktopConfig $mc | ConvertFrom-Json).mcpServers.'cubase-mcp'
    Assert-Desktop ($entry.serverUrl -ceq 'http://127.0.0.1:7720/mcp' -and !$entry.disabled) 'Antigravity Desktop without CLI'
    Update-DesktopClient antigravity $ag -Remove
    Assert-Desktop (!(Read-DesktopConfig $mc | ConvertFrom-Json).mcpServers.'cubase-mcp') 'remove unchanged Antigravity desktop entry'
    $manual = '{"mcpServers":{"cubase-mcp-16":{"command":"manual"}}}'
    [IO.File]::WriteAllText($mc,$manual)
    Update-DesktopClient antigravity $ag
    Update-DesktopClient antigravity $ag -Remove
    Assert-Desktop ((Read-DesktopConfig $mc) -ceq $manual) 'keep alternate user registration without duplication'
    [IO.File]::WriteAllText($mc,'{}')
    Update-DesktopClient antigravity $ag
    $edited = (Read-DesktopConfig $mc).Replace('false','true')
    [IO.File]::WriteAllText($mc,$edited)
    Update-DesktopClient antigravity $ag -Remove
    Assert-Desktop ((Read-DesktopConfig $mc) -ceq $edited) 'respect manually disabled Antigravity server'
    $source = "$root\skills\cubase-sample"
    $target = "$env:USERPROFILE\.agents\skills\cubase-sample"
    New-Item -ItemType Directory -Force -Path $source | Out-Null
    [IO.File]::WriteAllText("$source\SKILL.md",'first version')
    Update-CubaseSkills -Source "$root\skills"
    [IO.File]::WriteAllText("$source\SKILL.md",'second version')
    Update-CubaseSkills -Source "$root\skills"
    Assert-Desktop ([IO.File]::ReadAllText("$target\SKILL.md") -ceq 'second version') 'update unchanged skills'
    Update-CubaseSkills -Remove
    New-Item -ItemType Directory -Force -Path $target | Out-Null
    [IO.File]::WriteAllText("$target\SKILL.md",'local')
    $warned = $false
    try { Update-CubaseSkills -Source "$root\skills" } catch { $warned = $_.Exception.Message -like '*already exists*' }
    Update-CubaseSkills -Remove
    Assert-Desktop ($warned -and [IO.File]::ReadAllText("$target\SKILL.md") -ceq 'local') 'protect independently installed skills'
    Update-CubaseSkills -Source "$root\skills" -ClaudeCode
    $claudeSkill = "$env:USERPROFILE\.claude\skills\cubase-sample\SKILL.md"
    Assert-Desktop (Test-Path -LiteralPath $claudeSkill) 'install extra Claude Code skills when selected'
    Update-CubaseSkills -Remove -ClaudeCode
    Assert-Desktop (!(Test-Path -LiteralPath $claudeSkill)) 'remove unchanged Claude Code skills'

    $cli = $apps.chatgpt
    if (!$cli) { Write-Host 'No ChatGPT Desktop CLI installed. Skipping integration test.'; return }
    $original = 'model = "test"' + [Environment]::NewLine
    [IO.File]::WriteAllText($config,$original)
    $clients = @{chatgpt=$cli}
    Update-DesktopClient chatgpt $clients
    $entry = (& $cli mcp get cubase-mcp --json | Out-String) | ConvertFrom-Json
    Assert-Desktop ($entry.enabled -and $entry.transport.type -eq 'stdio' -and
        $entry.transport.command -eq $bridge -and $entry.transport.args.Count -eq 0) 'ChatGPT reads installed stdio command'
    $check = '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26","clientInfo":{"name":"test","version":"1"},"capabilities":{}}}'
    $arguments = $entry.transport.args
    $response = $check | & $entry.transport.command @arguments | ConvertFrom-Json
    Assert-Desktop ($response.result.serverInfo.name -eq 'cubase-mcp') 'ChatGPT command starts MCP bridge'
    Update-DesktopClient chatgpt $clients
    $backups = @(Get-ChildItem "$config.cubase-mcp-*.bak")
    Assert-Desktop ($backups.Count -eq 1 -and [IO.File]::ReadAllText($backups[0].FullName) -ceq $original) 'ChatGPT backup and repeat install'
    Update-DesktopClient chatgpt $clients -Remove
    $text = Read-DesktopConfig $config
    Assert-Desktop ($text -notmatch 'cubase-mcp' -and $text.Contains($original.Trim())) 'remove managed ChatGPT server only'
    Update-DesktopClient chatgpt $clients
    [IO.File]::AppendAllText($config,"enabled = false" + [Environment]::NewLine)
    $edited = Read-DesktopConfig $config
    Update-DesktopClient chatgpt $clients -Remove
    Assert-Desktop ((Read-DesktopConfig $config) -ceq $edited) 'preserve edited ChatGPT entry'
} finally {
    $env:LOCALAPPDATA = $oldLocal
    $env:APPDATA = $oldRoaming
    $env:CODEX_HOME = $oldCodex
    $env:USERPROFILE = $oldProfile
    $env:HOME = $oldHome
}
