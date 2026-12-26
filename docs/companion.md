# The Cubase MCP companion

The Windows notification-area app and macOS menu-bar app focus on controlling the assistant:
connection and pause, setup and permissions, the assistant's changes and their recovery, and pending blind decisions.
Music editing, transport, mixing, arranging and file export belong in Cubase or in the assistant's MCP workflow.
Closing the companion leaves assistants connected directly to the extension in Cubase.

## Everyday workflow

The main view shows:

- The open project and connection state, with **Pause / Resume**.
- A pending blind comparison prepared by the assistant, when there is a decision to make.
- Recent assistant changes: who changed which tracks/bars, and **Take back…**.
- A setup action when an assistant needs connecting or Cubase MCP is not ready.

**Take back…** first previews what can be restored. Later manual edits can conflict with a rollback;
review that plan before confirming. Unsupported changes are identified explicitly. This is the extension's
session history, not a replacement for saving project versions in Cubase.

There is no demo-song builder, manual before/after recording workflow, comparison archive, difference-signal
player, measurement dashboard or separate export panel. Existing comparison files from earlier versions are
left on disk; the app no longer reads or manages them.

## Blind decisions

Ask the assistant to prepare alternatives with `audition_takes`. Open the pending comparison in the companion:

1. Play and switch between A, B, C … at the same playback position. Loudness matching uses the gains supplied by
   the extension and can be turned off. Shorten the listening loop when useful.
2. Choose the take you prefer, with a ranking or notes when useful.
3. The extension validates the choice against that exact file revision, then reveals the labels. The assistant
   receives your choice and can continue working in Cubase.

Missing or replaced renders cannot be accepted as the original take. Only recent pending decisions are offered;
there is no history browser for completed auditions. The active decision stays visible while its choice is confirmed.
The app reads `auditions.json` and writes `audition-choices/<id>.json` in the platform's cubase-mcp support folder.

## Setup and settings

| Page | Purpose |
|---|---|
| Assistants | Detect installed clients and connect them, including their skills |
| Permissions | Pause, read-only access, changes with recovery, full access and per-client permissions |
| References | Approve or revoke a particular reference file for a particular project |
| Updates | Check installed/loaded versions and open the release installer; macOS also supports its staged rollback |
| Troubleshooting | Check HTTP and stdio connectivity, copy diagnosis, and inspect connection details |

The setup window guides installation, starting Cubase, enabling the project extension, opening a project and
connecting an assistant. It does not create music or require an empty project.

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

## Building and tests

`scripts/build_companion.sh [build]` compiles the macOS app with `swiftc` and builds `companion-core-test`,
`companion-live-test` and `companion-player-test`. The core checks cover access, client configuration,
installation/rollback, assistant activity, blind choices and render revisions. The live test is read-only and
checks HTTP, stdio and change-history availability in a running Cubase. The silent player test needs a native
Mac with an audio output. `scripts/companion_snapshot_check.sh` checks English/German views and accessibility.

On Windows, `scripts/build_companion.ps1` builds the app. Run `Cubase MCP.exe --test REPORT` for isolated offline
checks and view snapshots, or `--live-check REPORT` for the HTTP/stdio check against Cubase.

## Background work

Status polling is coalesced. The app no longer polls project summaries/selections to prepare a manual capture,
or scans comparison archives. File revision checks run on workers. Pending take playback streams bounded
segments; there are no full-take waveform copies or temporary difference renders. Stale asynchronous results
cannot replace the current decision. Native macOS checks must run on macOS; Windows results do not prove them.
