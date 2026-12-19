# cubase-mcp

An [MCP](https://modelcontextprotocol.io) server that runs **inside Cubase 16** and lets an AI assistant edit
the open project live: read and write MIDI notes, create and rename tracks, mix, insert or cut out sections, render
a range to listen to it, and take back what got worse. It is built for an iterative loop:

> edit a section → render it and listen → change it → take back what got worse

Changes appear in Cubase's editors immediately. Every result of a change says how to take it back (`recovery`).

## Quick start

**Requirements:** Cubase 16 on macOS 15 or later, on a Mac with Apple silicon, with Cubase running natively
(not "Open using Rosetta": the extension is arm64 only). Tested with Cubase Pro, Artist and Elements; in Artist and
Elements everything but Expression Maps works, within the edition's limits (Elements: 8 insert slots, 48 audio
tracks ...), which `cubase_status` reports ([Cubase editions](docs/compatibility.md#cubase-editions)).

1. **Install.** Quit Cubase, download `CubaseMCP-macos-arm64.pkg` from the
   [latest release](https://github.com/johannhartmann/cubase-mcp/releases/latest) and double-click it. The
   installer is signed and notarized by Apple; it asks for an administrator and installs for all users (details,
   update, uninstall: [Install, update, uninstall](#install-update-uninstall)).
   *Without admin rights* or from a terminal, the per-user installer does the same for your user only:
   `curl -fsSL https://github.com/johannhartmann/cubase-mcp/releases/latest/download/install.sh | bash`
   (append `-s -- --connect claude-code,codex --skills` to also connect Claude Code and Codex and add the skills).

   > **Before the first release** these links do not work yet: build from a checkout
   > ([Build from source](#build-from-source)) and install that build with
   > `bash dist/install.sh --from dist/CubaseMCP-macos-arm64.zip`.
2. **Activate.** Start Cubase, open the right zone and switch **Cubase MCP** on among the Project Plug-ins. Cubase
   loads it at every start from then on.
3. **Check that it runs.** One read-only call (it changes nothing; the answer contains `"running_in_cubase": true`):
   ```bash
   curl -s http://127.0.0.1:7720/mcp -H 'Content-Type: application/json' -H 'Accept: application/json, text/event-stream' \
     -d '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"cubase_status","arguments":{}}}'
   ```
4. **Connect your assistant**: for Claude Code, Codex, ChatGPT, Antigravity and Gemini CLI one plugin brings the
   connection and the skills; any other client takes the MCP endpoint `http://127.0.0.1:7720/mcp`
   ([Connect a client](#connect-a-client)). Then ask, read-only: *"Which project is open and what sections does it contain? Leave it unchanged."*
5. **Try an edit you can hear** ([First things to try](#first-things-to-try)).

<img src="docs/images/companion-setup.png" width="380" alt="The companion's setup page: five steps, each checked"> <img src="docs/images/companion-listen.png" width="380" alt="The Listen page: A rendered, changes arrived, render B">

```mermaid
flowchart LR
    A["MCP client<br/>(assistant)"] -- "Streamable HTTP<br/>127.0.0.1:7720/mcp" --> E
    A2["stdio client"] -- stdio --> B["cubase-mcp-stdio<br/>(bridge)"] -- HTTP --> E
    C["Cubase MCP.app<br/>(optional companion)"] -- HTTP --> E
    subgraph Cubase["Cubase 16 process"]
        E["CubaseMCP.vst3<br/>(extension, MCP server)"] --> P["open project:<br/>tracks, notes, mixer, renders"]
    end
```

cubase-mcp is a VST3 plug-in that Cubase loads as an extension. It drives Cubase's own internal project and edit
interfaces, worked out by reverse engineering ([docs/internals.md](docs/internals.md)). It does not script the UI,
needs no MIDI Remote scripts and opens no dialogs.

> **Status:** Tested with Cubase Pro 16.0.5 on macOS (Apple silicon). The internal interfaces are undocumented and
> may change with any Cubase update. Save your project before you let an agent loose on it. The internals are not
> pinned to that build: cubase-mcp recognizes the code it needs at run time and follows methods that moved; only
> what cannot be found unambiguously is refused. `cubase_status` shows how each was found
> ([docs/robustness.md](docs/robustness.md)); `diagnostics` shows per feature whether it is verified on the running
> build ([docs/compatibility.md](docs/compatibility.md)).

## Connect a client

The extension is an ordinary MCP server (Streamable HTTP, no login) at `http://127.0.0.1:7720/mcp`. Cubase must be
running with the extension active. With the server alone an assistant has the tools; the 25
[Agent Skills](#agent-skills) teach it how to work with them by ear. The plugin
([cubase-mcp-plugin](https://github.com/johannhartmann/cubase-mcp-plugin)) brings both. Install the extension first
([Quick start](#quick-start)); no client needs a checkout of this repository.

**Claude Code**

```bash
claude plugin marketplace add johannhartmann/cubase-mcp-plugin
claude plugin install cubase-mcp@cubase-mcp
```

**Codex** (the same plugin then works in the ChatGPT desktop app, which shares Codex's configuration)

```bash
codex plugin marketplace add johannhartmann/cubase-mcp-plugin
codex plugin add cubase-mcp@cubase-mcp
```

**Antigravity** (app and CLI)

```bash
agy plugin install https://github.com/johannhartmann/cubase-mcp-plugin
```

**Gemini CLI**

```bash
gemini extensions install https://github.com/johannhartmann/cubase-mcp-plugin
```

**Claude Desktop**: open `cubase-mcp.mcpb` from the release, or press Install in Claude Desktop in the companion app
(Connect); that is the server. Its chat ignores local servers in plugins but loads their skills: add the marketplace
`johannhartmann/cubase-mcp-plugin` in its plugin settings for those.

**Gemini for Mac** (the desktop app): in its settings, Custom Apps > Local MCP > Add custom app, enter
`http://127.0.0.1:7720/mcp` as the command. Or let the Antigravity CLI inside the app write the entry; both read the
same file, `~/.gemini/config/mcp_config.json`:

```bash
/Applications/Gemini.app/Contents/Helpers/agy mcp add --type http cubase-mcp http://127.0.0.1:7720/mcp
```

Gemini uses local servers in Task mode, or in a new chat when you mention the server with @. For the skills, add the
folder `/Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3/Contents/Resources/skills` (with `~` in front after `install.sh`)
under Skills Folders; ⌘⇧G in the dialog takes the path.

**Assistants in a browser or on a phone** (gemini.google.com, chatgpt.com, claude.ai) cannot be connected: they reach
only servers on the internet, and this one listens on your own Mac only.

Tested with Claude Code 2.1, the Codex CLI 0.179 that comes with the ChatGPT app, and the Antigravity CLI 1.5 that
comes with Gemini for Mac: installing adds the server and all skills. The steps inside Gemini for Mac come from its
version 1.159 and have not been tried end to end; Gemini CLI follows its documentation.

**Only the server, without the plugin:**

```bash
claude mcp add --scope user --transport http cubase-mcp http://127.0.0.1:7720/mcp    # Claude Code
codex mcp add cubase-mcp --url http://127.0.0.1:7720/mcp                             # Codex, ChatGPT
agy mcp add --type http cubase-mcp http://127.0.0.1:7720/mcp                         # Antigravity, Gemini for Mac
gemini mcp add --transport http --scope user cubase-mcp http://127.0.0.1:7720/mcp    # Gemini CLI
```

The installer can run these for you: `install.sh --connect claude-code,codex,antigravity,gemini-cli` (also after the
`.pkg`, then it only connects; see [Install, update, uninstall](#per-user-without-admin-rights-installsh)). Use
either this or the plugin, or the tools show up twice.

In other clients, add a server with that URL. A configuration in the common `mcpServers` style (the key names,
such as `type` and `url`, differ between clients; see your client's documentation):

```json
{
  "mcpServers": {
    "cubase-mcp": { "type": "http", "url": "http://127.0.0.1:7720/mcp" }
  }
}
```

**Optional: the stdio bridge**, only for clients that start local servers as a process and cannot connect to a
URL. `cubase-mcp-stdio` forwards every message unchanged to the same endpoint, including progress and
cancellation. `install.sh` puts it in `~/Library/Application Support/cubase-mcp/bin/`, the `.pkg` in
`/Library/Application Support/cubase-mcp/bin/` (and links the per-user path to it). Use the full path; `~` is not
expanded in JSON:

```json
{
  "mcpServers": {
    "cubase-mcp": {
      "command": "/Users/YOU/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio"
    }
  }
}
```

The bridge takes `--port N` (default: `CUBASE_MCP_PORT` or 7720) and `--version`. When Cubase is not running it
starts anyway with an empty tool list and announces the tools as soon as the extension is reachable. Claude Desktop
can also install it from `cubase-mcp.mcpb` (from the release, or `dist/` after `package_release.sh`).

**Optional: the companion app** (**Cubase MCP** > Connect) shows these commands to copy, sets up Claude Desktop and
tests both transports; it adds nothing a client needs.

### Agent Skills

The 25 skills are workflows in the [Agent Skills](https://agentskills.io) format: render, hear, compare, change,
revert. Which skill is for what: [docs/skills.md](docs/skills.md). There are three ways to get them; use one:

- **The plugin** (above).
- **The installer**, for every client that reads `~/.agents/skills` (Codex, Antigravity, Gemini CLI and others), and
  for Claude Code (`~/.claude/skills`). It links the skills of the installed extension, so they change with its
  updates; `--uninstall` removes the links:
  ```bash
  curl -fsSL https://github.com/johannhartmann/cubase-mcp/releases/latest/download/install.sh | bash -s -- --skills
  ```
- **From the server itself**, for clients that support MCP's
  [Skills extension](https://modelcontextprotocol.io/seps/2640-skills-extension): nothing to install, they always
  match the running version.

## First things to try

In a new empty project, the companion's Listen > **Demo song…** builds a 16-bar song in A minor with stock
instruments ([docs/companion.md](docs/companion.md#the-demo-song)). Then:

- *"Lower Demo Keys velocities by 25 in the chorus only."* Choose the Chorus range, Render A before and Render B
  after: from bar 9 the chords are softer, intro and verse are unchanged. **Check Demo Keys** confirms the 24 chorus
  chord notes at velocity 60 instead of 85; after **Revert to A…** the same check shows 85 again. If A is silent,
  an instrument is still loading its samples: wait a few seconds and render A again.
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
| `add_track`, `update_track` | Add (MIDI, instrument, audio, folder, group or FX channel), rename, move into folders, delete tracks or switch their Track Version |
| `get_mixer`, `set_mixer` | Volume, pan, mute, solo and output routing (to groups or buses) of tracks and groups, audible right away |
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
| `create_part`, `edit_arrangement` | Create empty (named) MIDI parts; move, copy, duplicate, split or delete MIDI parts and audio events |
| `update_events` | Rename and trim parts and audio events; mute; volume, fade-in/out, pitch (transpose, fine-tune) and realtime time stretch of audio events |
| `set_tempo`, `set_time_signature` | Tempo of the song or a section (also ramps); time signature changes |
| `get_channel_strip`, `set_channel_eq`, `set_channel_strip` | Channel EQ, gate, compressor, saturation, limiter |
| `import_audio` | New audio track with WAV/AIFF files at given positions |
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

### The installer package (recommended)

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

Installed over a per-user installation, it moves that user's extension (and, if you install it, the companion) to the Trash (Cubase would
otherwise load the extension twice) and turns `~/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio` into
a link to the installed bridge, so clients configured with either path keep working; settings stay.

**Update:** install the newer `.pkg`. **Go back:** install the earlier release's `.pkg`. **Uninstall** (needs an
administrator):

```bash
sudo rm -rf /Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3 "/Library/Application Support/cubase-mcp" "/Applications/Cubase MCP.app"
sudo pkgutil --forget io.github.johannhartmann.cubase-mcp
sudo pkgutil --forget io.github.johannhartmann.cubase-mcp.companion   # only if the companion was installed
```

### Per user, without admin rights (`install.sh`)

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

**Update:** run it again. The companion's Updates page shows the installed, loaded and latest versions.

The server listens on `http://127.0.0.1:7720/mcp`; set `CUBASE_MCP_PORT` for the Cubase process to use another
port. If you unpack `CubaseMCP-macos-arm64.zip` by hand from a browser download and the release is not notarized,
macOS quarantines the plug-in and Cubase will not load it; install it with `install.sh --from` instead.

## Build from source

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
The agent and listening evaluations: [docs/evaluation.md](docs/evaluation.md).
The skills are in [.agents/skills/](.agents/skills/), where agents that work on this repository load them;
`scripts/build_plugin.py` makes the plugin from them.

## Troubleshooting

- **Connection refused / the endpoint does not answer:** Cubase is not running, the extension is not switched on
  in the right zone, or another process uses port 7720 (see the log). The companion's Overview has a read-only
  **Test connection** over HTTP and stdio.
- **Cubase MCP is not listed among the Project Plug-ins:** check that `CubaseMCP.vst3` is in
  `~/Library/Audio/Plug-Ins/VST3/` (or `/Library/…` after the `.pkg`), that Cubase does not run under Rosetta, and
  that a hand-unpacked zip is not quarantined (install it with `install.sh --from`). Restart Cubase after installing.
- **`not connected` / host not available:** the extension is not active in Cubase.
- **Calls hang or fail while Cubase shows a dialog:** a modal dialog in Cubase (an error message, a command that
  opens a dialog) blocks its main thread, and every tool waits for it. Close the dialog. Commands run with
  `run_command` that open a dialog block until you close it.
- **The first render after loading an instrument is silent:** instruments such as Groove Agent load their samples in
  the background (drum kits about 15 s). The results say so; render again a little later.
- **What works with my Cubase build?** Ask the assistant for `diagnostics`: every feature is verified, untested or
  unavailable on the running build, with the reason ([docs/compatibility.md](docs/compatibility.md)). Attach that
  report to issues; it contains no project names, paths or musical content.
- **Log:** `~/Library/Logs/CubaseMCP.log` (requests, tool calls, errors; at 10 MB it moves to `CubaseMCP.log.1`).
- **403 Forbidden:** the request came with a non-local `Host` or `Origin` header. The server only accepts local
  requests, so web pages cannot drive Cubase.

## Security

The server listens on 127.0.0.1 only and rejects requests from web pages, also from web apps on this Mac
(DNS-rebinding protection). It has no authentication: any local process can reach it. What a client may do is
your decision, in `~/Library/Application Support/cubase-mcp/access.json` (no tool writes this file or its folder;
changes apply to the next call without a restart; the companion's Access page edits it):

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
| `assist` | changes that can be taken back (undo or restore); `run_command`, recording and `discard: true` only if listed in `allow` |
| `full` | everything (the default without the file) |

Clients are matched by the start of their name (from `initialize` `clientInfo`, otherwise the HTTP User-Agent),
the longest match wins. A client chooses its name, so a name alone can only lower its rights below the default.
A mode above the default counts only with the client's key from `"keys"` (at least 16 characters): sent as the
header `X-Cubase-MCP-Key` (`claude mcp add ... --header "X-Cubase-MCP-Key: <key>"`, or `"headers"` in an HTTP
entry), or as `CUBASE_MCP_KEY` in the stdio bridge's environment (`"env"`). Without it the client gets the
default, and `cubase_status` says why (`access.unproven`). The companion's Access page makes and copies keys.
This keeps a client that reaches Cubase only through MCP (an assistant steered by text it read) to its own mode;
a program that can read your files can read the key too.

<img src="docs/images/companion-access.png" width="380" alt="The companion's Access page: pause, default mode, consents in Assist and a mode per assistant">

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
