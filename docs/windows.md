# Cubase MCP on Windows x64

Cubase 16 on Windows x64 runs the shared MCP server, tool registry, project API, event
watcher and audio analysis in the project plug-in. The Windows adapter supplies the UI
thread, window selection, WinSock transport, class metadata and runtime ABI discovery.
The x64 resolver identifies native code, virtual methods and layout operands in the
loaded executable. Versions, timestamps and image sizes do not select an ABI profile.
The MCP tools and project API remain shared with macOS; machine-code decoders are platform-specific.

## Connect a Windows client

1. [Check the downloaded installer](install.md#windows-check-update-uninstall).
   Quit Cubase and run **CubaseMCP-windows-x64-Setup.exe**.
   Setup installs for your account without administrator privileges. If detection
   misses a custom installation, choose the directory containing the Cubase executable.
   Starting in 1.0.1, review the [desktop connections](#desktop-connections) selected by setup.
   Separate **Codex CLI** and **Claude Code** tasks require their commands on PATH.
   Detection accepts numbered and unnumbered Cubase executables without a major-version allowlist.
   It records host capability as unverified until the live interface probe answers.
   To use the ZIP instead, extract it and run `.\install.ps1` in x64 PowerShell.
   Use `.\install.ps1 -Detect` for discovery only; `-ProjectOnly` remains a compatibility argument. A developer can instead
   copy the entire `build/win/VST3/Release/CubaseMCP.vst3` bundle to
   `%LOCALAPPDATA%\Programs\Common\VST3`.
2. Open a scratch project in Cubase 16. Click the puzzle icon in the right zone and choose
   **Erweiterung hinzufügen → Cubase MCP** in the German UI. No mixer insert or probe is required.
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

**Local access.** Activating the project extension starts a loopback listener with full editing
access by default. Local applications can call it. To limit access before starting Cubase, set
`CUBASE_MCP_ACCESS=observe` or put `{"default":"observe"}` in
`%LOCALAPPDATA%\cubase-mcp\access.json`. Render files go to
`%LOCALAPPDATA%\cubase-mcp\cache\renders`. The installer check and `--status --cubase 16`
use a separate read-only window message that only returns interface flags and project counts.
An insert entry point offers the experimental status route; its major version does not decide the route. To see the most recent plug-in activity,
run `Get-Content "$env:TEMP\CubaseMCP.log" -Tail 30` in PowerShell. The diagnostic probe writes a separate log.

### Windows companion

Starting with 1.0.2, setup offers **Cubase MCP in the notification area**. Open
**Cubase MCP** from Start. With the ZIP installer, launch
`%LOCALAPPDATA%\cubase-mcp\runtime\companion\Cubase MCP.exe` after installation
or pass `-NoCompanion` to skip it. Quit the app and Cubase before updating or removing them.
Closing the companion leaves the project plug-in and assistant connections active.

Click the logo to see the open project and recent changes. **Pin** keeps the menu
visible while you work. **⋯** opens setup, comparisons and the demo song.
**Settings > Assistants** checks the same profiles as setup. Use **Connect all**
to add missing connections and skills, then restart those clients. **Permissions**
edits the local access policy. **References** approves a recording for the current
project. **Updates** queries GitHub only on request. Install a previous signed
release manually if you need to go back. **Troubleshooting** checks HTTP and stdio.

Use **Keep before** before asking for a change. Choose bars, locators, a selection
or a cycle marker and optionally select tracks. The companion saves the audio under
`%LOCALAPPDATA%\cubase-mcp\comparisons`. **Before / after** plays both versions
on the same timeline. Use A, B and D for the first, second and difference signals.
Space toggles playback, I and O set loop boundaries and L restores the full loop.
**Save after** copies the original WAV without applying the playback gain.
**Take back** previews the changes before asking for confirmation. **Keep** leaves
the edit in the project and stores the comparison in **Comparisons**. To include
later edits in an unkept comparison, use **Render after** there.

Blind comparisons use the order and level matching from the extension. To pick
the second take, switch to B, optionally rank it first (for example, `B A` or
`2 1`) and confirm. The player shows the names, pick, ranking and notes after
Cubase accepts the choice. It accepts mono or stereo PCM or float WAV files
at a common sample rate.

The demo song requires an empty project and confirmation. It writes 16 bars
at 96 BPM and searches MediaBay for a HALion Sonic drum kit, bass and piano.
If a preset is unavailable, assign an instrument sound to the indicated track
before comparing renders.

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
| Gemini Desktop | Reports detection. In testing, [Gemini for Windows](https://support.google.com/gemini/answer/18263854?hl=en) 1.29.2 did not expose the Antigravity server in chat. Setup leaves Gemini CLI settings alone. |

The **Cubase skills** task is selected by default. It installs the bundled skills, scripts
and references in `%USERPROFILE%\.agents\skills`, shared by Antigravity and Codex. Selecting
Claude Code as well adds a copy in `%USERPROFILE%\.claude\skills`. Claude Desktop account
skills are managed separately in Claude. Setup skips existing unmanaged and edited skill
folders. It updates or removes only installations matching the saved file hashes.

To check the connection, open **Plugins → Installed** in Antigravity Desktop and expand
**MCP Servers** and **Skills & Rules**. In the CLI, run `agy mcp list` and ask for
`cubase_status` in a new local conversation. Avoid installing another plugin that
registers the same server. Antigravity Desktop 2.42.0 and agy 1.6.1 saw all 25 skills
and the server in a local test with Cubase Pro 16.0.10.208.

If a Store profile is missing, launch the app once, close it and rerun setup.
Before editing existing desktop settings, setup saves a sibling `.cubase-mcp-*.bak` file.
Keep backups private. They may contain credentials from other servers.

### Updates and uninstallation

Run a new setup with Cubase closed to update. The installer backs up replaced
files in `%LOCALAPPDATA%\cubase-mcp\backup-*`. It preserves existing access settings,
including on upgrades. The read-only task creates a policy only if none exists.
Remove the wizard installation under **Settings → Apps → Installed apps → Cubase MCP**.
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

The runtime resolver in `source/windows_resolver.cpp` has replaced the fixed Windows
address/layout tables on both architectures. In the Arm64EC Cubase Pro 16.0.10.208 it finds all 135 native
dependencies from code and RTTI, and all 1831 class variants of the 23 virtual methods. In the running Cubase
`diagnostics` named 130 missing dependencies before the Arm64EC catalog existed, and none with it (2026-12-25).

The live suite ran with this resolver on 2026-12-25 in a disposable 48 kHz project, in groups and not in one
uninterrupted run. No internal was missing. At the end `diagnostics` listed 146 dependencies as `code_resolved` and
67 as `interface`; the number depends on what was used.

On the current state (`IAudioExport` on Windows, `ResolverContext`):

- 28 groups passed, among them `preview_audio`, `export_delivery`, `render_contexts`, `events`, `audio events`,
  `arranger_chains`, `tempo`, `cursor`, `change_sets` and `measure_render_variation`. `robustness_test.py --attach`
  passed its 20 checks.
- `export_mix` returned a 48 kHz float32 WAV without resampling in the 48 kHz project.
- `long renders` failed in that run: a cancelled render ended only when Cubase had finished it, and there was hardly any
  progress. This is corrected, see below.
- `rollback_scope` failed now and then, only after other revert groups: `revert_changes` took the freshly loaded strip
  module for changed again and kept it. The saved state differs from the one read later; the reason is not known.
- `quantize_audio` passed without its check "intersecting a fade is refused without edits". That check expects an error
  from a dry run which another check of the same group expects to succeed.

Before that, on d7fc3b0 with the same Arm catalog, all other groups ran, partly with mono test files and in a 44.1 kHz
project. They passed, `record_take` and `save_project` included. `review_passage` ran without its ready path, and
singing was not tested. In the 44.1 kHz project `quantize_audio` reported one of 16 attacks 28 ms off the grid after
stretching, although the render had it on the grid; at 48 kHz the measurement was right.

With stereo files, `import_audio` kept left and right apart, but the server waited until the user had answered
Cubase's question about the channel configuration. This is corrected as well.

**Cancelling a render and importing stereo files (2026-12-26, same Cubase, native on Arm).** Work for Cubase's main
thread now has two lanes (`source/job_lane.h`). Calls run one at a time as before. A look at the windows or an answer
to a dialog also runs while a call is inside a message loop of Cubase's.

- A cancelled render stops: the server answered again after at most 2.6 s. Checked right at the start, in the middle,
  at 90 and 95 %, through a closed stream, `notifications/cancelled` and the pause switch, with a plug-in window open
  and with Cubase minimized. No file was left behind and the next render worked. Progress is read from the growing file.
- Cubase asks before it changes a channel's format while its preference "VST - Warn on Channel Configuration Change"
  is on. `import_audio` confirms that question for the track it has just created (`source/own_question.h`), in about
  0.1 s, also with Cubase minimized. The preference stays as it is. A question the user caused stayed open, even while
  an import ran beside it. If the question has to be refused, the result says that the track is mono.
- The dialog is recognised without its title: exactly one new window, and every other window of Cubase takes no input.
  Only the German interface was tried.
- 385 live checks and the 20 checks of `robustness_test.py --attach` passed on this state. `shared_delivery` ran only
  in part, because Omnivocal does not exist for Arm. The other groups were not repeated. The x64 build passes its
  build tests; it was not run in Cubase.

The results below are from the fixed table before it.

The live suite ran in Cubase Pro 16.0.10.208 on Windows on Arm on 2026-12-23 in a disposable project, installed from
the Arm ZIP: 1029 checks passed and 2 failed, without a crash. One failure needed FFmpeg. The other was the test
itself, which compared a late selection event along with two project summaries. An earlier run found one wrong
address, `CmAttributes::find`, which had broken Expression Maps and articulations. Limits of this run:

- With the build before that correction, Cubase once stopped responding for about five minutes while an insert was
  removed, then went on. The cause is unknown. It did not happen again in ten runs of `routing,side-chain,sends` and
  100 rounds of loading and removing two inserts.
- There is no Omnivocal for Windows on Arm. `sing_melody` is therefore not offered there and says so when a client
  calls it anyway. Lyrics on notes do not need it.

A second run on the same day, with FFmpeg n9.1 for Arm64 installed, passed `lyrics`, `articulations`,
`export_delivery`, `preview_audio` and `live_delivery.py` with AAC, MP3 and Opus.

A third run took all default groups in one go. It reported a stop by a client as the user's, as 14 of 60 start and
stop pairs did afterwards. With that corrected, all 60 pairs belonged to the client, stops and starts made by hand to
the user, and the whole run passed 654 checks without a failure or crash. The opt-in groups `record_take` (after the
correction) and `save_project` (before it) passed 14 and 26 checks. Singing was not tested, nor the ready path of
`review_passage`, which needs the debug tools.

To package the same files locally, use PowerShell 7 from the repository root.
The companion uses the Visual Studio MSBuild C# compiler and the .NET Framework
4.8 targeting pack. To build just the app, run
`./scripts/build_companion.ps1 -Output build/companion-win -Version 1.0.2`.
Its `--test <report-file>` option exercises the local data formats, audio switching
and German and English views. With Cubase running and the bridge installed,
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
python scripts/gen_windows_abi.py 'C:/Program Files/Steinberg/Cubase 16/Cubase 16.exe'
```

This writes `source/windows_x64_fingerprints.inc` or `source/windows_arm64ec_fingerprints.inc`. Reference RVAs in
`scripts/windows_abi_reference.json` are offline input; no reference address is used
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
./build/arm/arm64ec/bin/Release/cubase-mcp-windows-image-test.exe 'C:/Program Files/Steinberg/Cubase 16/Cubase 16.exe' scripts/windows_abi_reference.json
```

It maps the program privately, runs none of its code, never writes to the file, and compares the result with the
reference. On Arm64EC it then changes the mapping the way an update can: it moves every function that is a target or
a witness, with all references to them, changes one layout operand or one instruction of the evidence at a time, and
duplicates evidence. The resolver has to find the new place or refuse. Result for 16.0.10.208 on 2026-12-25: after
120 functions moved, all 135 dependencies were found again; of 56 changed layout operands 54 were read correctly and 2
refused; changed or ambiguous evidence never led to a wrong place. The first resolution of everything took 1.2 s.

Runtime-migration validation on Cubase Pro 16.0.10.208, Windows x64:

- Release build and all nine CTest targets pass, including the actual resolver with an
  unknown build identity, moved methods, changed field operands and conflicting evidence.
  The adapter coverage check and both PCM/float WAV-reader tests also pass.
- The broad development run (`build/windows-runtime-live-retry.log`) recorded 301 passing
  checks, nine failures and one warning. It exposed missing project-root method coverage,
  plus test-harness and quantization-preview errors. An earlier run had already exposed
  masked jump-thunk ambiguity, which was corrected before this broad run. These development
  runs are not a successful full-suite certification.
- The targeted follow-up (`build/windows-runtime-live-final.log`, source hash
  `22738627f544`) passed 164 checks across mixer volume, duplication, recording setup,
  project saves, arranger chains, audio events, tempo, lyrics, commands and status (plus
  audio import). All 211 used dependencies resolved. Its one remaining failure was the
  Python output code page rejecting Japanese lyric diagnostics; there were no warnings.
- After correcting UTF-8 test output and the shared read-only quantization preview,
  `--only=quantize_audio,lyrics,verified_status` (plus automatic audio import) passed all
  57 checks in 196 seconds, with no failures or warnings. Source hash: `4915d15d4a64`;
  log: `build/windows-runtime-live-followup.log`. All 188 used dependencies resolved.
  All 16 quantized attacks measured 0.0 ms grid deviation, fade protection and undo passed,
  Japanese/long lyrics survived round trips, and Omnivocal's rendered vowels differed
  as expected (ah 16.9 dB, ee -7.4 dB in the test's spectral comparison).

These are local x64 migration tests, not an all-groups certification, a macOS live run
or Arm64EC validation. Synthesizer V was not used. The native Arm checks are performed
separately by the maintainer; the missing Arm decoder/catalog described above remain work
to complete before that platform can use the new native resolver.

The delivery test uses temporary Unicode paths and requires FFmpeg. For the full shared
regression suite, open a **new, empty, unsaved** project at 120 bpm, close all other
projects and leave the test project active. Use full access for the duration of the test.
The suite creates and deletes tracks, renders audio and exercises undo. Confirm any
discard prompts only for the test plug-ins. Factory instrument tests require the
corresponding instruments and MediaBay content, including Retrologue, Groove Agent SE and HALion Sonic.
The `sing_melody` group and the listening check of `lyrics` require Yamaha Omnivocal, which
does not exist for Windows on Arm. On x64, install it through Steinberg Download Assistant,
restart Cubase so it scans the plug-in, and open Omnivocal once to accept its terms yourself. Omnivocal 1.0.6 was tested with
Cubase Pro 16.0.10.208. It supports English and Japanese. The MCP loads it on an
instrument track, writes the syllables on its notes, and waits for synthesis
before rendering. An existing instrument is replaced only with `discard: true`.

Run the focused checks in a new empty project with
`python -u tests/live_test.py --only=sing_melody,lyrics,articulations`.
These changes are in the development build following release 1.0.2.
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

## Cubase Pro 16.0.10.208 on Windows 11 x64

The [signed 0.9.2 rehearsal](https://github.com/johannhartmann/cubase-mcp/actions/runs/50816129448)
at commit `104ceb9` was installed over an existing per-user installation. Windows validated
the Mayflower GmbH signatures and timestamps on setup, the uninstaller, the bridge and the VST3 binary.
The installed binaries matched the workflow artifact. The published v0.9.2 EXE is an earlier build.

The main live run passed 652 checks in 64 groups with the stock Steinberg instruments.
`sing_melody` was not part of it. All 198 internal dependencies used by the run resolved.
Cubase asked for confirmation when removing some edited effects. The installed bridge passed
18 checks, HTTP passed 205, audio analysis passed 109 and Windows paths and codecs passed three.

The two opt-in groups passed separately, with 14 checks for recording and 26 for saving.
In an earlier combined run, both groups passed their functional checks but the final event check
reported one stop after a count-in as a user action. The transport call succeeded in the same second.
The separate recording run attributed both stops to the client. The run on Windows on Arm showed the same
symptom and its cause: the watcher could see the change before the call had returned. Since then the call
claims the change before it acts. The x64 build has not been run in Cubase with that correction yet.
These results do not update the [verification table](compatibility.md#what-the-extension-reports)
embedded in the installed binary, which can still report `untested`.

The running `Cubase 16.exe` loaded `projectplugin.dll` and the regular `CubaseMCP.vst3`
after manual activation in the right zone. With one empty project open, `cubase_status`
reported `connected=true`, `cubase.entry="project"`, `project.count=1` and `project.open=true`.
All four interface checks succeeded, including `IProjectPluginHost`, `IHostClasses`,
`IProjectInformation` and `IProjectObject2`. Automatic selection and `--cubase 16` reached
the same process. With only 16 running, `--cubase 15` reported a disconnected host.
The shared HTTP and stdio transports exposed 98 tools. Live tests covered MIDI track and
part creation, note edits, controllers, markers, undo, tempo, locators, transport position,
timing and harmony analysis, WAV import, export, preview and analysis. Lowering a channel
by 6 dB changed the rendered peak from -27.3 to -33.3 dBFS. Restoring it restored the peak.
Additional checks covered the strip, sends, volume automation, StudioEQ discovery and loading,
and the named OutputL parameter. The extension remained available after restarting Cubase.
The MIDI file tests checked round trips with notes and controllers, tempo changes,
undo, copying and moving parts across tracks and duplicating audio, instrument and
MIDI tracks. Save tests verified first save, saving changes in place and copying
both clean and modified projects.
Recording tests switched inputs, arming and monitoring on audio, MIDI and
instrument tracks. Two live takes confirmed that only the armed audio track
recorded and that a one-bar count-in at 120 bpm shortened the recorded material
by about two seconds for the same transport time.

This is partial coverage of a private interface, recorded before the runtime resolver migration.
The current x64 adapter has no executable-version, PE timestamp or image-size allowlist.
Code and layout evidence is checked per dependency; a missing or ambiguous match disables
the affected operation. New code fingerprints may still be needed after compiler changes.
Further live checks exercised track versions, arranger events,
Expression Maps, send and plug-in automation, audio quantization, time edits and undo.
The German export dialog was tested with cancellation during a long render and during a
multi-file delivery, including restoration of mixer and locator state. The temporary
instruments covered preset discovery, parameter edits, audition and similarity search.
Use disposable projects for untested operations. A successful connection alone does
not certify the Windows build or the availability of individual sound libraries.

## Cubase Pro 15.0.40.324 on Windows 11 x64

### Entry points that do not require a mixer insert

The insert is a diagnostic control. The preferred user workflow leaves the project's signal
path alone. The following observations on 2026-12-20 come from the running process, the two
different Cubase caches and a static Ghidra 12.2 analysis of the installed x64 build.

- **Application services.** The Cubase module cache lists `HostChannelAccess`, `ARA Service`
  and `VR Player Remote` in category `Service`. All three modules were loaded in Cubase.
  In `hostchannelaccess.dll` (component 1.3.10.239), the factory registers a service.
  The function at RVA `0xBDC0` queries its incoming context for the Windows GUID of
  `IHostClasses`. The function at RVA `0xA410` uses that same stored interface to request
  `IProjectInformation`. This is evidence for an application-level path to the project.
  All observed services were Steinberg components. Discovery and initialization of an
  independently authored service are unverified. A VST3 scanner entry alone cannot prove this.
- **Tonalic.** In `araservice.dll` (3.3.30.681), the browser capability query at RVA `0x60BC0`
  checks the exact feature key `AXtFeaturCanBrowser` and tests a string for `Tonalic`.
  The Cubase executable also handles the Tonalic name when constructing the UI.
  [Celemony's Cubase instructions](https://live.cdngate.helene.audio.celemony.com/helpcenter.html)
  describe the ARA integration from 15.0.30. This does not establish a general right-zone API.
- **MIDI Remote.** The installed `midiremote_api_v1.d.ts` exposes transport, mixer,
  track selection, plug-in management and command bindings. This is a candidate for a
  limited controller integration. Access to the full project tree has not been demonstrated.

The next compatibility test is to establish whether Cubase offers third-party service
discovery and supplies the same host context, with no insert in a clean project. Keep the
Cubase 16 project plug-in as an independent test path. These RVAs identify observations in
one build only and are never called by the plug-in.

### Diagnostic VST3 results

The SDK validator passed 47 checks with zero failures. The offline factory test instantiated
both classes and queried both project interfaces successfully. In Cubase, the scanner recorded
both classes in `vst3plugins.xml`. Only **MCP Insert Probe** appeared in
`VstPlugInfoV4.xml`. The right-zone tab setup in an empty project listed VSTi, Media, CR, Meter
and Automation, all enabled. No project probe was offered or instantiated. The Cubase 16
activation procedure therefore did not work on this installation.

On 2026-12-20, `Cubase15.exe` loaded and initialized **MCP Insert Probe**. The insert's
`initialize` context returned `0x00000000` for `IHostApplication` and `0x80004002`
(`E_NOINTERFACE`) for the Cubase 16 `IProjectPluginHost` IID. This rules out using that
IID through the tested insert context. There was no project instance to test separately.

The extended insert probe on Stereo Out obtained the active project through `IHostClasses`
in the same Cubase version on 2026-12-20. The following results were observed twice in the
Cubase process, during restoration of the saved scratch project and when opening the editor.

| Check | Result |
|---|---|
| Initialization context, `IHostClasses` | `0x00000000` |
| `createInstance(IProjectInformation)` and explicit interface query | Both `0x00000000` |
| `projectCount()` | 1 |
| `activeProject()` | Non-null |
| Active project's `IProjectObject2` | `0x00000000` |

The separate component handler returned `E_NOINTERFACE` for `IHostClasses`. Keep the initialization
context for this path. The probe did not enumerate tracks, test edits or invoke the JSON service.
See [host classes and project interfaces](internals.md#3-host-classes) for the macOS research.

With the updated probe loaded, a live MCP `tools/call` for `cubase_status` returned
`connected=true`, `project.count=1`, `project.open=true` and `IProjectObject2=true` both
with automatic selection and with `--cubase 15`. Selecting 16 with only 15 present returned
`connected=false`.

## Review corrections and validation

The installer and Windows companion compile the same `packaging/HostDiscovery.cs`.
Version numbers identify hosts; actual interface and runtime code evidence determine
capability. New desktop connections use the version-neutral bridge. Existing managed
and manual connections are retained. The companion displays registration failures
with the operation, error message and diagnostic code returned by its helper.

The shared C++ `TimeMap` now lives in `source/time_map.{h,cpp}` and rejects missing,
malformed or unreadable tempo/signature data. It never substitutes 120 BPM or 4/4
for a failed read. Tool access checks and change tracking use one argument-dependent
`ToolContract`. Change records publish structured `title` and `scope` fields consumed
by both companions; legacy summaries are display text only. Resolver diagnostics
retain each receiver variant and the reason for cached failures.

Live scenarios deliberately share a scratch project. A failed assertion or exception
now stops dependent scenarios, stops transport and cleans the failed group's owned
tracks, followed by suite teardown. It does not claim that arbitrary plug-in state
can be restored by a blind undo. Rerun a failed scenario in a fresh scratch project.
Native macOS and Arm64 validation must be run on those platforms.

Validation on 2026-12-25 (Cubase Pro 16.0.10.208 x64):

| Check | Result |
|---|---|
| Release build and CTest | 13/13 passed, including unknown build identities, moved methods/fields, ambiguous/missing dependencies and strict time maps |
| Host discovery and installer fixtures | 15, 16, 17, 99 and unnumbered hosts; unknown-version setup install/upgrade/uninstall passed |
| Desktop clients and companion | Managed-registration preservation, 32 packaged skills, structured helper errors, offline companion checks passed |
| Live integration scenarios | 166 assertions in 17 selected groups passed; one source-change warning because the final timing hardening was built during the run |
| Final timing build `f22865071aae` | 51 additional assertions in six groups passed, zero errors/warnings; includes native timing reads, ramps, signatures, MIDI export/import and structured history |
| Explicit host selection | HTTP and stdio accept the running major and reject a different unknown selector, rather than routing to the wrong host |
| Companion live connection | HTTP and stdio agree on the active project, 98 tools |
| Closed-project timing | Explicit `Cannot read project Tempo` failure; no fabricated 120 BPM or 4/4 |
| Native export | Project-rate 48 kHz float32 WAV without resampling; AIFF delivery and audio quantization passed |

These are focused regression scenarios, not a complete run of every live group.
No Synthesizer V was used. The native macOS/Swift and Windows Arm64 checks were not
run on this x64 machine. The macOS companion now also has an unknown-major bundle
identifier fixture, to run with its native tests. Large host integration modules
still contain further refactoring opportunities; the extracted timing, tool-effect,
change-scope, resolver-state and assistant-process boundaries are the changes tested
here. Local detailed logs are under `build/review-*.log` (not committed).
