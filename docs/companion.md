# The Cubase MCP companion

## Language

Choose **Language** in the settings sidebar and restart the companion. On both platforms,
reopen the editor to pick up the same choice. The default follows your system.
If you chose a different language inside Cubase, select it here as well.
Available languages are English, German, French, Spanish, Italian, Portuguese,
Japanese, Simplified Chinese and Russian. Installers use the platform's language
selection. Project names, diagnostic output and messages from other programs
can retain their original language.

## macOS controls

The menu bar keeps the Cubase MCP mark in every state. An additional symbol
indicates when Cubase is closed, no project is open, a connection failed or
access is paused. Open a project before activating the extension in the right zone.
Open **Settings** and select **Assistants** in the sidebar. Connect only the apps you want. Codex and ChatGPT
use one configuration. Existing connections are preserved.

Open a Cubase project first. In the right zone click the puzzle icon, then **+ Add Extension** and
**Cubase MCP**. If you already see the extension, use the existing instance.

[![Right zone with the project editor in Cubase Pro](images/cubase-zone.jpg)](images/cubase-zone.jpg)

Click the diagonal arrow next to **Cubase MCP** to open a separate window. Close it to return to the zone.
The screenshots show Cubase Pro on macOS with an empty project and German labels.

<img src="images/cubase-editor.jpg" alt="Floating editor showing connection status, most recent assistant, pause, default access and links to the companion" width="260">

- **Ready** means the local server is listening. Ask your assistant for the project name to test the whole connection.
- The editor leaves the project name in the Cubase title bar. The menu bar app shows it alongside the connection status.
- **Last active** shows the last assistant to complete a request. It can remain visible after the app closes.
- **Pause AI** applies across all projects. Status and diagnostics remain available. Earlier edits stay in place.
- **Default access** changes the fallback for this user. Individual grants can differ. The image shows a full-access installation. Start with **Read only** for a first test.
- **Settings** opens the companion on **Assistants**. **Troubleshooting** opens the connection checks.
  If the companion is missing, install the optional menu bar app. If the editor is absent, open **Cubase MCP** in Applications.

The editor uses the public VST3 view interfaces. See the [editor notes](testing/project-plugin-editor.md).

## Windows editor

The project extension also provides a native Windows editor in Cubase's right
zone and in a floating window. Use the same extension arrow, pause and default
access controls described above. Settings opens the notification-area companion
on **Assistants**; Troubleshooting opens its connection checks, including when
that companion is already running. Changing the companion's language takes
effect when a new editor view is opened. All nine languages share the same catalog
and editor status logic with macOS. This is included in source builds on the GUI
branch; the published 1.0.5 installer predates the editor.

## Working with the companion

The Windows notification-area app and macOS menu-bar app focus on controlling the assistant:
connection and pause, setup and permissions, the assistant's changes and their recovery, and pending blind decisions.
Music editing, transport, mixing, arranging and file export belong in Cubase or in the assistant's MCP workflow.
Closing the companion leaves assistants connected directly to the extension in Cubase.

## Everyday workflow

![Example menu with an active project, a blind comparison and recent changes](images/companion-menu.png)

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

![Three takes in a blind comparison with loudness matching](images/companion-listen.png)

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

The setup window checks the installation, guides you through starting Cubase, opening a project and
enabling the extension, then offers assistant selection. **Show the two steps** illustrates where to click.

![Right zone and Add Extension locations in the German Cubase interface](images/companion-guide-de.png)

### Troubleshooting on Mac

Click **Check connection** to test both local connections. Expand **Technical details** for individual results.
If the test succeeds but the assistant cannot see Cubase, check its entry in **Assistants** and restart the app.
If **Flow MCP Bridge** remains visible, quit Cubase, click **Check display name**, then reopen Cubase.
See [backups and recovery](install.md#update-and-uninstall).

![Troubleshooting page with connection status and display name repair](images/companion-diagnosis.png)

## A reference## A reference your assistant may hear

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
Mac with an audio output. `scripts/companion_snapshot_check.sh` checks navigation in all nine languages and the English and German accessibility labels.

On Windows, `scripts/build_companion.ps1` builds the app. Run `Cubase MCP.exe --test REPORT` for isolated offline
checks and view snapshots, or `--live-check REPORT` for the HTTP/stdio check against Cubase.

## Background work

Status polling is coalesced. The app no longer polls project summaries/selections to prepare a manual capture,
or scans comparison archives. File revision checks run on workers. Pending take playback streams bounded
segments; there are no full-take waveform copies or temporary difference renders. Stale asynchronous results
cannot replace the current decision. Native macOS checks must run on macOS; Windows results do not prove them.
