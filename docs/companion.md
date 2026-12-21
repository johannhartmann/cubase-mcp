# The menu bar companion

`Cubase MCP.app` is optional. MCP clients talk to the extension in Cubase directly; the app only helps you set it
up, decide what assistants may do, see what they did, listen to it and take it back. Quitting the app changes
nothing for connected clients. It talks to the extension through the same MCP endpoint as every client (as
"Cubase MCP companion") and never contacts anything else unless you press **Check for updates**.

`install.sh` puts it in `~/Applications`, the signed `.pkg` in `/Applications` (deselect it there under
**Customize** to install without it).

![Setup](images/companion-setup.png)

## Pages

| Page | What it does |
|---|---|
| Overview | Project, Cubase and extension versions, the endpoint, the latest change; **Test connection** (read-only: tools/list and `cubase_status` over HTTP and through the stdio bridge) |
| Setup | The five steps from installation to a connected assistant, each checked live. Shown on first launch until the extension answered once |
| Activity | Change sets, newest first: name, client, time, each change with its recovery kind and undo steps. **Revert this…** shows the plan first (`revert_changes` without `confirm`) |
| Listen | A/B comparison of an edit and the demo song (below) |
| Auditions | Blind auditions of several takes an assistant prepared with `audition_takes` (below) |
| Access | Pause, the default mode, consents in Assist, a mode per assistant (`access.json`, see the README, Security) |
| Connect | **Connect installed assistants** (the installer's step again, for assistants installed later: Codex and ChatGPT, Antigravity and Gemini for Mac, Gemini CLI, Claude Code, Claude Desktop, and the skills), install in Claude Desktop (the bundled `.mcpb`), add the bridge to Claude Desktop's configuration (other servers and settings are kept; an existing Cubase MCP entry is detected; a copy of the old file is kept as `claude_desktop_config.json.before-cubase-mcp`), the commands for Claude Code, Codex, Gemini for Mac, Antigravity and Gemini CLI (plugin or connection alone), HTTP and stdio configurations to copy, and a test of both transports |
| Updates | Installed and loaded versions, the version kept for rollback, the latest release and its notes on request, **Roll back** |

<img src="images/companion-overview.png" width="380" alt="The Overview page: project, Cubase and extension versions, the endpoint and Test connection"> <img src="images/companion-activity-dark.png" width="380" alt="The Activity page in dark mode: change sets with their recovery and Revert">

The app reads the state every 3 seconds (`cubase_status`, `list_changes`) and listens to the events
([events.md](events.md)): an assistant's change or your own edit in Cubase refreshes Activity and Listen at once.
Activity lists your recent edits in Cubase (notes, tracks, markers, tempo, faders, mute, solo, inserts, sends, EQ and strip modules) and marks each change
set you changed by hand since; a revert keeps those edits.

The menu bar symbol and the header show one of five states, always as text next to a symbol, never by color alone:
Cubase is not running, extension not active (Cubase runs, nothing answers), connection problem (with the reason),
no project open, ready. Every control has a VoiceOver label; the pages follow the system's light or dark appearance
and are reachable by keyboard (Tab, Return, Escape; ⌘R reconnects).

## Listening to an edit (A/B, Keep or Revert)

![Listen](images/companion-listen.png)

1. Enter a range (bars, `9.1.1.0`, or `marker:Chorus` … `marker:Chorus@end`; empty = the cycle marker "Chorus") and
   optionally tracks, then **Render A (before)**. The render is copied out of the render cache into
   `~/Library/Application Support/cubase-mcp/comparisons/<id>/`, so it stays while you compare.
2. Ask your assistant for the change. The comparison picks up every change set made in that project after A, by
   any client except the companion. The edits are applied in Cubase right away; the page says so.
3. **Render B (after)** renders the same range and tracks. More changes after B: the page asks to render B again.
4. Listen. A and B play at the same time from the same start, looped; **A**, **B** and **D** (B − A) switch what you
   hear without restarting or drifting. **Match loudness** turns the louder one down to the quieter one (never up,
   so it cannot clip); the files stay as they are. B − A is offered only when both have the same sample rate and
   length. Loudness, true peak, loudness range and stereo correlation are shown for both; a silent render is said
   to be silent instead of being matched.
5. **Keep B** leaves the project as it is. **Revert to A…** runs `revert_changes` for the change sets, newest first,
   and lists what was restored, undone, deleted, or left alone and why (a value you changed by hand since is a
   conflict and stays). **Save B as…** keeps a copy anywhere; **Delete comparison** moves the comparison's own files
   to the Trash.

A comparison survives a restart of the app (`record.json`). If the project is closed, its comparisons say so and
nothing is rendered or reverted for them; if B fails to render, the edits stay applied and can still be reverted.

Checked against Cubase by `companion-live-test` (see CONTRIBUTING): the chorus of the demo song, a MIDI velocity
edit and a channel EQ change by another client, A/B, revert, and a render after the revert that matches A within
the render-to-render difference of the instruments (Groove Agent and HALion vary by about 0.2 dB between two
renders of the same chorus), with the velocities and the EQ band exactly as before.

## Blind auditions of several takes

Ask your assistant to compare takes blind, for example "make three variations of the bass in the chorus and let me
pick one blind". It renders them and prepares an audition with `audition_takes`; the extension binds each take to
its exact render (file and revision), matches the levels and shuffles the takes once, and keeps the audition in
`~/Library/Application Support/cubase-mcp/auditions.json`. The **Auditions** page shows the newest audition that
waits for your pick (older ones in the menu).

1. **Play**. All takes play at the same time from the same position, looped, like A and B on Listen; **A**, **B**,
   **C** … (or 1, 2, 3 …, ← and →) switch what you hear without a gap and without losing the position. **Match
   loudness** plays each take at the gain the extension matched: the louder ones turned down to the quietest, never
   up, so nothing clips that did not; the files stay as they are.
2. **Loop** a passage: **Loop start** (I) and **Loop end** (O) at the playhead, **Whole passage** (L). Click the bar to
   move the playhead. The loop is never longer than the shortest take.
3. While the audition is blind the page shows only letters: no names, metrics or waveforms. A missing or silent
   take, takes of different lengths and a take re-rendered since the audition was prepared (not played: it is not
   the audio that was measured) are explained.
4. **Pick** the take you hear, optionally with a ranking (best first, e.g. `B C A`) and notes. The pick is written to
   `~/Library/Application Support/cubase-mcp/audition-choices/<id>.json`, and the companion asks Cubase MCP to check
   it at once (`audition_takes status`). Only once the extension has accepted the pick against the exact revision you
   heard does the page show which take was which, with loudness and your ranking; a take re-rendered in between
   refuses the pick, the page says so and nothing was revealed. One pick per audition.
5. Tell your assistant. Its next `audition_takes` call answers what you chose and how to keep it:
   `create_variations` `apply` for a variation; the original needs nothing. (If Cubase was not running when you
   picked, that call is the one that checks the pick.)

A blind audition is revealed only after your pick in the companion, so the names cannot sway it; a vote your assistant records does not reveal it.
The companion never writes `auditions.json`; the extension never writes the choice files except to remove one it
has read.

## A reference your assistant may hear

Choose a reference recording (WAV or AIFF) on the Listen page, under **Reference for your assistant**. This approves
the file for the open project and gives it an opaque id, for example `ref_3f09a1c2d4e5b6a7`. Tell your assistant that
id, or let it read the id from you.

With `preview_audio` and `reference: <id>`, the assistant can ask for excerpts:

- An excerpt is at most 30 s of audio, or a waveform or spectrogram. Times are in the recording's own seconds;
  there are no project bars, because the recording is not part of the project.
- Media is sent only when the assistant asks for it with `media: true`. Without it, the assistant gets only
  numbers: loudness, peaks, the loudest band and onsets.

No excerpt is sent in these cases:

- The approval was for another project.
- No project is open.
- The file was replaced since you chose it.
- You removed the approval.
- Access is paused.

Nothing is imported into the project. The assistant never sees the file's path. `compare_reference` still compares
a file by path, on this Mac only.

You don't need this when the assistant runs on this Mac and can read the file itself (a local client with file
access). An assistant elsewhere can't, so this is how it hears your reference.

