# SPDX-License-Identifier: Apache-2.0
# Desktop integrations for the per-user Windows wizard (Windows PowerShell 5.1).
# Never treat a standalone CLI or an abandoned preferences directory as an app.
function Find-StoreClaudeConfig([string]$Family, [string]$Local, [string]$Roaming) {
    $name = 'claude_desktop_config.json'
    $profiles = @("$Local\Claude-Data\$Family", "$Local\Packages\$Family\LocalCache\Roaming\Claude")
    foreach ($dir in $profiles) {
        if (Test-Path -LiteralPath "$dir\$name" -PathType Leaf) { return "$dir\$name" }
    }
    foreach ($dir in $profiles) {
        if (Test-Path -LiteralPath $dir -PathType Container) { return "$dir\$name" }
    }
    # A package without a profile of its own shares the roaming one with the classic installation.
    if (Test-Path -LiteralPath "$Roaming\Claude\$name" -PathType Leaf) { return "$Roaming\Claude\$name" }
    return ''
}

function Find-DesktopClients {
    $local = $env:LOCALAPPDATA
    $apps = @{}
    $currentProfile = $local -eq [Environment]::GetFolderPath('LocalApplicationData')
    if (Get-Command Get-AppxPackage -ErrorAction SilentlyContinue) {
        $packages = @(Get-AppxPackage -ErrorAction SilentlyContinue | Where-Object {
            $_.Name -in 'OpenAI.Codex','OpenAI.ChatGPT-Desktop','Claude','AnthropicPBC.Claude'
        })
        foreach ($package in $packages) {
            if ($package.Name -like 'OpenAI.*') {
                if (!$currentProfile -and !$env:CODEX_HOME) { continue }
                $exe = Join-Path $package.InstallLocation 'app\resources\codex.exe'
                if (Test-Path -LiteralPath $exe -PathType Leaf) { $apps.chatgpt = $exe }
                elseif (!$apps.chatgpt) { $apps.chatgpt = '' }
            } elseif ($currentProfile) {
                # Store data lives under the current Windows profile, not a redirected staging folder.
                $file = Find-StoreClaudeConfig $package.PackageFamilyName $local $env:APPDATA
                if ($file) { $apps.desktop = $file }
                elseif (!$apps.desktop) { $apps.desktop = '' }
            }
        }
    }
    if (!$apps.ContainsKey('desktop') -and
        ((Test-Path -LiteralPath "$local\AnthropicClaude\Claude.exe" -PathType Leaf) -or
         (Test-Path -LiteralPath "$local\Programs\Claude\Claude.exe" -PathType Leaf))) {
        $apps.desktop = "$env:APPDATA\Claude\claude_desktop_config.json"
    }
    $agy = "$local\agy\bin\agy.exe"
    if (!(Test-Path -LiteralPath $agy -PathType Leaf) -and $currentProfile) {
        $agy = (Get-Command agy.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1).Source
    }
    if ($agy -and (Test-Path -LiteralPath $agy -PathType Leaf)) {
        $apps.antigravity = $agy
    } elseif (Test-Path -LiteralPath "$local\Programs\antigravity\Antigravity.exe" -PathType Leaf) {
        # Antigravity Desktop reads the same file even without a separate CLI.
        $apps.antigravity = 'json'
    }
    $gemini = @("$local\Google\Gemini","$env:ProgramFiles\Google\Gemini")
    if ($currentProfile) {
        $gemini += Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*',
            'HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*' -ErrorAction SilentlyContinue |
            Where-Object { $_.DisplayName -eq 'Gemini' -and $_.InstallLocation } | ForEach-Object InstallLocation
    }
    if ($gemini | Where-Object { $_ -and (Test-Path -LiteralPath "$_\Gemini.exe" -PathType Leaf) }) {
        # Gemini CLI and Antigravity have separate configurations. Neither is
        # the Windows Gemini desktop app's local connector registry.
        $apps.gemini = ''
    }
    return $apps
}

function Get-DesktopConfig([string]$Client, $Apps) {
    if ($Client -eq 'desktop') { return $Apps.desktop }
    if ($Client -eq 'antigravity') { return "$env:USERPROFILE\.gemini\config\mcp_config.json" }
    $homeDir = if ($env:CODEX_HOME) { $env:CODEX_HOME } else { "$env:USERPROFILE\.codex" }
    return Join-Path $homeDir 'config.toml'
}

function Read-DesktopConfig([string]$Path) {
    if (Test-Path -LiteralPath $Path) {
        $file = Get-Item -LiteralPath $Path -Force
        if ($file.PSIsContainer -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw 'Linked or invalid client configuration. Skipped.'
        }
        return [IO.File]::ReadAllText($Path, [Text.UTF8Encoding]::new($false,$true))
    }
}

