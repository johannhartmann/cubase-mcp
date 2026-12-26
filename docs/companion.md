# The menu bar companion

On Windows, the [notification area companion](windows.md#windows-companion) uses the
same project plug-in tools, access policy, audition choices and reference format.
This page describes the macOS app and its installation paths.

`Cubase MCP.app` is optional. MCP clients talk to the extension in Cubase directly; the app only helps you set it
up, decide what assistants may do, see what they did, listen to it and take it back. Quitting the app changes
nothing for connected clients. It talks to the extension through the same MCP endpoint as every client (as
"Cubase MCP companion") and never contacts anything else unless you press **Check for updates**.

`install.sh` puts it in `~/Applications`, the signed `.pkg` in `/Applications` (deselect it there under
**Customize** to install without it).

It speaks German or English, as the system does, and uses a musician's words: no ids, ports or paths outside
Settings > Troubleshooting.

## The menu bar

<img src="images/companion-menu.png" width="360" alt="The menu bar app: ready, a blind comparison waiting, the latest changes with listen and take back"> <img src="images/companion-menu-dark.png" width="360" alt="The same in dark mode">

- **One sentence on the state** and at most one thing to do: Cubase is not running (**Open Cubase**), Cubase MCP is
  not switched on (**Show me how**), no connection (**Try again**), no project open, Cubase still runs an older
  version (restart it), no assistant connected yet (**Connect assistants**), paused (**Resume**), or ready, with
  what assistants may do. Always as text next to a symbol, never by color alone; the menu bar symbol's shape
  says the same.
- **Pause** stops every assistant at once.
- A **blind comparison** waiting for your pick, and an **assistant found** on this Mac that is not connected yet
  (**Connect**, or wave it away).
- **Hear the next change**: **Keep “before”** records a range first (the locators, the selected parts, a cycle
  marker, or bars you type; optionally only some tracks), then you ask your assistant.
- **Latest changes**, newest first: what the assistant called it, which assistant, which tracks and bars, and
  whether you edited it yourself afterwards (taking it back keeps your edits). **Listen before/after** when a
  “before” was kept before the change; **Take back…** always. **All changes of this session…** shows the rest.
- **Settings…** (⌘,), **⋯** (the setup again, the demo song, earlier blind comparisons) and **Quit**.

The app reads the state every 3 seconds (`cubase_status`, `list_changes`) and listens to the events
([events.md](events.md)): an assistant's change or your own edit in Cubase refreshes it at once. Every control has
a VoiceOver label; it follows the system's light or dark appearance and is reachable by keyboard.

## Listening to a change, keeping it or taking it back

<img src="images/companion-listen.png" width="360" alt="Before and after of a change, in sync and at the same loudness"> <img src="images/companion-revert.png" width="360" alt="Taking a change back: what happens to each part, in words, before anything is done">

A change that already happened cannot be rendered as it was before, so the “before” is recorded first:

1. **Keep “before”** in the menu renders the range now. The render is copied out of the render cache into
   `~/Library/Application Support/cubase-mcp/comparisons/<id>/`, so it stays while you compare.
2. Ask your assistant for the change. Every change set made in that project afterwards, by any client except the
   companion, belongs to it.
3. **Listen before/after** on the change records the “after” of the same range and tracks, then plays both at the
   same time from the same start, looped: **Before** and **After** (or A and B; D for the difference) switch what
   you hear without restarting. **Same loudness** turns the louder one down to the quieter one (never up, so it
   cannot clip); the files stay as they are. **Measurements** shows loudness, peak, dynamics and stereo width of
   both; a silent render is said to be silent.
4. **Keep** leaves the project as it is. **Take back…** shows first, in words, what will happen to each part of the
   change: back to the values before, notes removed, undone in Cubase; a value changed again since (by you or
   another assistant) stays and is listed; settings of a replaced plug-in cannot come back. Nothing is done until you
   confirm (`revert_changes`, newest first). **⋯** records the “after” again, saves it anywhere, or deletes the
   comparison (its own files go to the Trash).

**Take back…** on a change without a “before” works the same way, without listening. A comparison survives a
restart of the app (`record.json`). If the project is closed, nothing is rendered or taken back for it; if the
“after” fails to render, the change stays applied and can still be taken back.

Checked against Cubase by `companion-live-test` (see CONTRIBUTING): the chorus of the demo song, a MIDI velocity
edit and a channel EQ change by another client, before and after, take back, and a render after taking it back
that matches the “before” within the render-to-render difference of the instruments (Groove Agent and HALion vary
by about 0.2 dB between two renders of the same chorus), with the velocities and the EQ band exactly as before.

## Settings

<img src="images/companion-assistants.png" width="420" alt="Settings > Assistants: each assistant on this Mac and whether it is connected, Connect all"> <img src="images/companion-permissions.png" width="420" alt="Settings > Permissions: only listen, change with a way back, everything">

| Section | What it does |
|---|---|
| Assistants | Each supported assistant on this Mac (Codex and the ChatGPT app, Antigravity and Gemini for Mac, Gemini CLI, Claude Code, Claude Desktop): connected, connected through its plugin, not connected, not installed. **Connect all** does the installer's step again, without a terminal, for assistants installed later: it adds the server and links the skills, and leaves an assistant that has either alone (`connect-clients connect`; the list is `connect-clients status`, which changes nothing). Also: install as a Claude Desktop extension (the bundled `.mcpb`) |
| Permissions | Pause; what assistants may do: **Only listen**, **Change, with a way back** (recommended), **Everything**; the extras allowed when changes can be taken back; under **Individual assistants** a mode per assistant and its key (`access.json`, see the README, Security) |
| References | A reference recording your assistant may hear excerpts of (below) |
| Updates | The installed version, the latest release and its notes when you ask, **Go back** to the version kept |
| Troubleshooting | **Check connection** (read-only: the tools and `cubase_status` over HTTP and through the stdio bridge) with a plain answer, **Reconnect**, **Copy diagnosis**; technical details (versions, address, bridge); configurations and commands to copy for other assistants, adding the bridge to Claude Desktop's configuration (other servers and settings are kept; an existing entry is detected; a copy of the old file is kept as `claude_desktop_config.json.before-cubase-mcp`); the demo song |

## The setup

<img src="images/companion-setup.png" width="420" alt="The setup window: five steps, each checked, with the action for the next one">

On first launch, until Cubase MCP answered once, a window walks through five steps, each checked live: installed,
Cubase started (**Open Cubase**), Cubase MCP switched on once in the right zone, a project open, an assistant
connected (**Connect assistants**). **⋯ > Show the setup** opens it again.

## Blind auditions of several takes

Ask your assistant to compare takes blind, for example "make three variations of the bass in the chorus and let me
pick one blind". It renders them and prepares an audition with `audition_takes`; the extension binds each take to
its exact render (file and revision), matches the levels and shuffles the takes once, and keeps the audition in
`~/Library/Application Support/cubase-mcp/auditions.json`. The window **Blind comparison** shows the newest audition
that waits for your pick. The menu bar offers it when it was prepared in the last 12 hours and all its takes still
exist; older open ones and finished ones are under **⋯ > Earlier blind comparisons…**.

1. **Play**. All takes play at the same time from the same position, looped, like before and after; **A**, **B**,
   **C** … (or 1, 2, 3 …, ← and →) switch what you hear without a gap and without losing the position. **Same
   loudness** plays each take at the gain the extension matched: the louder ones turned down to the quietest, never
   up, so nothing clips that did not; the files stay as they are.
2. **Loop** a passage: **Loop from here** (I) and **Loop to here** (O) at the playhead, **Whole passage** (L). Click the bar to
   move the playhead. The loop is never longer than the shortest take.
3. While the audition is blind the window shows only letters: no names, metrics or waveforms. A missing or silent
   take, takes of different lengths and a take re-rendered since the audition was prepared (not played: it is not
   the audio that was measured) are explained.
4. **Take A…** picks the take you hear, optionally with a ranking (best first, e.g. `B C A`) and notes. The pick is written to
   `~/Library/Application Support/cubase-mcp/audition-choices/<id>.json`, and the companion asks Cubase MCP to check
   it at once (`audition_takes status`). Only once the extension has accepted the pick against the exact revision you
   heard does the window show which take was which, with loudness and your ranking; a take re-rendered in between
   refuses the pick, the window says so and nothing was revealed. One pick per audition.
5. Tell your assistant. Its next `audition_takes` call answers what you chose and how to keep it:
   `create_variations` `apply` for a variation; the original needs nothing. (If Cubase was not running when you
   picked, that call is the one that checks the pick.)

A blind audition is revealed only after your pick in the companion, so the names cannot sway it; a vote your assistant records does not reveal it.
The companion never writes `auditions.json`; the extension never writes the choice files except to remove one it
has read.

## A reference your assistant may hear

Choose a reference recording (WAV or AIFF) under Settings > References, **Add a reference…**. This approves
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

**⋯ > Build the demo song** in the menu (or Settings > Troubleshooting) builds a 16-bar song in A minor at 96 BPM in an **empty** project (File > New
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
| "Lower Demo Keys velocities by 25 in the chorus only." | From bar 9 the chords are softer; **⋯ > Check the demo keys** reads 24 chorus chord notes at velocity 60 instead of 85, intro and verse as before | **Take back…** on the change |
| "Dry run first: let Demo Bass follow the groove of Demo Drums in the chorus. Show the timing moves, change nothing yet." | Nothing yet: the dry run lists the chorus bass off-beats moving about 80 ticks (1/6 beat) later onto the swung hi-hats | Nothing to take back; once applied, **Take back…** or one undo step |
| "Which chords are in the chorus? Put a marker on each bar." | Markers Am, F, C, G on bars 9–12 (and again 13–16) | **Take back…** on the change |

## Updates and rollback

Sparkle was evaluated and not used for 1.0. It updates the app bundle that embeds it, but Cubase MCP is three pieces
that must match (the extension, which may only be replaced while Cubase is closed; the stdio bridge; the app), and
the extension can live in a per-user or a system folder. Sparkle would need its own EdDSA-signed appcast next to the
GitHub releases and an installer script for the extension anyway. Instead:

- Settings > **Updates** shows the installed version and, when you ask, the latest release with its notes and a
  link; downloads stay manual (the release page, `install.sh`, the `.pkg`).
- `install.sh` refuses to replace anything while Cubase runs ("quit it first"), refuses a per-user copy when the
  `.pkg` already installed one for all users (Cubase would find the extension twice; the app warns about the same),
  and keeps the version it replaces in `~/Library/Application Support/cubase-mcp/previous`.
- `install.sh --rollback` or **Go back** swaps the installed and the kept version (extension, bridge and, if one
  is kept, the companion with its MCP bundle) as one set; doing it again goes forward. If a move fails, the moves
  before it are undone, and otherwise the message says exactly what is installed. An interrupted download fails the checksum and a broken archive is refused; neither changes
  what is installed.

`tests/installer_test.sh` checks all of this in a throwaway home folder in CI, with the versions of extension,
bridge, app and MCP bundle after every case.

## Building

`scripts/build_companion.sh [build]` compiles it with `swiftc` (the Command Line Tools are enough; SwiftPM's
manifest does not link with them, and SwiftUI's `@State` macro plugin is missing there, so view state uses a small
`ObservableObject` box). Outputs: `build/companion/Cubase MCP.app`, `companion-core-test` (CI), `companion-live-test` (against Cubase) and
`companion-player-test` (the Auditions player, silent; needs an audio output, not in CI). `"Cubase MCP" --snapshot DIR` renders the menu, the windows and the settings in
simulated states, light and dark, English and German, to PNG files (`scripts/companion_snapshot_check.sh` checks them in CI).

## Background work and large renders

The macOS companion permits one status poll at a time. Timer ticks during a running poll are dropped;
explicit refresh requests coalesce into one follow-up. Assistant-activity diagnostics run at most once every
two minutes. Status polling uses cached server feature information.

A/B and audition playback streams bounded file segments instead of loading whole renders into PCM buffers.
Waveforms and the optional B-minus-A file are prepared on a worker in chunks of at most 65,536 frames.
Loading another comparison or stopping cancels preparation, and stale results cannot replace the current one.
The difference file is temporary and is removed when its comparison is released. Native macOS playback tests
are built by `scripts/build_companion.sh`; run `companion-player-test` on a Mac with an audio output.
