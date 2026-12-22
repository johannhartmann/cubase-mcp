# SPDX-License-Identifier: Apache-2.0
# Copy whole skill directories, including scripts and references. Only replace
# a directory if its file list and content still match our last installation.
function Get-CubaseSkillDigest([string]$Folder) {
    $tree = Get-Item -LiteralPath $Folder -Force
    if (!$tree.PSIsContainer -or ($tree.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Cannot manage a linked or non-directory skill at $Folder."
    }
    $items = foreach ($child in (Get-ChildItem -LiteralPath $Folder -Force | Sort-Object Name)) {
        if ($child.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Linked file in $Folder." }
        $digest = if ($child.PSIsContainer) { Get-CubaseSkillDigest $child.FullName }
                  else { (Get-FileHash -LiteralPath $child.FullName -Algorithm SHA256).Hash }
        "$($child.Name):$digest"
    }
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return [Convert]::ToBase64String($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes(($items -join '|')))) }
    finally { $sha.Dispose() }
}

function Update-CubaseSkills {
    param([string]$Source = "$PSScriptRoot\skills", [switch]$ClaudeCode, [switch]$Remove)
    $scope = if ($ClaudeCode) { '.claude' } else { '.agents' }
    $root = Join-Path $env:USERPROFILE "$scope\skills"
    $base = Join-Path $env:LOCALAPPDATA 'cubase-mcp'
    $records = Join-Path $base "managed$scope"
    $backup = Join-Path $base ('backup-skills-' + [guid]::NewGuid().ToString('N'))
    $wanted = @{}
    if (!$Remove) {
        foreach ($skill in (Get-ChildItem -LiteralPath $Source -Directory -Filter 'cubase-*')) {
            if (Test-Path -LiteralPath "$($skill.FullName)\SKILL.md" -PathType Leaf) { $wanted[$skill.Name] = $skill.FullName }
        }
        if (!$wanted.Count) { throw 'No Cubase skills found in setup.' }
        $null = [IO.Directory]::CreateDirectory($records)
        $null = [IO.Directory]::CreateDirectory($root)
    }
    if (!(Test-Path -LiteralPath $records)) { return }
    $names = @($wanted.Keys) + @(Get-ChildItem -LiteralPath $records -File -Filter 'cubase-*.json' | ForEach-Object BaseName)
    $issues = foreach ($name in ($names | Sort-Object -Unique)) {
        if ($name -notmatch '^cubase-[a-z0-9-]+$') { continue }
        $dest = Join-Path $root $name
        $record = Join-Path $records "$name.json"
        try {
            $saved = if (Test-Path -LiteralPath $record) { [IO.File]::ReadAllText($record) | ConvertFrom-Json }
            $exists = Test-Path -LiteralPath $dest
            if ($exists -and (!$saved -or $saved.path -ne $dest -or (Get-CubaseSkillDigest $dest) -cne $saved.hash)) {
                if ($saved -and $saved.path -eq $dest) { [IO.File]::Delete($record) }
                if (!$Remove) { "$name already exists or was edited. Kept." }
                continue
            }
            if ($wanted[$name]) {
                $hash = Get-CubaseSkillDigest $wanted[$name]
                if ($exists -and $saved.hash -ceq $hash) { continue }
                $stage = Join-Path $base ('staging-skill-' + [guid]::NewGuid().ToString('N'))
                Copy-Item -LiteralPath $wanted[$name] -Destination $stage -Recurse -Force
                if ((Get-CubaseSkillDigest $stage) -cne $hash) { throw "Incomplete copy of $name." }
            }
            if ($exists) {
                $null = [IO.Directory]::CreateDirectory($backup)
                [IO.Directory]::Move($dest, "$backup\$name")
            }
            if ($wanted[$name]) {
                try { [IO.Directory]::Move($stage, $dest) }
                catch { if ($exists) { [IO.Directory]::Move("$backup\$name", $dest) }; throw }
                [IO.File]::WriteAllText($record, (@{path=$dest;hash=$hash} | ConvertTo-Json -Compress))
            } else { [IO.File]::Delete($record) }
        } catch { $_.Exception.Message }
    }
    if ($issues) { throw ($issues -join [Environment]::NewLine) }
}
