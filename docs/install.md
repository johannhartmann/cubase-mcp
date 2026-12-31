# Installing MCP for Cubase in detail

The [README](../README.md#install) has the short way. This page has everything else: supported versions, what
the installers put where, the per-user script, checking signatures, updating, uninstalling and building from source.

## Supported versions

On **Cubase 16**, enable **MCP for Cubase** in the right zone under Project Plug-ins. No mixer insert is
required. Windows and macOS share the MCP tools, HTTP server and stdio bridge. Each platform has its own
adapter for Cubase's internal interfaces.

| Platform | Installation |
|---|---|
| Windows 11 x64 | [Windows x64 setup or ZIP](#windows-setup) |
| Windows 11 on Arm with native Cubase | [Windows ARM64 setup or ZIP](#windows-setup) |
| macOS 15 or later on Apple silicon | [Installer package](#macos-installer-package) or [per-user script](#macos-per-user-installation-installsh) |

The installer can detect a host without confirming that it exposes the necessary interfaces.
For experimental Cubase 15 support and edition limits see [compatibility](compatibility.md#cubase-15-and-16).
See the [illustrated setup guide](https://johannhartmann.github.io/cubase-mcp/) for both platforms.

### Selection preset

The Windows installer, macOS package and macOS per-user installer place `MCP for Cubase - Select tracks.xml` in the installing
user’s `Documents/Steinberg/Cubase/User Presets/Project Logical Editor` folder. Cubase indexes presets at
startup. Restart Cubase before using [event selection or named colors](capabilities.md#project-and-mixer-workflows).
The installer preserves an existing file. Keep personal presets under different names.

For a manual installation or another user account, quit Cubase. If the preset is absent, copy
[select-tracks.xml](../packaging/pkg-scripts/select-tracks.xml) to that folder with the name above.
Track selection by ID needs command permission and works with duplicate names. For part or event selection and named colors, check the preset and ensure names are unique.

### macOS requirements

Cubase 16 on macOS 15 or later, on a Mac with Apple silicon, with Cubase running natively
(not "Open using Rosetta": the extension is arm64 only). Tested with Cubase Pro, Artist and Elements; in Artist and
Elements everything but Expression Maps works, within the edition's limits (Elements: 8 insert slots, 48 audio
tracks ...), which `cubase_status` reports ([Cubase editions](compatibility.md#cubase-editions)).

## Check from a terminal

With Cubase running, a project open and MCP for Cubase switched on, one read-only call (it changes nothing; the answer
contains `"running_in_cubase": true`):

```bash
curl -s http://127.0.0.1:7720/mcp -H 'Content-Type: application/json' -H 'Accept: application/json, text/event-stream' -d '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"cubase_status","arguments":{}}}'
```

On Windows, use `curl.exe` in PowerShell with the same arguments.

## Windows setup

1. Download **CubaseMCP-windows-x64-Setup.exe** from [Releases](https://github.com/johannhartmann/cubase-mcp/releases).
   On Windows on Arm, use **CubaseMCP-windows-arm64-Setup.exe** for the native Arm version of Cubase.
   Check its [signature and checksum](#windows-check-update-uninstall) before running it.
   Expect a valid signature from **Mayflower GmbH**.
2. Quit Cubase and run setup. It detects Cubase 16 and installs for your account without administrator
   rights. Setup preselects detected ChatGPT Desktop, Claude Desktop and Google
   Antigravity connections and installs the bundled Cubase skills. Clear any checkbox to skip it.
   Gemini for Windows is detected separately and did not pick up Antigravity's local tools in testing.
   Codex CLI and Claude Code remain optional.
   The optional [Windows setup utility](windows.md#windows-companion) opens from Start.
   It manages assistant connections, updates and troubleshooting.
   Local applications can edit projects by default. Select read-only access to restrict a fresh installation.
3. Open an empty project in Cubase 16. In the right zone, click the puzzle icon and add **MCP for Cubase**
   if it is not already active. Use the editor to review **Permissions**, pause access or inspect changes.
4. Restart your assistant and ask it to call `cubase_status`. Check for `connected: true`, `cubase.entry: "project"`
   and `project.open: true`. Then ask for `diagnostics` to check feature availability on your build.
   [Windows setup](windows.md#connect-a-windows-client) covers custom install locations and manual client configuration.

Quit Cubase before installing, updating or uninstalling: nothing is replaced while it runs.

## Windows: check, update, uninstall

The [Windows release workflow](windows.md#github-builds) uses Microsoft Artifact Signing for the installer,
uninstaller, VST3 binary and stdio bridge. Regular branch and pull request builds are unsigned.

In PowerShell, from the download directory, check the exact file you received.

```powershell
$file = '.\CubaseMCP-windows-x64-Setup.exe'
Get-FileHash $file -Algorithm SHA256
$signature = Get-AuthenticodeSignature $file
$signature.Status
$signature.SignerCertificate.Subject
$signature.TimeStamperCertificate.Subject
```

Compare the hash with the matching entry in the release's `SHA256SUMS`. For a signed build, expect
`Valid`, the publisher **Mayflower GmbH** and a timestamp certificate.

Run setup again to update. Existing access settings are preserved. For manual connections,
`%LOCALAPPDATA%\cubase-mcp\runtime\hosts.json` contains the bridge command and arguments.
Remove setup installations under **Settings → Apps → Installed apps → MCP for Cubase**.
For the PowerShell installer in `CubaseMCP-windows-x64.zip`, use `.\install.ps1 -ProjectOnly`
to install and `.\install.ps1 -Uninstall` to remove it. See [updates and uninstallation](windows.md#updates-and-uninstallation)
for the files and client entries that remain.

WAV rendering works without FFmpeg. For compressed previews and delivery checks, see
[FFmpeg on Windows](windows.md#windows-audio-previews). The plug-in checks specific locations
or the absolute path in `CUBASE_MCP_FFMPEG`. Adding FFmpeg to the shell's PATH alone is insufficient.

## macOS installer package

Quit Cubase first. Keep the setup utility selected to manage individual assistants.
After installation, open **MCP for Cubase** in Applications. Choose **Assistants** and connect one app.
Open a project in Cubase and choose the puzzle icon in the right zone, then **+ Add Extension > MCP for Cubase**.
Review **Permissions** in the [Cubase editor](companion.md#editor-controls).


`CubaseMCP-macos-arm64.pkg` from the [releases](https://github.com/johannhartmann/cubase-mcp/releases), signed
with a Developer ID and notarized: double-click it, macOS asks for an administrator. It installs for all users:

- `CubaseMCP.vst3` (the extension) to `/Library/Audio/Plug-Ins/VST3/`
- `cubase-mcp-stdio` (the optional bridge for stdio clients) and the license texts to
  `/Library/Application Support/cubase-mcp/`
- `Cubase MCP.app` (the optional setup utility, [docs/companion.md](companion.md)) to `/Applications/`.
  To leave it out, click **Customize** in the installer and deselect it; extension and bridge are always
  installed. From a terminal (deselects the companion choice):

  ```bash
  cat > /tmp/no-companion.xml <<'XML'
  <?xml version="1.0" encoding="UTF-8"?>
  <!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
  <plist version="1.0"><array><dict>
    <key>choiceIdentifier</key><string>companion</string>
    <key>choiceAttribute</key><string>selected</string>
    <key>attributeSetting</key><integer>0</integer>
  </dict></array></plist>
  XML
  sudo installer -pkg CubaseMCP-macos-arm64.pkg -target / -applyChoiceChangesXML /tmp/no-companion.xml
  ```

- **Connect all installed assistants** (off by default, opt in under **Customize**, choice `connect`): for the
  user who runs the installer, every supported assistant that is installed gets MCP for Cubase, through its own
  command where it has one: Codex and the ChatGPT app (`codex mcp add`, also next to the MCP for Cubase plugin, which
  in Codex brings only the skills), Antigravity and Gemini for Mac
  (`agy mcp add`), Gemini CLI and Claude Code (their `mcp add`), and Claude Desktop (the bridge, merged into
  `claude_desktop_config.json`; restart Claude Desktop once). It links the [Agent Skills](skills.md) into
  `~/.agents/skills` and `~/.claude/skills`, where no MCP for Cubase plugin brings them already. An assistant that
  already has a `cubase-mcp` server or the plugin is left as it is. What it did is in the installer log
  (Window > Installer Log) and recorded in `~/Library/Application Support/cubase-mcp/installer-connections`; the
  uninstaller takes exactly that back. To run it again later, for example after installing another assistant:
  **Connect** next to the desired app under Settings > Assistants in the setup utility (it also offers a newly found assistant itself).

Installed over a per-user installation, it moves that user's extension (and, if you install it, the companion) to the Trash (Cubase would
otherwise load the extension twice) and turns `~/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio` into
a link to the installed bridge, so clients configured with either path keep working; settings stay.

**Update:** install the newer `.pkg`. **Go back:** install the earlier release's `.pkg`. **Uninstall** (needs an
administrator; quit Cubase first). It removes the connections the installer added for you, then the extension, the
bridge, the setup utility and the package receipts; your settings stay:

```bash
sudo "/Library/Application Support/cubase-mcp/uninstall"
```

## macOS per-user installation (`install.sh`)

```bash
curl -fsSL https://github.com/johannhartmann/cubase-mcp/releases/latest/download/install.sh | bash
```

(`… | bash -s -- --version TAG` for a prerelease, which `releases/latest` skips.) It checks the archive against
`SHA256SUMS` and installs the same parts for your user only: the extension to `~/Library/Audio/Plug-Ins/VST3/`,
the bridge to `~/Library/Application Support/cubase-mcp/bin/`, the companion to `~/Applications/`, the license
texts to `~/Library/Application Support/cubase-mcp/licenses/`. It refuses when the `.pkg` already installed
MCP for Cubase for all users. The `FlowMCPBridge.vst3` of versions before 0.6.0 goes to the Trash. Options:

| Option | What it does |
|---|---|
| `--version vX.Y.Z` | Install that release instead of the latest |
| `--from FILE.zip` | Install a downloaded or built `CubaseMCP-macos-arm64.zip` |
| `--rollback` | Go back to the version it replaced (extension, bridge, and the companion with its MCP bundle); again: forward. If a step fails, the steps before it are undone and the message says what is installed |
| `--connect claude-code,codex,antigravity,gemini-cli` | Also add the server to these clients (one or more), through their own commands; an existing `cubase-mcp` entry is left alone. With the `.pkg` installed it only connects. With `--uninstall` it removes those entries |
| `--skills` | Also link the [Agent Skills](skills.md) into `~/.agents/skills` and, if you use Claude Code, `~/.claude/skills`. A skill of the same name that is not from here is left alone. With the `.pkg` installed it only links. Not needed with the plugin |
| `--uninstall` | Move what it installed to the Trash (`… \| bash -s -- --uninstall`) and remove the links to the skills; `access.json` and comparisons stay |

**Update:** run it again. The setup utility says when Cubase still runs an older version, and Settings > Updates checks for a new one.

The server listens on `http://127.0.0.1:7720/mcp`; set `CUBASE_MCP_PORT` for the Cubase process to use another
port. If you unpack `CubaseMCP-macos-arm64.zip` by hand from a browser download and the release is not notarized,
macOS quarantines the plug-in and Cubase will not load it; install it with `install.sh --from` instead.

## Update and uninstall

Quit Cubase before updating. For a cached plug-in label, use **Troubleshooting → Check display name**
in the setup utility. This checks Cubase’s preferences and backs up each file it changes next to the original.
Keep those backups private. Restoring one also restores other preferences from the same time.

- **Windows:** run the newer setup; uninstall under **Settings → Apps → Installed apps → MCP for Cubase** ([details](#windows-check-update-uninstall)).
- **macOS:** install the newer `.pkg`; uninstall with `sudo "/Library/Application Support/cubase-mcp/uninstall"` ([details](#macos-installer-package)).

## Build from source

### Windows x64 build

From an x64 Developer PowerShell for Visual Studio 2022 with MSVC, the Windows SDK and CMake 3.25+,
run the following in the repository root.

```powershell
git submodule update --init --recursive
cmake -S . -B build/vs -G "Visual Studio 17 2022" -A x64
cmake --build build/vs --config Release --parallel 4
ctest --test-dir build/vs -C Release --output-on-failure
```

See [Windows development](windows.md#build-and-test) for Ninja, packaging, optional FFmpeg
and the diagnostic plug-in. [Live tests](windows.md#live-checks-with-cubase-16) use a new,
empty project at 120 BPM. Recording a take and writing project files require separate opt-in runs.

### macOS build

Needs CMake 3.25 or newer, Ninja and the Xcode Command Line Tools.

```bash
git clone --recurse-submodules https://github.com/johannhartmann/cubase-mcp.git && cd cubase-mcp
cmake -S . -B build -G Ninja && cmake --build build
```

This builds `build/VST3/Release/CubaseMCP.vst3`, `build/bin/Release/cubase-mcp-stdio`,
`build/bin/Release/cubase-mcp-testhost` and the tests that need no Cubase; `scripts/build_companion.sh build`
builds the setup utility. To install the build with the bridge and the companion, as a release would (Cubase
closed):

```bash
scripts/package_release.sh build && bash dist/install.sh --from dist/CubaseMCP-macos-arm64.zip
```

Local macOS builds can select an installed LAME executable for MP3 previews with
`-DCUBASE_MCP_LAME_EXECUTABLE=/opt/homebrew/bin/lame` at CMake configure time. Use a trusted absolute
path on the Mac that runs Cubase. LAME is not bundled. Without this option the system encoder is used,
which may only support MP3 decoding. The server verifies previews by decoding them with afconvert.

For a quick extension-only test while developing, `cp -R build/VST3/Release/CubaseMCP.vst3 ~/Library/Audio/Plug-Ins/VST3/`
is enough (stdio clients then need the bridge from `build/bin/Release/cubase-mcp-stdio`).

Releases are built by GitHub Actions from a version tag; see [docs/release.md](release.md).
