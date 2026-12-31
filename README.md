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

## Why I built MCP for Cubase

I’ve used Cubase for years, and I’m a big fan. I built this extension for one reason — I wanted to work
with an AI assistant right inside the music software I love.

This is a temporary project. **As soon as Cubase supports MCP natively, I’ll retire MCP for Cubase.**

— Johann-Peter Hartmann

## What you can ask for

- **Write and edit** melodies, bass lines, drum parts, chords, countermelodies, lyrics set to a melody, orchestration
  of a piano sketch.
- **Arrange** a loop into a song, add fills and breaks, cut or copy sections, lay out the song form.
- **Organize the project** by finding tracks, parts and notes, selecting matches, zooming and folding folders.
- **Mix** with level, EQ, insert, send and automation edits. Trace quiet channels to their output.
- **Listen and compare** a passage with a reference recording or choose between takes in a blind comparison.
- **Export** a mix, stems, MIDI, or release files with a loudness check.

Assistant changes are listed with their scope and recovery options. More examples: [First steps](#first-steps).

## What you need

- **Cubase 16** — Pro, Artist or Elements (Expression Maps need Pro). Cubase 15 is
  [experimental](docs/compatibility.md#cubase-15-and-16).
- **A Mac with Apple silicon** and macOS 15 or later, **or a Windows 11 PC** (x64 or Arm).
- **An AI assistant app on the same computer**, for example Claude Desktop, ChatGPT, Gemini, Antigravity, Claude Code,
  Codex or Gemini CLI. Assistants in a web browser or on a phone cannot reach Cubase.

## Install

Save your work and quit Cubase. Choose the [Windows installer](https://johannhartmann.github.io/cubase-mcp/windows.html)
for x64 or Arm, or the [macOS package](https://johannhartmann.github.io/cubase-mcp/mac.html) for Apple silicon.
Use the [installation guide](docs/install.md) for signatures, source builds and per-user options.

### Windows and macOS

1. Select the assistants you want to connect in setup. You can also open **MCP for Cubase** from Start or
   Applications and use **Assistants**. [Manual connections](docs/clients.md) work without the utility.
2. Start Cubase and open an empty project. In the right zone choose the puzzle icon, **+ Add Extension**
   and **MCP for Cubase**. Leave it enabled if it is already listed.
3. In the [Cubase editor](docs/companion.md), check **Permissions** and the default access level.
   Start with **Read only**. Use **Pause AI** to suspend access across projects.
4. Restart your assistant and open a new chat.

The editor follows the system language and falls back to English.

[![Project controls and access settings in the Cubase editor](docs/images/project-editor.png)](docs/companion.md)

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

Start with a question that leaves your mix untouched. For example, *“Which vocal tracks feed the Vox group?
Show their inserts and flag anything that could explain a silent channel.”* Check the matches, then ask for
a specific change such as *“Lower just the doubles by 2 dB and keep their balance.”*

The [project and mixer guide](docs/capabilities.md#project-and-mixer-workflows) covers search, verified selection,
track activation, relative levels, routing and insert comparisons. It explains which actions need command access,
how to preview a transfer and what to check if a batch stops partway through.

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
default for new installations and supports undo and restoration. Extra permissions and full access
can allow irreversible actions. Check individual permissions too. Updates keep existing settings.

The server accepts local connections. What your assistant sends to its provider depends on that app. See
[Permissions and security](docs/permissions.md).

## Skills: the assistant's know-how

MCP for Cubase comes with 34 skills: instructions that teach the assistant how a producer works — judging a mix by ear,
writing a bass line that locks to the kick, comparing versions blind, preparing release files. You do not call them;
ask for what you want and the assistant picks the skill that fits. They come with the installer and the
[plugin](https://github.com/johannhartmann/cubase-mcp-plugin). See the [skill list](docs/skills.md).

## If something does not work

| What you see | What to do |
|---|---|
| The assistant knows nothing about Cubase | Restart the assistant and start a new chat. Check that it is connected: **Assistants** in the setup utility |
| "Connection refused" or "not connected" | Start Cubase, open a project, and check that **MCP for Cubase** is switched on in the right zone (Project Plug-ins) |
| MCP for Cubase is not in the list of Project Plug-ins | Restart Cubase after installing. On a Mac, Cubase must not run "using Rosetta" |
| Every tool appears twice | The assistant was connected twice: see [Connect your assistant](docs/clients.md#when-it-does-not-work) |
| A change is refused with "observe" or "assist" | That is your permission setting: **Permissions** in the Cubase editor |
| Everything waits | Cubase shows a dialog, maybe behind a plug-in window: close it |
| The first render after loading an instrument is silent | The instrument is still loading samples (drum kits about 15 s): try again shortly |

**Troubleshooting** in the setup utility checks the connection. To see what works on your Cubase version, ask the
assistant for `diagnostics`; attach that report to an [issue](https://github.com/johannhartmann/cubase-mcp/issues) —
it contains no project names or music. Logs: `~/Library/Logs/CubaseMCP.log` (macOS), `%TEMP%\CubaseMCP.log`
(Windows).

## Update and uninstall

- **Update:** install the newer release the same way; your settings stay. The setup utility’s **Updates** page tells you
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
| Windows x64 and Arm setup, builds and live checks | [docs/windows.md](docs/windows.md) |
| What the assistant can do, tool by tool; how changes come back | [docs/capabilities.md](docs/capabilities.md), full reference [docs/tools.md](docs/tools.md) |
| The skills | [docs/skills.md](docs/skills.md) |
| Permissions and security | [docs/permissions.md](docs/permissions.md) |
| What works on which Cubase build and edition | [docs/compatibility.md](docs/compatibility.md) |
| What the assistant learns about your own edits | [docs/events.md](docs/events.md) |
| Contributing, tests, evaluations | [CONTRIBUTING.md](CONTRIBUTING.md), [docs/architecture.md](docs/architecture.md), [docs/evaluation.md](docs/evaluation.md) |
| Releases | [CHANGELOG.md](CHANGELOG.md), [docs/release.md](docs/release.md) |

## License

Apache License 2.0, see [LICENSE](LICENSE) and [NOTICE](NOTICE).