## The demo song

**Demo song…** on the Listen page builds a 16-bar song in A minor at 96 BPM in an **empty** project (File > New
Project > Empty): Groove Agent SE drums, HALion Sonic bass and piano (stock Cubase Pro content, found with `list_presets`), sections
Intro (bars 1–4), Verse (5–8) and Chorus (9–16) as cycle markers, the locators on the chorus. The chorus hi-hats are
swung, the bass is straight. The demo starts only after a check that the open project is empty and unchanged, and its
edits form one change set "Demo song" that can be reviewed and reverted. It is built with the same tools an assistant uses
and written in this repository (`companion/Sources/CompanionCore/Demo.swift`, Apache-2.0), so there is no project file
to ship or to keep in sync: to reset it, open a new empty project and build it again. If a sound cannot be found
(a missing content set), the demo is built without it and says so.

Prompts to try, what you should hear, and how to take it back:

| Prompt | What changes | Taking it back |
|---|---|---|
| "Lower Demo Keys velocities by 25 in the chorus only." | From bar 9 the chords are softer; **Check Demo Keys** reads 24 chorus chord notes at velocity 60 instead of 85, intro and verse as before | Revert to A in Listen, or Revert in Activity |
| "Dry run first: let Demo Bass follow the groove of Demo Drums in the chorus. Show the timing moves, change nothing yet." | Nothing yet: the dry run lists the chorus bass off-beats moving about 80 ticks (1/6 beat) later onto the swung hi-hats | Nothing to take back; once applied, Revert or one undo step |
| "Which chords are in the chorus? Put a marker on each bar." | Markers Am, F, C, G on bars 9–12 (and again 13–16) | Revert in Activity |

