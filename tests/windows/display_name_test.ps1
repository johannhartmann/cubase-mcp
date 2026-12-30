# SPDX-License-Identifier: Apache-2.0
# Cubase keeps old plug-in names in its preferences. Uses fixtures in a temporary folder only.
$ErrorActionPreference = 'Stop'
$xml = if ($PSVersionTable.PSVersion.Major -le 5) { @{ReferencedAssemblies='System.Xml'} } else { @{} }
Add-Type -Path "$PSScriptRoot/../../packaging/DisplayName.cs" @xml
$root = Join-Path ([IO.Path]::GetTempPath()) ('cubase-display-name-' + [guid]::NewGuid().ToString('N'))
$utf8 = New-Object Text.UTF8Encoding $false
$closed = [Func[bool]] { $false }
$open = [Func[bool]] { $true }
$uid = '5B7E2A116C4D4F0A9E3B1C770F1A2B3C'
$umlaut = [char]0xC4
$defaults = @"
<?xml version="1.0" encoding="utf-8"?>
<Defaults description="${umlaut}nderungen">
<member name="ProjectPluginDevice"><member name="ProjectPlugin0">
<string name="ProjectPluginName" note='previous value="Cubase MCP"' value="Cubase MCP" wide="true"/>
<string name="ProjectPluginFuid" value="$uid"/>
<member name="Plugin"><member name="Plugin UID"><string name="GUID" value="$uid"/></member>
<string name="Plugin Name" value="Flow MCP Bridge" wide="true"/>
<string name="Original Plugin Name" value="Cubase MCP"/></member>
</member></member></Defaults>
"@ -replace "`r`n", "`n"
$expected = $defaults.Replace('value="Cubase MCP" wide', 'value="MCP for Cubase" wide').Replace('value="Flow MCP Bridge" wide', 'value="MCP for Cubase" wide')
$cache = @"
<VstPlugInfo>
<obj class="VstPlugInfo"><string name="uid" value="$uid"/><string name="name" value="Cubase MCP"/></obj>
<obj class="VstPlugInfo"><string name="uid" value="48B8B8A07FBF43C3AD19792461C40C5D"/><string name="name" value="Cubase MCP Insert"/></obj>
<obj class="VstPlugInfo"><string name="uid" value="other"/><string name="name" value="Cubase MCP"/></obj>
<obj class="VstPlugInfo"><string name="uid" value="$uid"/><string name="name" value="Custom"/></obj>
<obj class="VstPlugInfo"><string name="uid" value="$uid"/><string name="uid" value="other"/><string name="name" value="Cubase MCP"/></obj>
</VstPlugInfo>
"@ -replace "`r`n", "`n"
$lines = $cache -split "`n"
$lines[1] = $lines[1].Replace('"Cubase MCP"', '"MCP for Cubase"')
$lines[2] = $lines[2].Replace('"Cubase MCP Insert"', '"MCP for Cubase Insert"')
$expectedCache = $lines -join "`n"
function Assert-Text([string]$Path, [string]$Text, [string]$Name) {
    if ([Convert]::ToBase64String([IO.File]::ReadAllBytes($Path)) -cne [Convert]::ToBase64String($utf8.GetBytes($Text))) { throw "$Name differs." }
}
try {
    foreach ($newline in "`r`n", "`r", "`n") {
        foreach ($mark in '', [string][char]0xFEFF) {
            $app = Join-Path $root ([guid]::NewGuid().ToString('N'))
            $prefs = "$app/Steinberg/Cubase 16_64"
            $future = "$app/Steinberg/Cubase Pro 99_64"
            $other = "$app/Steinberg/Other 16_64"
            foreach ($dir in $prefs, $future, $other) { [IO.Directory]::CreateDirectory($dir) | Out-Null }
            $old = $mark + $defaults.Replace("`n", $newline)
            [IO.File]::WriteAllText("$prefs/Defaults.xml", $old, $utf8)
            foreach ($dir in $prefs, $future, $other) { [IO.File]::WriteAllText("$dir/VstPlugInfoV4.xml", $cache.Replace("`n", $newline), $utf8) }

            $result = [CubaseCompanion.DisplayName]::Update($app, $open)
            if (!$result.CubaseOpen -or $result.Backups.Count -or $result.Errors.Count) { throw 'A running Cubase must block the update.' }
            Assert-Text "$prefs/Defaults.xml" $old 'Preferences of a running Cubase'

            $result = [CubaseCompanion.DisplayName]::Update($app, $closed)
            if ($result.CubaseOpen -or $result.Backups.Count -ne 3 -or $result.Errors.Count) { throw "Update failed: $($result.Errors)" }
            Assert-Text "$prefs/Defaults.xml" ($mark + $expected.Replace("`n", $newline)) 'Defaults.xml'
            Assert-Text "$prefs/VstPlugInfoV4.xml" $expectedCache.Replace("`n", $newline) 'VstPlugInfoV4.xml'
            Assert-Text "$future/VstPlugInfoV4.xml" $expectedCache.Replace("`n", $newline) 'Future Cubase folder'
            Assert-Text "$other/VstPlugInfoV4.xml" $cache.Replace("`n", $newline) 'Unrelated folder'
            Assert-Text (Get-Item "$prefs/Defaults.xml.before-cubase-mcp-*").FullName $old 'Backup'
            if (@(Get-ChildItem $prefs).Count -ne 4) { throw 'Temporary files left behind.' }

            $result = [CubaseCompanion.DisplayName]::Update($app, $closed)
            if ($result.Backups.Count -or $result.Errors.Count) { throw 'A second run must change nothing.' }
        }
    }
    [IO.File]::WriteAllText("$prefs/Defaults.xml", '<broken value="Cubase MCP"', $utf8)
    $result = [CubaseCompanion.DisplayName]::Update($app, $closed)
    if ($result.Errors.Count -ne 1) { throw 'Broken preferences must be reported.' }
    Assert-Text "$prefs/Defaults.xml" '<broken value="Cubase MCP"' 'Broken preferences'
    'Display name: both labels, line endings, backups, custom names and a running Cubase passed.'
} finally {
    # Only the unique temporary fixture directory created above.
    if (([IO.Path]::GetFullPath($root)).StartsWith([IO.Path]::GetTempPath(), [StringComparison]::OrdinalIgnoreCase) -and (Test-Path $root)) {
        Remove-Item -LiteralPath $root -Recurse -Force
    }
}