function Get-CodexEntryHash([string]$Text, [string]$Name = 'cubase-mcp') {
    # Only own the single, simple section emitted by "codex mcp add".
    $escaped = [regex]::Escape($Name)
    $section = [regex]::Match($Text, ('(?ms)^\[mcp_servers\.' + $escaped + '\]\s*.*?(?=^\s*\[|\z)'))
    if (!$section.Success -or $Text -match ('(?m)^\s*\[mcp_servers\.' + $escaped + '\.')) {
        throw 'Cannot verify the Codex entry. Check it manually.'
    }
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return [Convert]::ToBase64String($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($section.Value.Trim()))) }
    finally { $sha.Dispose() }
}

function Update-ChatGPT([string]$Exe, [string]$Path, [string]$Bridge, $Owner) {
    $before = Read-DesktopConfig $Path
    if ($Owner -and $null -eq $before) { return }
    # The bundled CLI requires an explicit CODEX_HOME to exist before mcp list.
    $null = [IO.Directory]::CreateDirectory((Split-Path -Parent $Path))
    $list = & $Exe mcp list --json 2>$null
    if ($LASTEXITCODE -ne 0 -or !$list) { throw 'Cannot check Codex servers.' }
    $servers = ($list -join ' ') | ConvertFrom-Json
    $name = if ($Owner) { if ($Owner.name) { $Owner.name } else { 'cubase-mcp-16' } } else { 'cubase-mcp' }
    if ($Owner) {
        if ($servers.name -notcontains $name -or !$before -or
            (Get-CodexEntryHash $before $name) -cne $Owner.hash) { return }
    } elseif (@($servers.name | Where-Object { $_ -match '^cubase-mcp(?:-[0-9]+)?$' }).Count -gt 0) { return }
    if ($before -cne (Read-DesktopConfig $Path)) { throw 'Codex configuration changed. Retry setup.' }
    if ($null -ne $before) { [IO.File]::Copy($Path, "$Path.cubase-mcp-$([guid]::NewGuid()).bak") }
    if ($Owner) { $null = & $Exe mcp remove $name 2>$null }
    else { $null = & $Exe mcp add $name -- $Bridge 2>$null }
    if ($LASTEXITCODE -ne 0) { throw 'Codex registration command failed.' }
    if (!$Owner) { return Get-CodexEntryHash (Read-DesktopConfig $Path) }
}

function Update-JsonClient([string]$Path, [string]$Bridge, $Owner, [string]$Agy) {
    $label = if ($Agy) { 'Antigravity' } else { 'Claude' }
    $before = Read-DesktopConfig $Path
    $data = [pscustomobject]@{}
    if ($null -ne $before) {
        if ($before -notmatch '^\s*\{') { throw "Invalid $label configuration." }
        try { $data = $before | ConvertFrom-Json }
        catch { throw "Invalid $label JSON. Original file kept." }
    }
    if ($data.PSObject.Properties['mcpServers']) {
        if ($data.mcpServers -isnot [pscustomobject]) { throw "Invalid $label mcpServers object." }
    } else { $data | Add-Member NoteProperty mcpServers ([pscustomobject]@{}) }
    $servers = $data.mcpServers.PSObject.Properties
    if ($Agy) {
        $name = 'cubase-mcp'
        $entry = [pscustomobject]@{disabled=$false;serverUrl='http://127.0.0.1:7720/mcp'}
    } else {
        $name = if ($Owner) { if ($Owner.name) { $Owner.name } else { 'cubase-mcp-16' } } else { 'cubase-mcp' }
        $entry = [pscustomobject]@{command=$Bridge;args=@()}
        if ($Owner -and $name -match '^cubase-mcp-([0-9]+)$') { $entry.args = @('--cubase', $Matches[1]) }
    }
    if ($Owner) {
        if (!$servers[$name] -or
            ($servers[$name].Value | ConvertTo-Json -Compress -Depth 10) -cne ($entry | ConvertTo-Json -Compress)) { return }
        $servers.Remove($name)
    } else {
        if (@($servers.Name | Where-Object { $_ -match '^cubase-mcp(?:-[0-9]+)?$' }).Count -gt 0) { return }
        $data.mcpServers | Add-Member NoteProperty $name $entry
    }
    if ($Agy -and $Agy -ne 'json') {
        $sig = Get-AuthenticodeSignature -FilePath $Agy
        if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch 'CN=Google LLC,') {
            throw 'Cannot verify the Google signature on agy.exe.'
        }
        if ($before -cne (Read-DesktopConfig $Path)) { throw 'Antigravity configuration changed. Retry setup.' }
        if ($null -ne $before) { [IO.File]::Copy($Path, "$Path.cubase-mcp-$([guid]::NewGuid()).bak") }
        if ($Owner) { $null = & $Agy mcp remove $name 2>$null }
        else { $null = & $Agy mcp add --type http $name $entry.serverUrl 2>$null }
        if ($LASTEXITCODE) { throw 'agy mcp failed.' }
        $saved = (Read-DesktopConfig $Path | ConvertFrom-Json).mcpServers.$name
        if (($Owner -and $saved) -or (!$Owner -and ($saved.disabled -or $saved.serverUrl -cne $entry.serverUrl))) {
            throw 'Cannot verify the Antigravity registration.'
        }
        return 'http'
    }
    $json = ConvertTo-Json -InputObject $data -Depth 100
    $null = [IO.Directory]::CreateDirectory((Split-Path -Parent $Path))
    $temp = "$Path.$([guid]::NewGuid()).tmp"
    try {
        [IO.File]::WriteAllText($temp, $json, [Text.UTF8Encoding]::new($false))
        if ($null -eq $before) { [IO.File]::Move($temp, $Path) }
        else {
            if ($before -cne (Read-DesktopConfig $Path)) { throw "$label configuration changed. Retry setup." }
            [IO.File]::Replace($temp, $Path, "$Path.cubase-mcp-$([guid]::NewGuid()).bak")
        }
    } finally { if ([IO.File]::Exists($temp)) { [IO.File]::Delete($temp) } }
    if ($Agy) { return 'http' }
    return 'stdio'
}

