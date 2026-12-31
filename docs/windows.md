# MCP for Cubase on Windows x64 and Arm

Cubase 16 on Windows runs the shared MCP server, tool registry, project API, event
watcher and audio analysis in the project plug-in. The Windows adapter supplies the UI
thread, window selection, WinSock transport, class metadata and runtime ABI discovery.
The runtime resolver identifies native code, virtual methods and layout operands in the
loaded executable. Versions, timestamps and image sizes do not select an ABI profile.
The MCP tools and project API remain shared with macOS; machine-code decoders are platform-specific.

Read the project editor’s range through
`get_selection`, independently of the transport locators. The adapters and the
shared selection logic have offline tests, and the range was checked in a running Cubase on
x64 and Arm64EC. Missing native evidence leaves `selection_range` in `unsupported`, rather than returning guessed bounds. See the range-selection implementation
notes for [x64](research/range-selection.md#windows-x64-evidence-offline) and
[Arm64EC](research/range-selection.md#windows-arm64ec-evidence).

## Connect a Windows client

1. [Check the downloaded installer](install.md#windows-check-update-uninstall).
   Quit Cubase and run **CubaseMCP-windows-x64-Setup.exe** or **CubaseMCP-windows-arm64-Setup.exe** for native Cubase on Arm.
   Setup installs for your account without administrator privileges. If detection
   misses a custom installation, choose the directory containing the Cubase executable.
   Review the [desktop connections](#desktop-connections) selected by setup.
   Separate **Codex CLI** and **Claude Code** tasks require their commands on PATH.
   Detection accepts numbered and unnumbered Cubase executables without a major-version allowlist.
   It records host capability as unverified until the live interface probe answers.
   To use the ZIP instead, extract it and run `.\install.ps1` in native PowerShell.
   Use `.\install.ps1 -Detect` for discovery only; `-ProjectOnly` remains a compatibility argument. A developer can instead
   copy the entire `build/win/VST3/Release/CubaseMCP.vst3` bundle to
   `%LOCALAPPDATA%\Programs\Common\VST3`.
2. Open a scratch project in Cubase 16. Click the puzzle icon in the right zone and choose
   **Erweiterung hinzufügen → MCP for Cubase** in the German UI. No mixer insert or probe is required.
   The installer does not change this Cubase preference.
3. Restart the selected apps. For a manual connection use `http://127.0.0.1:7720/mcp` or launch the installed
   `%LOCALAPPDATA%\cubase-mcp\runtime\cubase-mcp-stdio.exe` without version arguments. Use `["--cubase", "MAJOR"]` only to select a particular host;
   a different host answering the endpoint refuses that request. For a development build use `build/win/bin/cubase-mcp-stdio.exe`
   or `build/vs/bin/Release/cubase-mcp-stdio.exe`. The bridge forwards requests to the same
   local HTTP server. A client may start before Cubase. See the [client guide](clients.md#other-clients)
   for the generated `hosts.json` entry. Avoid registering both the bridge and HTTP endpoint in the same client.
4. Call `cubase_status` and `diagnostics` to check the project, host version and feature groups.
   `partial` means one or more internal dependencies are unavailable. The report lists them
   in `missing`. The tool catalog contains the shared schemas even when some operations are unavailable.

**Local access.** Activating the project extension starts a loopback listener. A new installation selects assist unless you choose read-only. Updates preserve the existing policy, including full access if no file exists. Local applications can call it. To limit access before starting Cubase, set
`CUBASE_MCP_ACCESS=observe` or put `{"default":"observe"}` in
`%LOCALAPPDATA%\cubase-mcp\access.json`. Render files go to
`%LOCALAPPDATA%\cubase-mcp\cache\renders`. The installer check and `--status --cubase 16`
use a separate read-only window message that only returns interface flags and project counts.
An insert entry point offers the experimental status route; its major version does not decide the route. To see the most recent plug-in activity,
run `Get-Content "$env:TEMP\CubaseMCP.log" -Tail 30` in PowerShell. The diagnostic probe writes a separate log.

### Windows companion

The on-demand companion has three pages: **Assistants**, **Updates**, and **Troubleshooting**. It lives at `%LOCALAPPDATA%\cubase-mcp\runtime\companion\Cubase MCP.exe` and can be opened from the Start menu or editor. Closing its last window quits it; there is no tray menu, background project polling or automatic post-install launch.

Permissions, change review, reference approvals, blind comparisons and language selection live in the embedded MCP for Cubase editor. Both platforms share the workflow implementation. See [the editor and utility guide](companion.md).

### Desktop connections

The EXE preselects detected desktop clients. Clear a checkbox to skip that client.
Setup registers `cubase-mcp-16` through the local stdio bridge for ChatGPT and Claude,
or `cubase-mcp` over loopback HTTP for Antigravity. It skips existing
`cubase-mcp` or `cubase-mcp-16` server names.

| Windows client | What setup does |
|---|---|
| ChatGPT Desktop | Uses the app's bundled Codex executable and the [shared MCP configuration](https://developers.openai.com/codex/mcp/). One registration covers ChatGPT and Codex. |
| Claude Desktop | Adds the command to `mcpServers` in `claude_desktop_config.json`. Checks the Store profile under `%LOCALAPPDATA%\Claude-Data`, the older package LocalCache and the classic desktop installation under `%APPDATA%\Claude`. |
| Google Antigravity Desktop / CLI | Uses the Google-signed `agy.exe` in `%LOCALAPPDATA%\agy\bin` or on PATH. When only the desktop app is installed, setup writes the same [shared configuration](https://antigravity.google/docs/mcp/) under `%USERPROFILE%\.gemini\config\mcp_config.json`. |
| Gemini Desktop | Setup reports detection separately. Verify `cubase_status` in that client before relying on an Antigravity connection. Gemini CLI settings are independent. |

The **Cubase skills** task is selected by default. It installs the bundled skills, scripts
and references in `%USERPROFILE%\.agents\skills`, shared by Antigravity and Codex. Selecting
Claude Code as well adds a copy in `%USERPROFILE%\.claude\skills`. Claude Desktop account
skills are managed separately in Claude. Setup skips existing unmanaged and edited skill
folders. It updates or removes only installations matching the saved file hashes.

To check the connection, open **Plugins → Installed** in Antigravity Desktop and expand
**MCP Servers** and **Skills & Rules**. In the CLI, run `agy mcp list` and ask for
`cubase_status` in a new local conversation. Avoid installing another plugin that
registers the same server.

If a Store profile is missing, launch the app once, close it and rerun setup.
Before editing existing desktop settings, setup saves a sibling `.cubase-mcp-*.bak` file.
Keep backups private. They may contain credentials from other servers.

### Updates and uninstallation

Run a new setup with Cubase closed to update. The installer backs up replaced
files in `%LOCALAPPDATA%\cubase-mcp\backup-*`. It preserves existing access settings,
including on upgrades. The read-only task creates a policy only if none exists.
Remove the wizard installation under **Settings → Apps → Installed apps → MCP for Cubase**.
The wizard removes its own unchanged desktop entries when the original client and profile
are available. It keeps existing or edited entries, CLI-only registrations, settings, backups
and projects. For a ZIP installation run `.\install.ps1 -Uninstall`. The ZIP does not
automatically configure desktop apps. The installer refuses to replace an unknown plug-in.

An unattended installation with a non-standard Cubase directory can use
`/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CUBASEROOT="D:\Audio\Cubase 16" /TASKS="observe,chatgpt,desktop,antigravity,skills"`.
Omit `/TASKS` to accept detected defaults or use `/TASKS=""` to skip all optional tasks.
The separate CLI task names are `codex` and `claude`.
The wizard writes a setup log to the Windows temporary directory. If registration
fails, the plug-in remains installed and the log lists the client error.

### GitHub builds

The shared [Windows build action](../.github/actions/windows-installer/action.yml) runs for
pull requests and pushes to main. **Actions → Windows installer → Run workflow**
also builds the `windows-x64` and `windows-arm64` artifacts without publishing. Each contains the EXE,
ZIP and `SHA256SUMS-windows-<architecture>`. The Arm job runs on Windows on Arm and uses the same steps
to package, sign and test. On a `vX.Y.Z` release tag the release job checks
the Windows digests and publishes all four files with macOS and combined `SHA256SUMS`.
Live Cubase tests require a licensed host and run separately.

Version tags built with the current workflow use Microsoft Artifact Signing. The protected `windows-release`
environment permits release tags (`v*`) only. Its variables are
`AZURE_TENANT_ID`, `AZURE_SUBSCRIPTION_ID`, `AZURE_CLIENT_ID`,
`AZURE_SIGNING_ENDPOINT`, `AZURE_SIGNING_ACCOUNT`, `AZURE_SIGNING_CERT_PROFILE`
and `AZURE_SIGNING_PUBLISHER`. The client ID belongs to this repository's
managed identity. Grant it **Artifact Signing Certificate Profile Signer** on
the certificate profile only. Match the GitHub OIDC subject prefix returned by
`GET /repos/{owner}/{repo}/actions/oidc/customization/sub` and append
`:environment:windows-release`. Use the GitHub Actions issuer and audience
`api://AzureADTokenExchange`. No client secret or PFX is needed in Actions.

The job signs and verifies the bridge, VST3 binary, companion, uninstaller and setup,
including the timestamp and publisher. A failure blocks the release. Pull
requests, normal CI and manual branch builds stay unsigned on Windows.
For a signed rehearsal, temporarily allow one exact tag named
`signing-test-<commit>` in the environment, push that tag at the reviewed
commit and remove the exception after the run. This builds the Windows
artifact without invoking the publication workflow. Keep the macOS
certificate and notarization configuration separate.

## Build and test

Use the x64 Developer PowerShell for Visual Studio 2022 with MSVC, the Windows SDK and CMake 3.25+
installed. Run these commands from the repository root.

```powershell
git submodule update --init --recursive
cmake -S . -B build/win -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/win --parallel 4
ctest --test-dir build/win --output-on-failure
```

For the Visual Studio generator, use a separate build directory.

```powershell
cmake -S . -B build/vs -G "Visual Studio 17 2022" -A x64
cmake --build build/vs --config Release --parallel 4
ctest --test-dir build/vs -C Release --output-on-failure
```

### Windows on Arm

Cubase on Windows on Arm is an Arm64EC process. `scripts/build_windows_arm.ps1` builds the plug-in as
[Arm64X](https://learn.microsoft.com/windows/arm/arm64x-build), one DLL with Arm64 and Arm64EC code in
`Contents/arm64x-win`, and the stdio bridge as Arm64. It needs Visual Studio with the MSVC ARM64 and
ARM64EC build tools (17.11 or later) and uses the newest installed Visual Studio.

```powershell
./scripts/build_windows_arm.ps1
```

The ARM64 build comes first and records its linker inputs, the ARM64EC build links them into the same DLL.
The script checks the machine types and runs the tests of both builds. Pass `-SkipTests` on an x64 machine,
which can build but not run them. The result is in `dist-arm`. CI runs the same script on Windows on Arm.

Package them like the x64 build, as `CubaseMCP-windows-arm64-Setup.exe` and `CubaseMCP-windows-arm64.zip`:

```powershell
./scripts/package_windows.ps1 -Architecture arm64 -Build build/arm -Compiler ./build/inno7/ISCC.exe
```

Each package installs on its own architecture only. The [release workflow](#github-builds) builds and signs both.

The runtime resolver in `source/windows_resolver.cpp` validates code, virtual methods and fields
for each architecture. A missing dependency affects only the operations that require it.
[Live checks](#live-checks-with-cubase-16) need a native host on the target architecture.
Installer CI cannot verify an active Cubase session.

### Packaging and setup checks

To package the same files locally, use PowerShell 7 from the repository root.
The companion uses the Visual Studio MSBuild C# compiler and the .NET Framework
4.8 targeting pack. To build just the app, run
`./scripts/build_companion.ps1 -Output build/companion-win -Version $version` with the project
version from `CMakeLists.txt`. Use `--test <report-file>` for isolated checks of the utility.
Choose a language in the Cubase editor and reopen the utility to apply it.
With Cubase running and the bridge installed,
`--live-check <report-file>` checks both transports against the same project.
The portable Inno Setup compiler download is pinned and checked by SHA-256.

```powershell
./scripts/install_inno.ps1
./scripts/package_windows.ps1 -Build build/vs -Compiler ./build/inno7/ISCC.exe
./tests/windows/installer_test.ps1
./scripts/package_windows.ps1 -Build build/vs -Compiler ./build/inno7/ISCC.exe -TestBuild -Output build/wizard-test
./tests/windows/setup_test.ps1 -TestBuild -Output build/wizard-test
```

The test build omits Windows uninstall registration. The hosted runner tests
the release EXE including registration. Both tests use simulated hosts and
isolated installation paths. Distribute only the files in `dist`.

The `plugin-status` test loads the regular VST3 and checks the status endpoint through both entry
points. The `stdio-15`, `stdio-16`, `stdio-17` and `stdio-99` tests check protocol handling with known and synthetic version selectors.
They use the isolated `--status` mode without an installed DAW and do not certify compatibility with a specific Cubase build.
The `probe-factory` test loads the diagnostic module, creates both classes and checks both project
plug-in interfaces. A simulated host exercises missing host classes, failed creation, zero open
projects, no active project and a valid active project with and without the JSON service. The test checks reference counts in each
case. Its log lines contain `cubase-mcp-probe-test.exe` and can include simulated successes.
The SDK validator checks the standard insert separately.

```powershell
& .\build\vs\bin\Release\validator.exe (Resolve-Path .\build\vs\VST3\Release\CubaseMCPProbe.vst3).Path
```

For just the portable tests, configure with `-DCUBASE_MCP_BUILD_PROBE=OFF` or build
[`tests/portable`](../tests/portable) directly. Neither requires Cubase or the SDK submodules.

## Windows audio previews

FFmpeg is optional and is not included in the ZIP. For AAC, MP3 and Opus verification
use a Windows build with the AAC, libmp3lame and libopus encoders. Place it in
`%LOCALAPPDATA%\cubase-mcp\tools\ffmpeg.exe` or set `CUBASE_MCP_FFMPEG` to the absolute
executable path before starting Cubase. An explicit setting takes precedence, including
when the path is invalid. With no override, the plug-in looks in the following locations
in order.

1. `%LOCALAPPDATA%\cubase-mcp\tools\ffmpeg.exe`
2. `%LOCALAPPDATA%\cubase-mcp\runtime\ffmpeg.exe` (legacy, preserved on update)
3. `%LOCALAPPDATA%\Microsoft\WinGet\Links\ffmpeg.exe`
4. `%ProgramFiles%\ffmpeg\bin\ffmpeg.exe`

The plug-in does not search the project directory or the shell's PATH. Without an encoder,
audio previews can fall back to WAV and delivery checks report unavailable codecs.
Use absolute paths for delivery inputs and destinations. Both `C:\Audio\Mix.wav` and
`C:/Audio/Mix.wav` are accepted. Omit `preview_folder` for the internal cache. Explicit
destinations must be outside the settings tree.

## Live checks with Cubase 16

For the project and mixer workflow checks, start a new empty project after installing the plug-in.
Run `python tests/live_workflows.py` with command and discard permissions in this disposable project.
The script adds temporary tracks, uses DJ-Eq and verifies cleanup. Close the scratch project without saving.

From the repository root, with the project plug-in active and the default port available,
run the following checks using Python 3. The first command only reads the project.
The protocol suite also sends invalid requests to exercise error handling.

```powershell
python tests/windows/live_project.py
python tests/protocol_test.py http://127.0.0.1:7720/mcp
python tests/stdio_test.py "$env:LOCALAPPDATA\cubase-mcp\runtime\cubase-mcp-stdio.exe" 7720
python tests/windows/live_delivery.py
```

The Windows workflow also runs `python tests/windows/adapter_test.py` without
Cubase. It compares the shared method declarations and the generated macOS ABI
catalog with the runtime evidence catalogs for Windows x64 and Arm64EC, and these with each other.
Three macOS lookup anchors locate
track version and preset helpers. Windows maps their targets directly. This
check catches an absent mapping even when a test never selects the relevant
track type. It cannot verify native calling conventions or object layouts.
Missing declarations are named per architecture in the test's `KNOWN_GAPS`. Declaration coverage
does not prove a live object's method or layout was found.

Generate the evidence from a local reference executable. Its architecture selects the catalog. x64 needs
Capstone, a generator-only dependency; Arm64EC needs only Python:

```powershell
python tools/abi/windows/gen_windows_abi.py 'C:/Program Files/Steinberg/Cubase 16/Cubase 16.exe'
```

This writes `source/windows_x64_fingerprints.inc` or `source/windows_arm64ec_fingerprints.inc`. Reference RVAs in
`tools/abi/windows/windows_abi_reference.json` are offline input; no reference address is used
by the plug-in. Functions use unique code/RTTI evidence, fields use decoded instruction
operands, and virtual methods use code with unique neighbours when needed. Partial
generation (`--only code`, `methods` or `fields`; x64 only) requires a cache from the same inputs.
Regenerate all stages when the reference executable or manifest changes. Unknown
versions are allowed; unrecognized or ambiguous code is reported per dependency.

Concrete-method lookup currently searches up to 24 slots on either side of the reference
position, stopping at the actual vtable boundary. The reference slot is a search hint,
never a fallback target. Larger shifts or compiler changes can require new evidence;
the synthetic update tests are not a guarantee for every future executable.

The Windows build also makes `cubase-mcp-windows-image-test`. It needs an installed Cubase, so CI does not run it:

```powershell
./build/arm/arm64ec/bin/Release/cubase-mcp-windows-image-test.exe 'C:/Program Files/Steinberg/Cubase 16/Cubase 16.exe' tools/abi/windows/windows_abi_reference.json
```

It maps the program privately, runs none of its code, never writes to the file, and compares the result with the
reference. On Arm64EC it then changes the mapping the way an update can: it moves every function that is a target or
a witness, with all references to them, changes one layout operand or one instruction of the evidence at a time, and
duplicates evidence. The resolver must locate the new target or refuse the affected operation.

The delivery test uses temporary Unicode paths and requires FFmpeg. For the full shared
regression suite, open a **new, empty, unsaved** project at 120 bpm, close all other
projects and leave the test project active. Use full access for the duration of the test.
The suite creates and deletes tracks, renders audio and exercises undo. Confirm any
discard prompts only for the test plug-ins. Factory instrument tests require the
corresponding instruments and MediaBay content, including Retrologue, Groove Agent SE and HALion Sonic.
The `sing_melody` group and the listening check of `lyrics` require Yamaha Omnivocal, which
does not exist for Windows on Arm. On x64, install it through Steinberg Download Assistant,
restart Cubase so it scans the plug-in, and open Omnivocal once to accept its terms yourself. Omnivocal supports English and Japanese. The MCP loads it on an
instrument track, writes the syllables on its notes, and waits for synthesis
before rendering. An existing instrument is replaced only with `discard: true`.

Run the focused checks in a new empty project with
`python -u tests/live_test.py --only=sing_melody,lyrics,articulations`.
On both platforms, the server only lists `sing_melody` when it finds an installed
Omnivocal binary in the system or user VST3 directories, or Cubase's components.
Empty bundles and binaries for another platform do not qualify. This checks installation,
not activation, Cubase's blocklist or acceptance of the terms. After installing Omnivocal,
restart Cubase and reconnect the MCP client so it refreshes its tool list.
The default run excludes `record_take` and `save_project`. Run those separately as described below.

```powershell
$env:PYTHONUTF8='1'
python -u tests/live_test.py http://127.0.0.1:7720/mcp
```

### Recording

`get_recording_setup` reads track arming, monitoring, inputs and click settings.
`set_recording_setup` can change them without starting a recording. The same
project code handles both platforms. On Windows the metronome factory creates
a controller for the call, and a checked proxy getter resolves MIDI input menus.

Run these checks in an empty scratch project. The first changes monitoring and
input routing temporarily. The second explicitly records two short takes from
the first available input and checks their lengths and track assignments. Undo
removes the events but the WAV files can remain in the scratch project's Audio folder.

```powershell
python -u tests/live_test.py '--only=recording_setup'
python -u tests/live_test.py '--only=record_take'
```

### MIDI files and project saves

Use an absolute drive path such as `C:\Sessions\Demo\Lead.mid` for `import_midi`.
`export_midi` and `save_project` also accept a file name in the current project folder.
Forward slashes and backslashes work. UNC and device paths are unsupported.
MIDI export creates a new file exclusively. A first project save needs a name.
Subsequent saves without a name update the active project. Use `copy: true` to
write a sibling copy while retaining the active file and its unsaved changes.
Check the proposed path with `dry_run: true` before writing.

To repeat the focused tests, create a new empty project in a **fresh subfolder**
of `cubase-mcp-scratch`. Run the save test last. It writes and removes three CPR
files and leaves Cubase pointing at the removed test file. Close the test project
without saving it again.

```powershell
$env:PYTHONUTF8='1'
python -u tests/live_test.py '--only=midi,midi_file,export_midi,duplicate_track,arrangement'
python -u tests/live_test.py '--only=save_project'
```

### Optional instrument tests

The test target is excluded from the release package. To exercise instrument tracks
without downloading sound libraries, enable `CUBASE_MCP_TEST_INSTRUMENT` in your
build directory and build target `MCPTestKeys`. With Cubase closed, copy the resulting
`MCPTestKeys.vst3` bundle to the per-user VST3 folder for this test only. Start a
new disposable project and run the following command.

```powershell
python -u tests/live_test.py --test-instrument '--only=recovery,change_sets,articulations,revoice,presets,sound audition,preview_interrupted,instrument params'
```

The flag selects MCP Test Keys and MCP Test Spare for the instrument checks, generates
local VST3 presets in a temporary subdirectory of `Documents/VST3 Presets`
(removed on exit unless `CUBASE_MCP_KEEP_TMP=1`), and leaves the regular factory tests
unchanged when omitted. The test synth plays sine waves through a low-pass filter
from MIDI note 36 upwards. Lower notes exercise the silent-phrase check.
Remove the test bundle with Cubase closed after the run. These checks cover MIDI,
parameter edits, previews and preset application. They cannot certify sample loading,
MediaBay factory content or the behavior of a specific third-party instrument.

For the write test, close other projects and save a new, empty 120 bpm project as
`MCP-Windows.cpr` in a dedicated test folder. Leave it active and avoid editing during the run.
The script creates tracks, notes, a marker, controller data, renders and a short test tone.
It changes and restores the tempo and fader, tests undo and leaves the project unsaved.
Keep the source WAV if you save this project.

```powershell
python tests/windows/live_project.py --exercise --report build/live-project.json
```

## Check a host with the optional diagnostic module

1. Quit Cubase. Copy the entire `build/win/VST3/Release/CubaseMCPProbe.vst3` bundle to
   [the per-user VST3 directory](https://steinbergmedia.github.io/vst3_dev_portal/pages/Technical%2BDocumentation/Locations%2BFormat/Plugin%2BLocations.html)
   (`%LOCALAPPDATA%\Programs\Common\VST3`). The build does not install anything automatically.
2. Launch Cubase and create an empty scratch project. Check the right zone and its tab settings for
   **MCP Project Probe**. Enable it if offered. This class uses the same category and interface
   declarations as the macOS extension, with its own class ID.
3. As a control, add **MCP Insert Probe** from **Tools** to a stereo insert in the scratch project.
   The effect passes audio through. Both classes use private, version-dependent interfaces for
   read-only checks. Use an empty project because incompatible host versions can crash.
   Save it, reopen it and open the insert editor to repeat the query after project activation.
4. Read the current session's entries in `Get-Content "$env:TEMP\CubaseMCPProbe.log"`.
   The log appends UTC timestamps, process names, process IDs, class roles and result codes.
5. After the test, close the scratch project, quit Cubase and remove only the copied probe bundle.

## Interpret the log

- A scanner entry or a class in the VST3 cache confirms discovery only.
- Filter by process ID to exclude simulated results and earlier sessions. For Cubase 15, run
  `Get-Content "$env:TEMP\CubaseMCPProbe.log" | Select-String -SimpleMatch "Cubase15.exe pid=$((Get-Process Cubase15).Id) "`.
- Look for the Cubase executable and distinguish `project` from `insert`. A successful
  `IHostApplication` query checks that the context exposes a standard VST3 interface.
- `project IProjectPluginHost 0x00000000` confirms that the project instance received the
  interface identified by the Cubase 16 IID. It does not validate any editing methods.
- `initialize.IHostClasses` and `editor.IHostClasses` query the initialization context at two
  different times. `handler.IHostClasses` queries the component handler separately. On success
  the probe asks the host factory for `IProjectInformation`, queries that interface explicitly
  and reads the project count. With an open project, it checks the active project for
  `IProjectObject2`. Only a successful final query confirms access to that interface.
  The probe never substitutes the first project for an inactive one.
- `0x80004002` means `E_NOINTERFACE` for that particular context and IID. An insert and a
  project plug-in may receive different contexts. A negative insert result alone cannot
  rule out support in a project instance.

## Host detection and troubleshooting

The installer and setup utility share `packaging/HostDiscovery.cs` and `packaging/DisplayName.cs`.
Detection identifies host locations. The running extension checks the interfaces required for each operation.
For a missing command, try `list_commands` in an open project. For a failed explicit selection, check the
[Project Logical Editor preset](install.md#selection-preset). For a connection or registration error,
open **Troubleshooting** in the utility and record the failing step and message.

See [compatibility](compatibility.md#cubase-15-and-16) for host and edition limits and
[project and mixer workflows](capabilities.md#project-and-mixer-workflows) for examples.
