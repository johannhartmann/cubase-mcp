<img src="docs/images/logo/E4.svg" width="96" height="96" align="right" alt="MCP for Cubase logo">

# MCP for Cubase

[Download and illustrated setup guide](https://johannhartmann.github.io/cubase-mcp/)

**Work with an AI assistant in the Cubase project you have open.** Ask in your own words — *"write a bass line
under the chorus"*, *"why is the vocal hard to understand?"*, *"make the chorus land harder"* — and the assistant
changes the project live in Cubase. Review the result in Cubase and use the MCP for Cubase editor to inspect or take back assistant changes.


MCP for Cubase is an extension that runs inside Cubase 16. It works with the assistants you already use on your computer:
Claude, ChatGPT and Codex, Gemini and Antigravity, and any other app that speaks
[MCP](https://modelcontextprotocol.io). It is free and open source.

Cubase and VST are trademarks of Steinberg Media Technologies GmbH. MCP for Cubase is an independent
project with no affiliation with or endorsement from Steinberg or Yamaha.

Upgrading from **Cubase MCP**? Keep your existing assistant settings. The server ID is still `cubase-mcp`. If Cubase shows an old name, see [Update and uninstall](docs/install.md#update-and-uninstall).

## Why I built MCP for Cubase

I’ve used Cubase for years, and I’m a big fan. I built this extension for one reason — I wanted to work
with an AI assistant right inside the music software I love.

This is a temporary project. **As soon as Cubase supports MCP natively, I’ll retire MCP for Cubase.**

— Johann-Peter Hartmann

## What you can ask for

- **Write and edit:** melodies, bass lines, drum parts, chords, countermelodies, lyrics set to a melody, orchestration
  of a piano sketch.
- **Arrange:** turn a loop into a song, add fills and breaks, cut or copy sections, lay out the song form.
- **Mix:** find what masks a word or muddies a passage, set levels, EQ, effects and sends, automation.
- **Listen and compare:** render a passage and judge it, compare with a reference recording, blind-compare takes.
- **Get files out:** export a mix, stems, MIDI, or release files with a loudness check.

Assistant changes are listed with their scope and recovery options. More examples: [First steps](#first-steps).

## What you need

- **Cubase 16** — Pro, Artist or Elements (Expression Maps need Pro). Cubase 15 is
  [experimental](docs/compatibility.md#cubase-15-and-16).
- **A Mac with Apple silicon** and macOS 15 or later, **or a Windows 11 PC** (x64 or Arm).
- **An AI assistant app on the same computer**, for example Claude Desktop, ChatGPT, Gemini, Antigravity, Claude Code,
  Codex or Gemini CLI. Assistants in a web browser or on a phone cannot reach Cubase.

## Install

Quit Cubase first.

### macOS

1. Download **[CubaseMCP-macos-arm64.pkg](https://github.com/johannhartmann/cubase-mcp/releases/latest/download/CubaseMCP-macos-arm64.pkg)**
   and double-click it. It is signed and notarized by Apple and asks for your Mac password.
2. Open **MCP for Cubase** from Applications.
   Under **Assistants**, choose **Connect** next to the app you want to use.
   Connecting all supported apps in the installer is optional. Existing connections are preserved.


3. **Switch MCP for Cubase on once.** Start Cubase and open a project. In the right zone choose the puzzle icon,
   **+ Add Extension** and **MCP for Cubase**. If it is already listed, leave it enabled.
4. **Restart your assistant** and start a new chat.

The project editor in current source builds for macOS and Windows shows the connection status and last active assistant. Use the arrow beside **MCP for Cubase** to
open it in a floating window. **Pause AI** applies across projects. Permissions, change review, reference approvals, blind comparisons and language selection are in the editor. **Settings** and **Troubleshooting**
open the companion. [See both layouts and the setup steps](docs/companion.md#macos-controls).

[![MCP for Cubase in the right zone of an empty Cubase Pro project](docs/images/cubase-zone.jpg)](docs/images/cubase-zone.jpg)

### Windows x64

1. Download **[CubaseMCP-windows-x64-Setup.exe](https://github.com/johannhartmann/cubase-mcp/releases/latest/download/CubaseMCP-windows-x64-Setup.exe)**
   and run it. It installs for your account, without administrator rights, and is signed by Mayflower GmbH.
   On a PC with Windows on Arm use `CubaseMCP-windows-arm64-Setup.exe` from the
   [releases](https://github.com/johannhartmann/cubase-mcp/releases) instead.
2. Keep the checkboxes for the assistants it found (ChatGPT, Claude Desktop, Antigravity) and for the
   **MCP for Cubase setup utility**, available from the Start menu. It does not start automatically.
3. **Switch MCP for Cubase on — once.** Start Cubase and open a project. In the right zone, click the puzzle icon
   (Project Plug-ins) and add **MCP for Cubase**.
4. **Restart your assistant** and start a new chat.

**An assistant you install later:** in the setup utility on either platform, open
**Settings > Assistants** and click **Connect** next to the app on macOS, or **Connect all** on Windows.
To connect by hand, or for another app: [Connect your assistant](docs/clients.md).

More options — installing without administrator rights on macOS, checking the download's signature, what goes
where: [Installing in detail](docs/install.md).

## Check that it works

In a new chat, ask:

> *Which project is open in Cubase, and what sections does it contain? Leave it unchanged.*

The assistant should name your project and its tracks. If it knows nothing about Cubase, see
[If something does not work](#if-something-does-not-work).

## First steps

**Try it on an empty project.** Ask: *"Create a MIDI track called Sketch, write four quarter notes from bar 1, then read
them back."* Look at the new part in Cubase, then ask: *"Take that back."*

**Compare alternatives.** Ask your assistant to prepare a blind comparison of a few versions. Open the
pending decision in the MCP for Cubase editor, listen at matched loudness and choose a take. The assistant receives your choice.

**In your own songs**, for example:

- *"Select the backing vocal tracks, lower each by 2 dB and keep their level differences."*
- *"Trace the bass to its output and check whether mute or automation could explain the silence."*
- *"Compare the inserts in these two slots before copying the compressor settings."*
- *"Render the chorus and tell me if the low end is muddy."*
- *"Quantize the selected notes to eighths, 70 %."*
- *"The chorus does not stand out although it is loud enough. Suggest three arrangement changes and let me hear them."*
- *"Write a countermelody for the strings in the second verse."*
- *"Make the chorus punchier, then show me what you changed."* … *"Take that back."*

Save your project before a bigger session, as you would before any larger edit.

### Project and mixer workflows

Use `find_tracks` and `find_events` to narrow down the project. Pass the returned track or part IDs to
`set_selection`. The installer adds a managed **MCP for Cubase - Select tracks** Project Logical Editor
preset in the user's Cubase presets. Restart Cubase after installation. The preset matches unique names,
then the tool checks the selected IDs. Use `color` with a palette name such as `Color 4` to color
the matching tracks or parts. Verify the color visually. For individual notes, pass the IDs from `find_events` to
`edit_notes`. Use `project_view` with `check_only` to check a navigation or track command in the current window.

`update_track`, `set_mixer`, `set_send`, `set_insert` and `set_channel_eq` accept a list of up to 64
distinct `tracks` in place of `track`. For example, `adjust_levels` with `{"tracks":["Lead","Double"],"volume_delta_db":-2}`
lowers both faders. A batch stops on the first failure. Check the completed steps and their recovery
entries before retrying. `trace_signal` follows the main output path and lists sends separately.

`manage_inserts` previews a comparison, copy, move or swap. Review the plan before passing `apply:true`.
It copies exposed writable parameters and bypass. Automation, side-chain routing and private plug-in
state such as loaded samples are outside this transfer. Moving, swapping or overwriting settings
requires `discard:true`. Save the project first.

## Review or take back changes

The MCP for Cubase editor lists recent assistant changes for the open project.
**Take back…** shows what can be restored. Check the plan for unsupported actions and conflicts with
later edits before confirming. Save a separate project version before a large edit.


What can be taken back:

| Change | Taken back by |
|---|---|
| Notes, parts, tracks, arrangement, tempo, markers, automation | Cubase's own undo |
| Volume, pan, mute, solo, sends, EQ, effect settings | The old values are put back |
| Replacing or removing an effect or instrument | Not possible: its settings are lost, so the assistant must ask first |
| Saving over the project file | Not possible: ask for a copy instead |

You can also just tell the assistant *"take back the last change"*. Details: [docs/capabilities.md](docs/capabilities.md#how-changes-come-back).

## Permissions

Open **Permissions** in the MCP for Cubase editor. Start with **Read only** for a first check. **Edit together** is the
default for new Mac installations and supports undo and restoration. Extra permissions and full access
can allow irreversible actions. Check individual permissions too. Updates keep existing settings.


The server accepts local connections. What your assistant sends to its provider depends on that app. See
[Permissions and security](docs/permissions.md).

## Skills: the assistant's know-how

MCP for Cubase comes with 32 skills: instructions that teach the assistant how a producer works — judging a mix by ear,
writing a bass line that locks to the kick, comparing versions blind, preparing release files. You do not call them;
ask for what you want and the assistant picks the skill that fits. They come with the installer and the
[plugin](https://github.com/johannhartmann/cubase-mcp-plugin). The list: [docs/skills.md](docs/skills.md).

## If something does not work

| What you see | What to do |
|---|---|
| The assistant knows nothing about Cubase | Restart the assistant and start a new chat. Check that it is connected: **Settings > Assistants** |
| "Connection refused" or "not connected" | Start Cubase, open a project, and check that **MCP for Cubase** is switched on in the right zone (Project Plug-ins) |
| MCP for Cubase is not in the list of Project Plug-ins | Restart Cubase after installing. On a Mac, Cubase must not run "using Rosetta" |
| Every tool appears twice | The assistant was connected twice: see [Connect your assistant](docs/clients.md#when-it-does-not-work) |
| A change is refused with "observe" or "assist" | That is your permission setting: **Settings > Permissions** |
| Everything waits | Cubase shows a dialog, maybe behind a plug-in window: close it |
| The first render after loading an instrument is silent | The instrument is still loading samples (drum kits about 15 s): try again shortly |

**Settings > Troubleshooting** in the app checks the connection. To see what works on your Cubase version, ask the
assistant for `diagnostics`; attach that report to an [issue](https://github.com/johannhartmann/cubase-mcp/issues) —
it contains no project names or music. Logs: `~/Library/Logs/CubaseMCP.log` (macOS), `%TEMP%\CubaseMCP.log`
(Windows).

## Update and uninstall

- **Update:** install the newer release the same way; your settings stay. The app's **Settings > Updates** tells you
  when there is one.
- **Uninstall on Windows:** Settings → Apps → Installed apps → MCP for Cubase.
- **Uninstall on macOS:** quit Cubase, then in Terminal:
  `sudo "/Library/Application Support/cubase-mcp/uninstall"`. It also removes the connections the installer added.

Details: [docs/install.md](docs/install.md#update-and-uninstall).

## How it works

```mermaid
flowchart LR
    A["Your assistant"] -- "MCP, 127.0.0.1:7720" --> E
    C["Setup utility<br/>(assistants, updates, diagnosis)"] --> E
    subgraph Cubase["Cubase 16"]
        E["MCP for Cubase extension"] --> P["open project:<br/>tracks, notes, mixer, renders"]
    end
```

MCP for Cubase is an independently developed VST3 Project Plug-in. It uses the
[public VST3 SDK](docs/sdk-integration.md) and undocumented Cubase interfaces. No MIDI Remote script is needed.

Our interface research focused on interoperability. We identified which calls each operation requires and what data they expect.
For example, when you ask to add a note, the plug-in sends the edit to the running copy of Cubase.
Cubase performs the edit using its own project model. Our [research notes](docs/research/README.md)
describe how we identified and checked those interfaces, including live observation and static binary analysis.

A Cubase update can change an undocumented interface. Use `diagnostics` to see which features are available
and the [compatibility table](docs/compatibility.md) to see which builds have been verified.

## More documentation

| For | Read |
|---|---|
| Installing in detail, per-user install, signatures, building from source | [docs/install.md](docs/install.md) |
| Connecting each assistant by hand | [docs/clients.md](docs/clients.md) |
| Editor and setup utility (both platforms) | [docs/companion.md](docs/companion.md) |
| Windows: companion, clients, builds, live results | [docs/windows.md](docs/windows.md) |
| What the assistant can do, tool by tool; how changes come back | [docs/capabilities.md](docs/capabilities.md), full reference [docs/tools.md](docs/tools.md) |
| The skills | [docs/skills.md](docs/skills.md) |
| Permissions and security | [docs/permissions.md](docs/permissions.md) |
| What works on which Cubase build and edition | [docs/compatibility.md](docs/compatibility.md) |
| What the assistant learns about your own edits | [docs/events.md](docs/events.md) |
| Contributing, tests, evaluations | [CONTRIBUTING.md](CONTRIBUTING.md), [docs/architecture.md](docs/architecture.md), [docs/evaluation.md](docs/evaluation.md) |
| Releases | [CHANGELOG.md](CHANGELOG.md), [docs/release.md](docs/release.md) |

## License

Apache License 2.0, see [LICENSE](LICENSE) and [NOTICE](NOTICE).