function Update-DesktopClient([ValidateSet('chatgpt','desktop','antigravity')][string]$Client, $Apps, [switch]$Remove) {
    $dir = "$env:LOCALAPPDATA\cubase-mcp"
    $bridge = "$dir\runtime\cubase-mcp-stdio.exe"
    $marker = "$dir\managed-$Client.json"
    $owner = $null
    if ($Remove) {
        if (!(Test-Path -LiteralPath $marker)) { return }
        $owner = (Read-DesktopConfig $marker) | ConvertFrom-Json
        if (!$owner -or !$owner.path -or !$owner.hash) { throw 'Invalid client registration record.' }
    }
    if (!$Apps[$Client]) {
        if ($Client -eq 'chatgpt') { throw 'ChatGPT Desktop with bundled Codex is required.' }
        if ($Client -eq 'antigravity') { throw 'Antigravity not found. Check the MCP entry manually.' }
        throw 'Claude Desktop profile not found. Start the app once and retry setup.'
    }
    $path = Get-DesktopConfig $Client $Apps
    if ($Remove -and $path -ne $owner.path) { throw 'Different client profile. Entry kept.' }
    if (!$Remove -and !(Test-Path -LiteralPath $bridge -PathType Leaf)) { throw 'Bridge missing.' }
    $hash = if ($Client -eq 'chatgpt') { Update-ChatGPT $Apps.chatgpt $path $bridge $owner }
            elseif ($Client -eq 'antigravity') { Update-JsonClient $path $bridge $owner $Apps.antigravity }
            else { Update-JsonClient $path $bridge $owner }
    if ($Remove) { [IO.File]::Delete($marker) }
    elseif ($hash) {
        @{path=$path;hash=$hash;name='cubase-mcp'} | ConvertTo-Json | Set-Content -LiteralPath $marker -Encoding UTF8
    }
}

function Get-ClientCommand([string]$Client) {
    $name = if ($Client -eq 'codex') { 'codex' } else { 'claude' }
    return (Get-Command $name -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
}

function Test-ClientConnection([string]$Cli, [string]$Server) {
    # Windows PowerShell 5.1 turns redirected stderr into a terminating error
    # under Stop when a server is missing. Scope Continue to this probe only.
    $ErrorActionPreference = 'Continue'
    $null = & $cli mcp get $Server 2>$null
    return $LASTEXITCODE -eq 0
}

function Set-ClientConnection([string]$Client, [string]$Server, [int]$Major) {
    $cli = Get-ClientCommand $Client
    if (Test-ClientConnection $cli $Server) { Write-Host "$Client already has $Server. Keeping that entry."; return }
    $arguments = @($bridge)
    if ($Major -gt 0) { $arguments += @('--cubase', [string]$Major) }
    if ($Client -eq 'codex') { & $cli mcp add $Server -- @arguments }
    else { & $cli mcp add --scope user --transport stdio $Server -- @arguments }
    if ($LASTEXITCODE -ne 0) { throw "Could not register $Server in $Client." }
}
