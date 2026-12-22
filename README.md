<img src="docs/images/logo/E4.svg" width="96" height="96" align="right" alt="Cubase MCP logo">

# cubase-mcp

An [MCP](https://modelcontextprotocol.io) server that runs **inside Cubase 16** and lets an AI assistant edit
the open project live: read and write MIDI notes, create and rename tracks, mix, insert or cut out sections, render
a range to listen to it, and take back what got worse. It is built for an iterative loop:

> edit a section → render it and listen → change it → take back what got worse

Changes appear in Cubase's editors immediately. Check each result's `recovery` field before taking
another step. Some operations, such as saving over the active project file, cannot be undone.

## Cubase 15 and 16

On **Cubase 16**, enable **Cubase MCP** in the right zone under Project Plug-ins. No mixer insert is
required. Windows and macOS share the MCP tools, HTTP server and stdio bridge. Each platform has its own
adapter for Cubase's internal interfaces.

| Platform | Tested host | Installation |
|---|---|---|
| Windows 11 x64 | Cubase Pro 16.0.10.208 | [Per-user setup or ZIP](#windows-x64) |
| macOS 15 or later, Apple silicon | Cubase Pro 16.0.5.174 running natively | [Installer package or per-user script](#macos) |

**Cubase 15** is experimental. The Windows wizard skips it. The diagnostic probe on Windows
could read host status but did not establish project editing. See the [compatibility matrix](docs/compatibility.md#cubase-15-and-16)
for the separate macOS experiment and edition limits.

See the [Windows live results](docs/windows.md#cubase-pro-16010208-on-windows-11-x64) for the signed
build, including a playback-stop attribution issue observed during recording with a count-in.

## Quick start

### Windows x64

1. Download **CubaseMCP-windows-x64-Setup.exe** from [Releases](https://github.com/johannhartmann/cubase-mcp/releases).
   Check its [signature and checksum](#windows-installation-and-updates) before running it.
   Starting with **v1.0.0**, expect a valid signature from **Mayflower GmbH**.
2. Quit Cubase and run setup. It detects Cubase 16 and installs for your account without administrator
   rights. From 1.0.1, setup preselects detected ChatGPT Desktop, Claude Desktop and Google
   Antigravity connections and installs the bundled Cubase skills. Clear any checkbox to skip it.
   Gemini for Windows is detected separately and did not pick up Antigravity's local tools in testing.
   Codex CLI and Claude Code remain optional.
   Starting with 1.0.2, setup also offers the [Windows companion](docs/windows.md#windows-companion).
   Open **Cubase MCP** from Start and click its logo in the notification area to check the
   connection, pause assistants, listen to changes or take them back.
   Local applications can edit projects by default. Select read-only access to restrict a fresh installation.
3. Open an empty project in Cubase 16. In the right zone, click the puzzle icon and add **Cubase MCP**
   if it is not already active. Setup leaves this Cubase preference to you.
4. Restart your assistant and ask it to call `cubase_status`. Check for `connected: true`, `cubase.entry: "project"`
   and `project.open: true`. Then ask for `diagnostics` to check feature availability on your build.
   [Windows setup](docs/windows.md#connect-a-windows-client) covers custom install locations and manual client configuration.

### macOS

**Requirements:** Cubase 16 on macOS 15 or later, on a Mac with Apple silicon, with Cubase running natively
(not "Open using Rosetta": the extension is arm64 only). Tested with Cubase Pro, Artist and Elements; in Artist and
Elements everything but Expression Maps works, within the edition's limits (Elements: 8 insert slots, 48 audio
tracks ...), which `cubase_status` reports ([Cubase editions](docs/compatibility.md#cubase-editions)).

1. **Install.** Quit Cubase, download `CubaseMCP-macos-arm64.pkg` from the
   [latest release](https://github.com/johannhartmann/cubase-mcp/releases/latest) and double-click it. The
   installer is signed with a Developer ID and notarized by Apple. It asks for an administrator and installs for all users (details,
   update, uninstall: [Install, update, uninstall](#install-update-uninstall)). It also connects the assistants
   installed for you (Codex and the ChatGPT app, Antigravity and Gemini for Mac, Gemini CLI, Claude Code, Claude
   Desktop): nothing to type afterwards.
   *Without admin rights* or from a terminal, the per-user installer does the same for your user only:
   `curl -fsSL https://github.com/johannhartmann/cubase-mcp/releases/latest/download/install.sh | bash`
   (append `-s -- --connect claude-code,codex --skills` to also connect Claude Code and Codex and add the skills).
2. **Activate.** Start Cubase, open the right zone and switch **Cubase MCP** on among the Project Plug-ins. Cubase
   loads it at every start from then on.
3. **Check that it runs.** One read-only call (it changes nothing; the answer contains `"running_in_cubase": true`):
   ```bash
   curl -s http://127.0.0.1:7720/mcp -H 'Content-Type: application/json' -H 'Accept: application/json, text/event-stream' \
     -d '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"cubase_status","arguments":{}}}'
   ```
4. **Connect your assistant.** For Claude Code:
   ```bash
   claude plugin marketplace add johannhartmann/cubase-mcp-plugin
   claude plugin install cubase-mcp@cubase-mcp
   ```
   Codex, ChatGPT, Gemini, Claude Desktop and others: [Connect your assistant](docs/clients.md). Then open a new chat
   and ask: *"Which project is open in Cubase, and what sections does it contain? Leave it unchanged."*
5. **Try an edit you can hear** ([First things to try](#first-things-to-try)).

<img src="docs/images/companion-menu.png" width="340" alt="The menu bar app: ready, the latest changes by assistants, each to hear before and after and to take back"> <img src="docs/images/companion-listen.png" width="340" alt="Listening to a change: before and after in sync, at the same loudness, then keep or take back">

```mermaid
flowchart LR
    A["MCP client<br/>(assistant)"] -- "Streamable HTTP<br/>127.0.0.1:7720/mcp" --> E
    A2["stdio client"] -- stdio --> B["cubase-mcp-stdio<br/>(bridge)"] -- HTTP --> E
    C["Cubase MCP.app<br/>(optional, macOS)"] -- HTTP --> E
    subgraph Cubase["Cubase 16 process"]
        E["CubaseMCP.vst3<br/>(extension, MCP server)"] --> P["open project:<br/>tracks, notes, mixer, renders"]
    end
```

cubase-mcp is a VST3 plug-in that Cubase loads as an extension. It drives Cubase's own internal project and edit
interfaces, worked out by reverse engineering ([docs/internals.md](docs/internals.md)). No MIDI Remote script is
needed. Cubase can still display dialogs, for example when removing an effect with edited settings.

> **Before editing**, save your project. Cubase updates can change undocumented interfaces.
> The [Windows adapter](docs/windows.md#cubase-pro-16010208-on-windows-11-x64) checks the executable build
> before using its x64 method table. The [macOS adapter](docs/robustness.md) also recognizes code patterns
> at runtime. Check `diagnostics` after an update. A tool can appear in the catalog even if a required
> interface is unavailable. The [compatibility table](docs/compatibility.md) explains the status for each feature.

## Connect a client

On a Mac the installer package does this for you (Customize > Connect installed assistants, on by default); for an
assistant you install later, the menu bar app offers to connect it, or click **Connect all** under Settings > Assistants. No
terminal needed. By hand:

Choose one connection per assistant to avoid duplicate tools. If Windows setup registered
`cubase-mcp-16`, try that entry first. For manual setup, see [Windows clients](docs/windows.md#connect-a-windows-client)
or the [client guide](docs/clients.md).

| Assistant | Command or step |
|---|---|
| Claude Code | `claude plugin marketplace add johannhartmann/cubase-mcp-plugin`<br>`claude plugin install cubase-mcp@cubase-mcp` |
| Codex, ChatGPT desktop app | `codex mcp add cubase-mcp --url http://127.0.0.1:7720/mcp` (the tools)<br>`codex plugin marketplace add johannhartmann/cubase-mcp-plugin`<br>`codex plugin add cubase-mcp@cubase-mcp` (the skills) |
| Gemini for Mac (its Antigravity button) | `/Applications/Gemini.app/Contents/Helpers/agy plugin install https://github.com/johannhartmann/cubase-mcp-plugin` |
| Antigravity | `agy plugin install https://github.com/johannhartmann/cubase-mcp-plugin` |
| Gemini CLI | `gemini extensions install https://github.com/johannhartmann/cubase-mcp-plugin` |
| Claude Desktop on macOS | open `cubase-mcp.mcpb` from the release ([skills](docs/clients.md#claude-desktop)) |
| Other local MCP clients | add `http://127.0.0.1:7720/mcp` (Streamable HTTP) or configure the stdio bridge for [Windows](docs/windows.md#connect-a-windows-client) or [macOS](docs/clients.md#other-clients) |
| Browser or phone | the server accepts local clients on the computer running Cubase and rejects web origins |

The [plugin](https://github.com/johannhartmann/cubase-mcp-plugin) brings the connection and the 27
[Agent Skills](#agent-skills). Cubase must be running with the extension active. In the optional companion
on macOS and Windows, use **Settings > Assistants** to connect clients installed later and
**Settings > Troubleshooting** to test the connection.

### Agent Skills

The 27 skills are in the [Agent Skills](https://agentskills.io) format. `cubase-tool-guide` tells the assistant which
tool fits a task and which skill takes over; the others are workflows: render, hear, compare, change, revert. You need
not call them; ask for what you want, and the assistant loads the skill that fits. What each is for:
[docs/skills.md](docs/skills.md).

They come with the plugin. On macOS, `install.sh --skills` can also link them into the folders
clients read ([Without the plugin](docs/clients.md#without-the-plugin)), and the server itself offers them to clients
with MCP's [Skills extension](https://modelcontextprotocol.io/seps/2640-skills-extension). Use one way only.

## First things to try

On either platform, open a new empty project and ask *"Create a MIDI track called Sketch, write four quarter
notes starting at bar 1, then read the notes back."* Check the part in Cubase and ask *"Undo those changes."*
To hear MIDI, route the track to an instrument.

On macOS and Windows, the companion's **⋯** menu offers a 16-bar demo song in A minor with stock
instruments ([docs/companion.md](docs/companion.md#the-demo-song)). Then:

- *"Lower Demo Keys velocities by 25 in the chorus only."* In the menu bar app, click **Keep “before”** first (the
  locators are on the chorus), then ask, then **Listen before/after** on the new change: from bar 9 the chords are
  softer, intro and verse are unchanged. **⋯ > Check the demo keys** confirms the 24 chorus chord notes at velocity
  60 instead of 85; after **Take back…** the same check shows 85 again. If the “before” is silent, an instrument is
  still loading its samples: wait a few seconds and keep it again.
- *"Dry run first: let Demo Bass follow the groove of Demo Drums in the chorus. Show the timing moves, change
  nothing yet."* The chorus hi-hats are swung, so the dry run moves the bass off-beats about 80 ticks later.
- *"Which chords are in the chorus? Put a marker on each bar."* Markers Am, F, C, G on bars 9–12.

In your own projects, for example: *"Render the chorus and tell me if the low end is muddy"* (`analyze_audio`),
*"Quantize the selected notes to eighths, 70 %"* (`get_selection`, `quantize_notes`), *"Make the chorus punchier,
then show me what you changed"* (a change set), *"Take that back"* (`revert_changes`).

## How it behaves

| What changed | How it comes back |
|---|---|
| Notes, controllers, parts, tracks, arrangement, tempo, time signature, markers, automation | Cubase undo steps; the result counts them (`undo_steps`; `write_notes` that creates a part takes 2) |
| Volume, pan, mute, solo, routing, sends, channel EQ, strip modules, plug-in parameters, bypass, locators | Not in Cubase's undo history: the result holds the exact call that puts the old values back |
| Replacing or removing a plug-in, a strip module or an instrument | Its settings are lost for good: refused unless the call says `discard: true` |
| Recording a take | Undo removes the events. Audio files can remain in the project's Audio folder |
| Saving a project | Undo does not restore an overwritten file. Use `copy: true` on a saved project to keep a separate copy before editing |
| `run_command` | Depends on the Cubase command: reported as unknown |

Changes are grouped into **change sets**: `begin_changes` / `end_changes` give a request like "make the chorus
punchier" a name, and every call outside a named set is a set of its own. `list_changes` shows what was changed, by
which client, with what recovery. `revert_changes` shows a plan first and takes a set back in one of two ways:
Cubase's undo, only when every undo step from the set's first one on is the set's own (no hand edit and no other
client's change in between), or selectively: mixer values are restored only where nobody changed them since, notes
the set wrote are deleted only if they are still exactly as written, and parts and tracks the set created only when
nothing else is left in them. A selective revert can be partial; the result says what it could not take back. Read
the plan before confirming.

**Access modes** decide what each client may do ([Security](#security)): `paused`, `observe`, `assist` or `full`.
A refusal that names the mode is your decision; `cubase_status` shows each client its mode.

**Events:** every tool result tells the assistant what you did in Cubase since its last call: edits by hand (which
tracks, and which of its change sets they may affect), faders, mute and solo, inserts, sends, channel EQ and strip
modules, playback started or stopped, another project, a new selection. `wait_for_event` lets it wait for your next
edit or selection. Clients that support the MCP Events extension (SEP-3415) can subscribe instead. Details and
limits: [docs/events.md](docs/events.md).

## What it can do

The standard catalog in 1.0.0 contains 98 tools. Call `tools/list` for the installed version.
The [tool reference](docs/tools.md) also lists five development tools that are disabled by default.

| Tool | What it does |
|---|---|
| `project_summary` | A short, bounded summary of a large project: length, tempo and meter changes, key (if the project has a key track), sections, tracks with content, selection, the section the user is in |
| `project_overview` | Tempo map, time signatures, all tracks with their parts |
| `analyze_harmony` | Chords (with inversions, confidence and alternatives) and key (candidates, ambiguity, modulations) estimated from the notes, apart from what the chord track says |
| `analyze_timing`, `transfer_groove` | How a MIDI or audio track sits against the grid (offsets, swing, drift, velocity per grid step), and moving notes onto another track's groove with a strength |
| `get_selection` | The parts, audio events and MIDI notes selected in Cubase, and the locators, so "these notes" can be edited by id |
| `get_notes` | Notes of a track, optionally in a range: pitch, position, length, velocity |
| `write_notes` | Write notes; `replace` rewrites a section; creates or extends parts as needed |
| `edit_notes` | Change pitch, velocity, position or length of notes; delete notes |
| `create_variations` | Propose, hear and keep variations of a MIDI part (also revoicing and combining takes) |
| `get_controllers`, `write_controllers` | MIDI CC, pitchbend and aftertouch of a track |
| `quantize_notes`, `humanize_notes` | Quantize (with strength and swing) or humanize notes in a range, or exactly the selected notes |
| `quantize_audio` | Tighten an audio track: find the attacks, slice its audio events there and move the slices to a grid (or only report the timing) |
| `get_chords_and_keys`, `write_chords`, `follow_chord_track` | Chord track and key signature events; write native chords; make tracks follow the chord track |
| `get_arranger`, `write_arranger`, `write_arranger_chain` | Arranger sections and chains (play orders), arranger mode |
| `get_expression_maps`, `set_expression_map`, `delete_expression_map`, `get_articulations`, `set_articulations` | Expression maps and articulations on notes |
| `add_track`, `duplicate_track`, `update_track` | Add (MIDI, instrument, audio, folder, group or FX channel), copy with parts, channel and sound, rename, move into folders, delete tracks or switch their Track Version |
| `get_mixer`, `set_mixer` | Volume, pan, mute, solo and output routing (to groups or buses) of tracks and groups, audible right away |
| `get_recording_setup`, `set_recording_setup` | Prepare a recording: arm tracks, choose inputs, monitoring, metronome and count-in; says what is still missing |
| `list_plugins`, `get_inserts`, `set_insert`, `set_instrument` | Insert effects and instruments: load, bypass, remove |
| `list_presets`, `load_preset`, `audition_sounds`, `find_similar_sounds` | Browse the MediaBay's presets, load one, hear a phrase with other sounds, find sounds like a reference |
| `sing_melody` | A synthetic voice sings a melody with lyrics and a direction per section (needs Synthesizer V Studio by Dreamtonics with a voice) |
| `get_plugin_params`, `set_plugin_params` | Read and set plug-in and instrument parameters (values or text such as `-12` dB or `On`) |
| `capture_mix_setup`, `apply_mix_setup` | Save channel chains and sends as a mix setup, compare or apply it elsewhere |
| `get_sends`, `set_send` | Sends to group/FX channels: destination, level, pre/post, on/off |
| `set_sidechain` | Feed a compressor's or gate's side-chain (insert or channel-strip module) from other tracks, e.g. kick ducks bass |
| `list_automation_targets`, `get_automation`, `write_automation`, `automation_gesture` | Automation of volume, pan, mute, send levels and plug-in parameters; delay throws, reverb swells, filter rises |
| `get_markers`, `write_markers` | Markers and cycle markers (song sections) |
| `edit_time` | Insert time, cut a section out, or clear it, across all tracks |
| `create_part`, `edit_arrangement` | Create empty (named) MIDI parts; move, copy (also onto another track), duplicate, split or delete MIDI parts and audio events |
| `update_events` | Rename and trim parts and audio events; mute; volume, fade-in/out, pitch (transpose, fine-tune) and realtime time stretch of audio events |
| `set_tempo`, `set_time_signature` | Tempo of the song or a section (also ramps); time signature changes |
| `get_channel_strip`, `set_channel_eq`, `set_channel_strip` | Channel EQ, gate, compressor, saturation, limiter |
| `import_audio` | New audio track with WAV/AIFF files at given positions |
| `save_project` | Check the destination with `dry_run: true`. Supply a name on first save. Later saves update the active file. A copy keeps the original open |
| `import_midi` | A MIDI file (.mid) onto new tracks or an existing one, on request with its tempo and time signatures; a preview says what is in it |
| `export_midi` | Notes and controllers of the project or a passage as a MIDI file (.mid) with tempo and time signatures, for other programs or notation |
| `export_mix` | Render a range of the mix (or of some tracks: a stem, or an arranger chain) to a file to listen to |
| `render_contexts` | The same passage as full mix, solo and mix-minus views, sample-aligned, ready to preview |
| `preview_audio` | Part of a render (or an approved reference) as an audio excerpt, waveform or spectrogram, on request (`media: true`) |
| `map_project_time` | Many times (onsets, releases from a recording) to bars and beats against the tempo map, ramps included |
| `analyze_audio` | Render and measure a range: loudness (LUFS, range), true peak, RMS, frequency bands, stereo image, per-bar timeline; A/B comparison with an earlier render |
| `measure_render_variation`, `watch_sound`, `audition_takes` | How much renders vary on their own; a sound before and after a tweak; blind auditions of takes |
| `compare_tracks` | Render each of several tracks alone and compare them per frequency band: who leads which band, where tracks mask each other |
| `compare_reference`, `compare_structure` | A section against a reference recording (loudness, tonal balance, dynamics, stereo); the song form against a reference's |
| `review_mix`, `try_mix_experiment`, `tune_to_target` | Places in the mix worth listening to; a measured, reversible change on a passage; one level tuned to a measured target |
| `review_passage` | Opt-in review of a new recording or an edited passage |
| `export_delivery`, `check_delivery` | A delivery set of named versions with the same range, measured; codec previews |
| `locators`, `transport` | Locators; play/stop/record/cycle; read and move the project cursor |
| `undo` | Undo or redo edit steps |
| `begin_changes`, `end_changes`, `list_changes`, `revert_changes` | Name a group of changes, see what was changed by whom, take a group back while keeping later edits |
| `get_events`, `wait_for_event` | What happened in Cubase since a cursor; wait for the next such event |
| `run_command`, `list_commands` | Any Cubase command from the Key Commands catalogue (quantize, split, …) |
| `cubase_status`, `diagnostics` | Connection, access mode, build and how each internal was found; per feature whether it is verified on this build |

Full reference with all parameters: [docs/tools.md](docs/tools.md).

Positions are bars (`9`, `9.5`), `"bar.beat.sixteenth.tick"` (`"5.3.1.0"`), seconds (`"12.5s"`) or markers
(`"marker:Chorus"`); note starts and lengths are beats; pitches are MIDI numbers or names (C3 = 60). Example
`write_notes` call:

```json
{
  "track": "Bass",
  "start": 9,
  "mode": "replace",
  "length": 4,
  "notes": [
    {"pitch": "C2", "start": 0,   "length": 1},
    {"pitch": "G1", "start": 1,   "length": 0.5},
    {"pitch": "A#1", "start": 1.5, "length": 0.5, "velocity": 90},
    {"pitch": "F1", "start": 2,   "length": 2}
  ]
}
```

### Protocol

The endpoint speaks MCP's Streamable HTTP transport in both protocol eras: the stateless revision 2026-07-28
(`server/discover`, version and standard headers per request) and the `initialize` handshake of 2024-11-05 to
2025-11-25. Renders report progress when the request carries a progress token (the answer then becomes an SSE
stream of `notifications/progress`, ending with the result), and they can be cancelled: in 2026-07-28 by closing
the response stream, before that by `notifications/cancelled`. A cancelled render stops in Cubase within about a
second and leaves no file behind.

The [Agent Skills](#agent-skills) are served too (Skills extension, SEP-2640: `skills/list`, `skills/get`), each file
as a resource `skill://<skill>/<path>` for `resources/list` and `resources/read`.

## Install, update, uninstall

Quit Cubase before installing, updating or uninstalling: nothing is replaced while it runs.

### Windows installation and updates

The [Windows release workflow](docs/windows.md#github-builds) uses Microsoft Artifact Signing for the installer,
uninstaller, VST3 binary and stdio bridge. Regular branch and pull request builds are unsigned.
The [v0.9.2 release](https://github.com/johannhartmann/cubase-mcp/releases/tag/v0.9.2) predates this workflow.
The [signed rehearsal](https://github.com/johannhartmann/cubase-mcp/actions/runs/50816129448)
did not replace the published downloads.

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
Remove setup installations under **Settings → Apps → Installed apps → Cubase MCP**.
For the PowerShell installer in `CubaseMCP-windows-x64.zip`, use `.\install.ps1 -ProjectOnly`
to install and `.\install.ps1 -Uninstall` to remove it. See [updates and uninstallation](docs/windows.md#updates-and-uninstallation)
for the files and client entries that remain.

WAV rendering works without FFmpeg. For compressed previews and delivery checks, see
[FFmpeg on Windows](docs/windows.md#windows-audio-previews). The plug-in checks specific locations
or the absolute path in `CUBASE_MCP_FFMPEG`. Adding FFmpeg to the shell's PATH alone is insufficient.

### macOS installer package

`CubaseMCP-macos-arm64.pkg` from the [releases](https://github.com/johannhartmann/cubase-mcp/releases), signed
with a Developer ID and notarized: double-click it, macOS asks for an administrator. It installs for all users:

- `CubaseMCP.vst3` (the extension) to `/Library/Audio/Plug-Ins/VST3/`
- `cubase-mcp-stdio` (the optional bridge for stdio clients) and the license texts to
  `/Library/Application Support/cubase-mcp/`
- `Cubase MCP.app` (the optional menu bar companion, [docs/companion.md](docs/companion.md)) to `/Applications/`.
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

- **Connect installed assistants** (on by default; deselect it under **Customize**, choice `connect`): for the
  user who runs the installer, every supported assistant that is installed gets Cubase MCP, through its own
  command where it has one: Codex and the ChatGPT app (`codex mcp add`, also next to the Cubase MCP plugin, which
  in Codex brings only the skills), Antigravity and Gemini for Mac
  (`agy mcp add`), Gemini CLI and Claude Code (their `mcp add`), and Claude Desktop (the bridge, merged into
  `claude_desktop_config.json`; restart Claude Desktop once). It links the [Agent Skills](#agent-skills) into
  `~/.agents/skills` and `~/.claude/skills`, where no Cubase MCP plugin brings them already. An assistant that
  already has a `cubase-mcp` server or the plugin is left as it is. What it did is in the installer log
  (Window > Installer Log) and recorded in `~/Library/Application Support/cubase-mcp/installer-connections`; the
  uninstaller takes exactly that back. To run it again later, for example after installing another assistant:
  **Connect all** under Settings > Assistants in the menu bar app (it also offers a newly found assistant itself).

Installed over a per-user installation, it moves that user's extension (and, if you install it, the companion) to the Trash (Cubase would
otherwise load the extension twice) and turns `~/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio` into
a link to the installed bridge, so clients configured with either path keep working; settings stay.

**Update:** install the newer `.pkg`. **Go back:** install the earlier release's `.pkg`. **Uninstall** (needs an
administrator; quit Cubase first). It removes the connections the installer added for you, then the extension, the
bridge, the menu bar app and the package receipts; your settings stay:

```bash
sudo "/Library/Application Support/cubase-mcp/uninstall"
```

The packages up to 1.0.0 have no uninstaller; remove them by hand:

```bash
sudo rm -rf /Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3 "/Library/Application Support/cubase-mcp" "/Applications/Cubase MCP.app"
sudo pkgutil --forget io.github.johannhartmann.cubase-mcp
sudo pkgutil --forget io.github.johannhartmann.cubase-mcp.companion   # only if the companion was installed
```

### macOS per-user installation (`install.sh`)

```bash
curl -fsSL https://github.com/johannhartmann/cubase-mcp/releases/latest/download/install.sh | bash
```

(`… | bash -s -- --version TAG` for a prerelease, which `releases/latest` skips.) It checks the archive against
`SHA256SUMS` and installs the same parts for your user only: the extension to `~/Library/Audio/Plug-Ins/VST3/`,
the bridge to `~/Library/Application Support/cubase-mcp/bin/`, the companion to `~/Applications/`, the license
texts to `~/Library/Application Support/cubase-mcp/licenses/`. It refuses when the `.pkg` already installed
Cubase MCP for all users. The `FlowMCPBridge.vst3` of versions before 0.6.0 goes to the Trash. Options:

| Option | What it does |
|---|---|
| `--version vX.Y.Z` | Install that release instead of the latest |
| `--from FILE.zip` | Install a downloaded or built `CubaseMCP-macos-arm64.zip` |
| `--rollback` | Go back to the version it replaced (extension, bridge, and the companion with its MCP bundle); again: forward. If a step fails, the steps before it are undone and the message says what is installed |
| `--connect claude-code,codex,antigravity,gemini-cli` | Also add the server to these clients (one or more), through their own commands; an existing `cubase-mcp` entry is left alone. With the `.pkg` installed it only connects. With `--uninstall` it removes those entries |
| `--skills` | Also link the [Agent Skills](#agent-skills) into `~/.agents/skills` and, if you use Claude Code, `~/.claude/skills`. A skill of the same name that is not from here is left alone. With the `.pkg` installed it only links. Not needed with the plugin |
| `--uninstall` | Move what it installed to the Trash (`… \| bash -s -- --uninstall`) and remove the links to the skills; `access.json` and comparisons stay |

**Update:** run it again. The menu bar app says when Cubase still runs an older version, and Settings > Updates checks for a new one.

The server listens on `http://127.0.0.1:7720/mcp`; set `CUBASE_MCP_PORT` for the Cubase process to use another
port. If you unpack `CubaseMCP-macos-arm64.zip` by hand from a browser download and the release is not notarized,
macOS quarantines the plug-in and Cubase will not load it; install it with `install.sh --from` instead.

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

See [Windows development](docs/windows.md#build-and-test) for Ninja, packaging, optional FFmpeg
and the diagnostic plug-in. [Live tests](docs/windows.md#live-checks-with-cubase-16) use a new,
empty project at 120 BPM. Recording a take and writing project files require separate opt-in runs.

### macOS build

Needs CMake 3.25 or newer, Ninja and the Xcode Command Line Tools.

```bash
git clone --recurse-submodules https://github.com/johannhartmann/cubase-mcp.git && cd cubase-mcp
cmake -S . -B build -G Ninja && cmake --build build
```

This builds `build/VST3/Release/CubaseMCP.vst3`, `build/bin/Release/cubase-mcp-stdio`,
`build/bin/Release/cubase-mcp-testhost` and the tests that need no Cubase; `scripts/build_companion.sh build`
builds the menu bar companion. To install the build with the bridge and the companion, as a release would (Cubase
closed):

```bash
scripts/package_release.sh build && bash dist/install.sh --from dist/CubaseMCP-macos-arm64.zip
```

For a quick extension-only test while developing, `cp -R build/VST3/Release/CubaseMCP.vst3 ~/Library/Audio/Plug-Ins/VST3/`
is enough (stdio clients then need the bridge from `build/bin/Release/cubase-mcp-stdio`).

Releases are built by GitHub Actions from a version tag; see [docs/release.md](docs/release.md).

## Development

Build, tests with and without Cubase, scratch projects, the agent evaluation and how to change tools:
[CONTRIBUTING.md](CONTRIBUTING.md). How the pieces fit together: [docs/architecture.md](docs/architecture.md).
Cubase internals and the reverse-engineering tools: [docs/internals.md](docs/internals.md), [docs/re/](docs/re/).
The agent, listening and routing evaluations: [docs/evaluation.md](docs/evaluation.md).
The skills are in [.agents/skills/](.agents/skills/), where agents that work on this repository load them;
`scripts/build_plugin.py` makes the plugin from them.

## Troubleshooting

- **Connection refused / the endpoint does not answer:** open a project, check the extension in the right zone,
  then check the log for a conflict on port 7720. The macOS menu bar app's Settings > Troubleshooting has a
  read-only **Check connection** over HTTP and stdio.
- **Cubase MCP is missing in the right zone on Windows:** check for the entire `CubaseMCP.vst3` bundle in
  `%LOCALAPPDATA%\Programs\Common\VST3\`. Restart Cubase 16 after setup and open a project.
- **Cubase MCP is missing on macOS:** check that `CubaseMCP.vst3` is in
  `~/Library/Audio/Plug-Ins/VST3/` (or `/Library/…` after the `.pkg`), that Cubase does not run under Rosetta, and
  that a hand-unpacked zip is not quarantined (install it with `install.sh --from`). Restart Cubase after installing.
- **The assistant has no Cubase tools, has them twice, or misses one:** [docs/clients.md](docs/clients.md#when-it-does-not-work).
- **`not connected` / host not available:** the extension is not active in Cubase.
- **A call stops responding:** look for a modal Cubase dialog, including behind plug-in windows.
  Removing an edited effect can prompt for confirmation even if the tool received `discard: true`.
  Check the track and effect names before deciding whether to discard the settings.
- **The first render after loading an instrument is silent:** instruments such as Groove Agent load their samples in
  the background (drum kits about 15 s). The results say so; render again a little later.
- **What works with my Cubase build?** Ask the assistant for `diagnostics`: every feature is verified, untested or
  unavailable on the running build, with the reason ([docs/compatibility.md](docs/compatibility.md)). Attach that
  report to issues; it contains no project names, paths or musical content.
- **Log:** Windows writes to `%TEMP%\CubaseMCP.log` and macOS to `~/Library/Logs/CubaseMCP.log`.
  Check for project data and paths before sharing logs.
- **403 Forbidden:** the request came with a non-local `Host` or `Origin` header. The server only accepts local
  requests, so web pages cannot drive Cubase.

## Security

The server listens on 127.0.0.1 and rejects non-local web origins. Any local process can reach it.
By default, local clients have full editing access. Set the policy in `%LOCALAPPDATA%\cubase-mcp\access.json`
on Windows or `~/Library/Application Support/cubase-mcp/access.json` on macOS. Changes apply on the next
call. On macOS the menu bar app sets it under Settings > Permissions. Here is an example policy.

```json
{
  "paused": false,
  "default": "assist",
  "clients": {"claude-code": "full", "some-experiment": "observe", "old-script": "paused"},
  "keys": {"claude-code": "<64 hex digits; the companion makes them>"},
  "allow": ["run_command"]
}
```

| Mode | The client may |
|---|---|
| `paused` | nothing but `cubase_status` and `diagnostics` (a revoked client) |
| `observe` | read, render and analyze, play and stop, dry runs and revert plans; no changes |
| `assist` | changes that can be taken back (undo or restore); `run_command`, recording (`record`), `discard: true` and saving over the project's file (`save`) only if listed in `allow` |
| `full` | everything (the default without the file) |

Clients are matched by the start of their name (from `initialize` `clientInfo`, otherwise the HTTP User-Agent),
the longest match wins. A client chooses its name, so a name alone can only lower its rights below the default.
A mode above the default counts only with the client's key from `"keys"` (at least 16 characters): sent as the
header `X-Cubase-MCP-Key` (`claude mcp add ... --header "X-Cubase-MCP-Key: <key>"`, or `"headers"` in an HTTP
entry), or as `CUBASE_MCP_KEY` in the stdio bridge's environment (`"env"`). Without it the client gets the
default, and `cubase_status` says why (`access.unproven`). The menu bar app makes and copies keys (Settings > Permissions > Individual assistants).
This keeps a client that reaches Cubase only through MCP (an assistant steered by text it read) to its own mode;
a program that can read your files can read the key too.

<img src="docs/images/companion-permissions.png" width="420" alt="Settings > Permissions: pause, only listen, change with a way back (recommended) or everything, the extras and each assistant">

`"paused": true` stops every client, cancels a render that is running (Cubase removes the
partial file) and stops delivering events. A file that is not valid JSON lets clients only read. Events
([docs/events.md](docs/events.md)) tell every client that is not paused what you and other clients did in the open
project, with track and client names. `CUBASE_MCP_ACCESS=observe` (etc.) sets the default for headless setups.
The debug tools that can call arbitrary code in Cubase are off by default and need the mode `full`
([docs/internals.md](docs/internals.md#8-debug-tools)).

## License

Apache License 2.0, see [LICENSE](LICENSE) and [NOTICE](NOTICE).

Cubase and VST are trademarks of Steinberg Media Technologies GmbH. This project is not affiliated with or
endorsed by Steinberg or Yamaha.
