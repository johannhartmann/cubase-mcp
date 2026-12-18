# cubase-mcp

An [MCP](https://modelcontextprotocol.io) server that runs **inside Cubase Pro 16** and edits the open project
live: read and write MIDI notes, create and rename tracks, insert or cut out sections, render a range to an
audio file to listen to it, and undo. It is built for an iterative loop:

> edit a section → render it and listen → change it → take back what got worse

Changes appear in Cubase's editors immediately. Every result of a change says how to take it back
(`recovery`):

| What changed | How it comes back |
|---|---|
| Notes, controllers, parts, tracks, arrangement, tempo, time signature, markers, automation | Cubase undo steps; the result counts them (`undo_steps`; `write_notes` that creates a part takes 2) |
| Volume, pan, mute, solo, routing, sends, channel EQ, strip modules, plug-in parameters, bypass, locators | Not in Cubase's undo history: the result holds the exact call that puts the old values back |
| Replacing or removing a plug-in, a strip module or an instrument | Its settings are lost for good: refused unless the call says `discard: true` |
| `run_command` | Depends on the Cubase command: reported as unknown |

Changes are grouped into change sets: `begin_changes` / `end_changes` give a request like "make the chorus
punchier" a name, and every call outside a named set is a set of its own. `list_changes` shows what was changed,
by which client, with what recovery. `revert_changes` shows a plan first and takes a set back in one of two ways:
Cubase's undo, only when every undo step from the set's first one on is the set's own (no hand edit and no other
client's change in between; it compares the project's content, never undoes a guessed number of steps), or
selectively: mixer values are restored only where nobody changed them since, and the notes, parts and tracks the
set created are deleted. A selective revert can be partial (the result says what it could not take back), and it
does not yet tell a note the set created from one you edited afterwards: such a note is deleted too, as is a track
the set created that you have since filled (issue #23). Read the plan before confirming.

## Quick start

Cubase Pro 16 on a Mac with Apple silicon (checked builds: [docs/compatibility.md](docs/compatibility.md)).

> **Availability:** no public release has been published yet: the
> [releases page](https://github.com/johannhartmann/cubase-mcp/releases) is empty, so the `releases/latest` links
> below do not work yet. Until there is a release, install from a clean checkout as described here; this is the
> path `tests/installer_test.sh` exercises.

1. Build and package (Xcode Command Line Tools, CMake 3.25 or newer, Ninja):
   ```bash
   git clone --recurse-submodules https://github.com/johannhartmann/cubase-mcp.git && cd cubase-mcp
   cmake -S . -B build -G Ninja && cmake --build build
   scripts/build_companion.sh build   # optional: the menu bar companion
   scripts/package_release.sh build   # dist/: zip, MCP bundle, install.sh, SHA256SUMS (ad-hoc signed)
   ```
2. With Cubase closed, install for your user (no admin rights): `bash dist/install.sh --from dist/CubaseMCP-macos-arm64.zip`.
   It checks the archive against `dist/SHA256SUMS` and installs the extension, the stdio bridge, the companion (if
   you built it) and the license texts ([Install](#install)).
3. Start Cubase, open the right zone and switch **Cubase MCP** on among the Project Plug-ins, once.
4. Check it with one read-only call (it changes nothing; the answer contains `"running_in_cubase": true`):
   ```bash
   curl -s http://127.0.0.1:7720/mcp -H 'Content-Type: application/json' -H 'Accept: application/json, text/event-stream' \
     -d '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"cubase_status","arguments":{}}}'
   ```
5. Connect your assistant: **Cubase MCP** (the menu bar app) > Connect, or
   `claude mcp add --scope user --transport http cubase-mcp http://127.0.0.1:7720/mcp`. Then ask it, read-only:
   *"Which project is open and what sections does it contain? Leave it unchanged."* The companion's Setup page
   checks the step off once an assistant has answered; no change is needed for that.
6. Try an edit you can hear and measure: in a new empty project, Listen > **Demo song…** builds a 16-bar song with
   stock instruments. Choose the Chorus range, Render A, then ask *"Lower Demo Keys velocities by 25 in the chorus
   only."* Render B: from bar 9 the chords are softer, intro and verse are unchanged. **Check Demo Keys** confirms
   the 24 chorus chord notes at velocity 60 instead of 85; after **Revert to A…** the same check shows 85 again. If
   A is silent, an instrument is still loading: check it in Cubase and Render A again. For timing, ask *"Dry run
   first: let Demo Bass follow the groove of Demo Drums in the chorus. Show the timing moves, change nothing yet."*:
   the chorus hi-hats are swung, so the dry run moves the bass off-beats about 80 ticks later
   ([docs/companion.md](docs/companion.md)).

Once a release is published, step 1 and 2 become
`curl -fsSL https://github.com/johannhartmann/cubase-mcp/releases/latest/download/install.sh | bash`, or the signed
`CubaseMCP-macos-arm64.pkg` from the release when it has one. `releases/latest` skips prereleases: for a prerelease
use its tag, `curl -fsSL https://github.com/johannhartmann/cubase-mcp/releases/download/TAG/install.sh | bash -s -- --version TAG`.

<img src="docs/images/companion-setup.png" width="380" alt="The companion's setup page: five steps, each checked"> <img src="docs/images/companion-listen.png" width="380" alt="The Listen page: A rendered, changes arrived, render B">

cubase-mcp is a VST3 plug-in that Cubase loads as an extension. It drives Cubase's own internal project and
edit interfaces, worked out by reverse engineering ([docs/internals.md](docs/internals.md)). It does not script
the UI, needs no MIDI Remote scripts and opens no dialogs.

> **Status:** Tested with Cubase Pro 16.0.5 on macOS (Apple Silicon). The internal interfaces are
> undocumented and may change with any Cubase update. Save your project before you let an agent loose on it.
> The internals are not pinned to that build: cubase-mcp recognizes the code it needs at run time and follows
> methods that moved; only what cannot be found unambiguously is refused. `cubase_status` shows how each was
> found ([docs/robustness.md](docs/robustness.md)); `diagnostics` shows per feature whether it is verified on the
> running build ([docs/compatibility.md](docs/compatibility.md)).

## What it can do

| Tool | What it does |
|---|---|
| `project_summary` | A short, bounded summary of a large project: length, tempo and meter changes, key (if the project has a key track), sections, tracks with content, selection, the section the user is in |
| `project_overview` | Tempo map, time signatures, all tracks with their parts |
| `analyze_harmony` | Chords (with inversions, confidence and alternatives) and key (candidates, ambiguity, modulations) estimated from the notes, apart from what the chord track says |
| `analyze_timing`, `transfer_groove` | How a MIDI or audio track sits against the grid (offsets, swing, velocity per grid step), and moving notes onto another track's groove with a strength |
| `get_selection` | The parts, audio events and MIDI notes selected in Cubase, and the locators, so "these notes" can be edited by id |
| `get_notes` | Notes of a track, optionally in a range: pitch, position, length, velocity |
| `write_notes` | Write notes; `replace` rewrites a section; creates or extends parts as needed |
| `edit_notes` | Change pitch, velocity, position or length of notes; delete notes |
| `get_controllers`, `write_controllers` | MIDI CC, pitchbend and aftertouch of a track |
| `quantize_notes`, `humanize_notes` | Quantize (with strength and swing) or humanize notes in a range, or exactly the selected notes |
| `quantize_audio` | Tighten an audio track: find the attacks in what it plays, slice its audio events there and move the slices to a grid (or only report the timing) |
| `add_track`, `update_track` | Add (MIDI, instrument, audio, folder, group or FX channel), rename, move into folders or delete tracks |
| `get_mixer`, `set_mixer` | Volume, pan, mute, solo and output routing (to groups or buses) of tracks and groups, audible right away |
| `list_plugins`, `get_inserts`, `set_insert`, `set_instrument` | Insert effects and instruments: load, bypass, remove |
| `list_presets`, `load_preset` | Browse the MediaBay's instrument and effect presets (factory content and your own); load a sound onto an instrument track or an effect setting into an insert slot |
| `get_plugin_params`, `set_plugin_params` | Read and set plug-in parameters (values or text such as `-12` dB or `On`) |
| `get_sends`, `set_send` | Sends to group/FX channels: destination, level, pre/post, on/off |
| `set_sidechain` | Feed a compressor's or gate's side-chain (insert or channel-strip module) from other tracks, e.g. kick ducks bass |
| `get_automation`, `write_automation` | Read and write volume, pan and mute automation (read switched on) |
| `get_markers`, `write_markers` | Markers and cycle markers (song sections) |
| `edit_time` | Insert time, cut a section out, or clear it, across all tracks |
| `create_part`, `edit_arrangement` | Create empty (named) MIDI parts; move, copy, duplicate, split or delete MIDI parts and audio events |
| `update_events` | Rename and trim parts and audio events; mute; volume, fade-in/out, pitch (transpose, fine-tune) and realtime time stretch of audio events |
| `set_tempo`, `set_time_signature` | Tempo of the song or a section; time signature changes |
| `get_channel_strip`, `set_channel_eq`, `set_channel_strip` | Channel EQ, gate, compressor, saturation, limiter |
| `import_audio` | New audio track with WAV/AIFF files at given positions |
| `export_mix` | Render a range of the mix (or of some tracks: a stem) to a file to listen to |
| `map_project_time` | Many times (onsets, releases from a recording) to bars and beats against the tempo map, ramps included |
| `render_contexts` | The same passage as full mix, solo and mix-minus views, sample-aligned, ready to preview |
| `analyze_audio` | Render and measure a range: loudness (LUFS, range), true peak, RMS, frequency bands, stereo image, per-bar timeline; A/B comparison with an earlier render |
| `compare_tracks` | Render each of several tracks alone and compare them per frequency band: who leads which band, where tracks mask each other |
| `compare_reference` | A section of the mix against an excerpt of a reference recording: raw loudness and peaks, then tonal balance, dynamics and stereo with the level difference taken out |
| `locators`, `transport` | Locators; play/stop/record/cycle; read and move the project cursor |
| `get_chords_and_keys` | Chord track and key signature events |
| `undo` | Undo or redo edit steps |
| `begin_changes`, `end_changes`, `list_changes`, `revert_changes` | Name a group of changes, see what was changed by whom, take a group back while keeping later edits |
| `get_events`, `wait_for_event` | What happened in Cubase since a cursor (the user's edits and mixer moves, playback started or stopped, another project, a new selection, a finished render); wait for the next such event |
| `run_command`, `list_commands` | Any Cubase command from the Key Commands catalogue (quantize, split, …) |

Full reference with all parameters: [docs/tools.md](docs/tools.md).
Listening workflows as Agent Skills (agentskills.io), for any agent client that loads them: [docs/skills.md](docs/skills.md).

Positions are bars (`9`, `9.5`), `"bar.beat.sixteenth.tick"` (`"5.3.1.0"`) or seconds (`"12.5s"`); note starts
and lengths are beats; pitches are MIDI numbers or names (C3 = 60). Example `write_notes` call:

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

## Requirements

- Cubase Pro 16 on macOS 15 (Sequoia) or later, the macOS versions Cubase 16 itself supports
- A Mac with Apple Silicon, with Cubase running natively (not "Open using Rosetta": the extension is arm64 only)

## Install

No public release has been published yet. Until then, build the release files yourself and install them with the
same installer ([Quick start](#quick-start), steps 1 and 2):

```bash
bash dist/install.sh --from dist/CubaseMCP-macos-arm64.zip
```

Once a release is published, the installer downloads it instead (`--version TAG` for a prerelease, which
`releases/latest` skips):

```bash
curl -fsSL https://github.com/johannhartmann/cubase-mcp/releases/latest/download/install.sh | bash
```

The installer checks the archive against `SHA256SUMS` and installs for the current user, without admin rights:

- `CubaseMCP.vst3` (the extension) to `~/Library/Audio/Plug-Ins/VST3/`
- `cubase-mcp-stdio` (the bridge for stdio clients) to `~/Library/Application Support/cubase-mcp/bin/`
- `Cubase MCP.app` (the optional menu bar companion, [docs/companion.md](docs/companion.md)) to `~/Applications/`
- the license texts (the project's and those of JSON for Modern C++ and the VST 3 SDK) to
  `~/Library/Application Support/cubase-mcp/licenses/`

The signed `.pkg`, when a release has one, installs for all users instead (double-click it; macOS asks for an
administrator): the extension to `/Library/Audio/Plug-Ins/VST3/`, the bridge and the license texts to
`/Library/Application Support/cubase-mcp/`, the companion to `/Applications/`. The companion finds the bridge of
either installation. Installed over a per-user installation, it moves that user's extension and companion to the
Trash (Cubase would otherwise load the extension twice) and turns
`~/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio` into a link to the installed bridge, so clients
configured with either path keep working; settings stay. To go back to an earlier version, install that release's
`.pkg`. To uninstall it (needs an administrator):

```bash
sudo rm -rf /Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3 "/Library/Application Support/cubase-mcp" "/Applications/Cubase MCP.app"
sudo pkgutil --forget io.github.johannhartmann.cubase-mcp
```

It replaces nothing while Cubase runs (quit Cubase first), and refuses when the `.pkg` already installed Cubase MCP
for all users. The version it replaces (extension, bridge, and the companion with its MCP bundle) is kept for
`--rollback` (again: forward); if a step of the rollback fails, the steps before it are undone and the message says
what is installed. The `FlowMCPBridge.vst3` of versions before 0.6.0 goes to the Trash. Options: `--version v1.0.0` for a specific release,
`--from CubaseMCP-macos-arm64.zip` for a downloaded archive, `--rollback`, `--uninstall` (`… | bash -s -- --uninstall`).

Then start (or restart) Cubase, open the right zone and activate **Cubase MCP** as an extension (it is listed among
the project plug-ins). Cubase loads it at every start from then on. The server listens on
`http://127.0.0.1:7720/mcp`; set `CUBASE_MCP_PORT` for the Cubase process to use another port.

All release files are on the [releases page](https://github.com/johannhartmann/cubase-mcp/releases). If you unpack
`CubaseMCP-macos-arm64.zip` by hand from a browser download and the release is not notarized, macOS quarantines the
plug-in and Cubase will not load it; install it with `install.sh --from` instead.

## Connect a client

**Claude Code** (and any client with Streamable HTTP):

```bash
claude mcp add --scope user --transport http cubase-mcp http://127.0.0.1:7720/mcp
```

**Claude Desktop** starts local servers as processes. Install `cubase-mcp.mcpb` from the releases page (open it, Claude
Desktop asks to install), or add the bridge to `~/Library/Application Support/Claude/claude_desktop_config.json`:

```json
{
  "mcpServers": {
    "cubase-mcp": {
      "command": "/Users/YOU/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio"
    }
  }
}
```

The bridge forwards every message to the extension and passes progress and cancellation through. When Cubase is not
running it starts anyway with an empty tool list and announces the tools as soon as the extension is reachable.

### Protocol

The endpoint speaks MCP's Streamable HTTP transport in both protocol eras: the stateless revision 2026-07-28
(`server/discover`, version and standard headers per request) and the `initialize` handshake of 2024-11-05 to
2025-11-25. Renders (`export_mix`, `analyze_audio`, `compare_tracks`, `quantize_audio`) report progress when the
request carries a progress token (the answer then becomes an SSE stream of `notifications/progress`, ending with the
result), and they can be cancelled: in 2026-07-28 by closing the response stream, before that by
`notifications/cancelled`. A cancelled render stops in Cubase within about a second and leaves no file behind. Cubase has to be running with the
extension active; `cubase_status` reports whether the extension is connected.

### Events

The assistant learns what you did in Cubase between its calls: every tool result says when you edited the project
by hand (which tracks, and which of its change sets that may affect), moved a fader, a mute or solo button, an insert, a send, the channel EQ or a channel strip module,
started or stopped playback, opened another project or selected something else. `wait_for_event` lets it wait for your next edit or selection. Clients that support the MCP Events extension
(SEP-3415) can subscribe instead; in Claude Code (beta) start it with `CLAUDE_CODE_EXPERIMENTAL_MCP_EVENTS=1` and
ask Claude to subscribe to `project.edited` by the user. Details and limits: [docs/events.md](docs/events.md).

## Build from source

Needs CMake 3.25 or newer, Ninja and the Xcode Command Line Tools.

```bash
git clone --recurse-submodules https://github.com/johannhartmann/cubase-mcp.git
```

```bash
cd cubase-mcp
```

```bash
cmake -S . -B build -G Ninja
```

```bash
cmake --build build
```

This builds `build/VST3/Release/CubaseMCP.vst3`, `build/bin/Release/cubase-mcp-stdio`,
`build/bin/Release/cubase-mcp-testhost` and the tests that need no Cubase; `scripts/build_companion.sh` builds the
menu bar companion. To install the build with the bridge and the companion, as a release would (Cubase closed):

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

## Troubleshooting

- **What works with my Cubase build?** Ask the assistant for `diagnostics`: every feature is verified, untested or
  unavailable on the running build, with the reason ([docs/compatibility.md](docs/compatibility.md)). Attach that
  report to issues; it contains no project names, paths or musical content.
- **Log:** `~/Library/Logs/CubaseMCP.log` (requests, tool calls, errors; at 10 MB it moves to `CubaseMCP.log.1`).
- **`not connected` / host not available:** the extension is not active in Cubase.
- **Connection refused:** Cubase is not running, the extension is not loaded, or another process uses port 7720
  (see the log).
- **403 Forbidden:** the request came with a non-local `Host` or `Origin` header. The server only accepts local
  requests, so web pages cannot drive Cubase.

## Security

The server listens on 127.0.0.1 only and rejects requests from web pages (DNS-rebinding protection). It has no
authentication: any local process can reach it. What a client may do is your decision, in
`~/Library/Application Support/cubase-mcp/access.json` (no tool writes this file, so a client cannot give itself
more rights; changes apply to the next call without a restart):

```json
{
  "paused": false,
  "default": "assist",
  "clients": {"claude-code": "full", "some-experiment": "observe", "old-script": "paused"},
  "allow": ["run_command"]
}
```

| Mode | The client may |
|---|---|
| `paused` | nothing but `cubase_status` and `diagnostics` (a revoked client) |
| `observe` | read, render and analyze, play and stop, dry runs and revert plans; no changes |
| `assist` | changes that can be taken back (undo or restore); `run_command`, recording and `discard: true` only if listed in `allow` |
| `full` | everything (the default without the file, as before 1.0) |

Clients are matched by the start of their name (from `initialize` `clientInfo`, otherwise the HTTP User-Agent),
the longest match wins. `"paused": true` stops every client and cancels a render that is running (Cubase removes
the partial file) and stops delivering events. A file that is not valid JSON lets clients only read. Events
([docs/events.md](docs/events.md)) tell every client that is not paused what you and other clients did in the open
project, with track and client names. `cubase_status` shows each client its
mode; `CUBASE_MCP_ACCESS=observe` (etc.) sets the default for headless setups. The debug tools that can call
arbitrary code in Cubase are off by default ([docs/internals.md](docs/internals.md#8-debug-tools)).

## License

Apache License 2.0, see [LICENSE](LICENSE) and [NOTICE](NOTICE).

Cubase and VST are trademarks of Steinberg Media Technologies GmbH. This project is not affiliated with or
endorsed by Steinberg or Yamaha.