## Updates and rollback

Sparkle was evaluated and not used for 1.0. It updates the app bundle that embeds it, but Cubase MCP is three pieces
that must match (the extension, which may only be replaced while Cubase is closed; the stdio bridge; the app), and
the extension can live in a per-user or a system folder. Sparkle would need its own EdDSA-signed appcast next to the
GitHub releases and an installer script for the extension anyway. Instead:

- **Updates** shows the installed and loaded versions and, when you ask, the latest release with its notes and a
  link; downloads stay manual (the release page, `install.sh`, the `.pkg`).
- `install.sh` refuses to replace anything while Cubase runs ("quit it first"), refuses a per-user copy when the
  `.pkg` already installed one for all users (Cubase would find the extension twice; the app warns about the same),
  and keeps the version it replaces in `~/Library/Application Support/cubase-mcp/previous`.
- `install.sh --rollback` or **Roll back** swaps the installed and the kept version (extension, bridge and, if one
  is kept, the companion with its MCP bundle) as one set; doing it again goes forward. If a move fails, the moves
  before it are undone, and otherwise the message says exactly what is installed. An interrupted download fails the checksum and a broken archive is refused; neither changes
  what is installed.

`tests/installer_test.sh` checks all of this in a throwaway home folder in CI, with the versions of extension,
bridge, app and MCP bundle after every case.

## Building

`scripts/build_companion.sh [build]` compiles it with `swiftc` (the Command Line Tools are enough; SwiftPM's
manifest does not link with them, and SwiftUI's `@State` macro plugin is missing there, so view state uses a small
`ObservableObject` box). Outputs: `build/companion/Cubase MCP.app`, `companion-core-test` (CI), `companion-live-test` (against Cubase) and
`companion-player-test` (the Auditions player, silent; needs an audio output, not in CI). `"Cubase MCP" --snapshot DIR` renders every page in simulated states, light
and dark, to PNG files.
