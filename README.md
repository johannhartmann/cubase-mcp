<img src="docs/images/logo/E4.svg" width="96" height="96" align="right" alt="Cubase MCP logo">

# Cubase MCP

**Work with an AI assistant in the Cubase project you have open.** Ask in your own words — *"write a bass line
under the chorus"*, *"why is the vocal hard to understand?"*, *"make the chorus land harder"* — and the assistant
changes the project live in Cubase. Then listen before and after, and keep the change or take it back with one click.

<img src="docs/images/companion-menu.png" width="340" alt="The menu bar app: ready, the latest changes by assistants, each to hear before and after and to take back"> <img src="docs/images/companion-listen.png" width="340" alt="Listening to a change: before and after in sync, at the same loudness, then keep or take back">

Cubase MCP is an extension that runs inside Cubase 16. It works with the assistants you already use on your computer:
Claude, ChatGPT and Codex, Gemini and Antigravity, and any other app that speaks
[MCP](https://modelcontextprotocol.io). It is free and open source.

## What you can ask for

- **Write and edit:** melodies, bass lines, drum parts, chords, countermelodies, lyrics set to a melody, orchestration
  of a piano sketch.
- **Arrange:** turn a loop into a song, add fills and breaks, cut or copy sections, lay out the song form.
- **Mix:** find what masks a word or muddies a passage, set levels, EQ, effects and sends, automation.
- **Listen and compare:** render a passage and judge it, compare with a reference recording, blind-compare takes.
- **Get files out:** export a mix, stems, MIDI, or release files with a loudness check.

Each change can be heard before and after and taken back. More examples: [First steps](#first-steps).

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
2. The installer connects the assistants it finds on your Mac. Then open **Cubase MCP** from your Applications folder:
   it sits in the menu bar and shows a setup window that walks you through the rest:

   <img src="docs/images/companion-setup.png" width="380" alt="The setup window: five steps, from installed to connecting your assistant">

3. **Switch Cubase MCP on — once.** Start Cubase and open a project. Open the right zone of the project window, go to
   **Project Plug-ins** and switch **Cubase MCP** on. From then on Cubase starts it by itself.
4. **Restart your assistant** and start a new chat.

### Windows x64

1. Download **[CubaseMCP-windows-x64-Setup.exe](https://github.com/johannhartmann/cubase-mcp/releases/latest/download/CubaseMCP-windows-x64-Setup.exe)**
   and run it. It installs for your account, without administrator rights, and is signed by Mayflower GmbH.
   On a PC with Windows on Arm use `CubaseMCP-windows-arm64-Setup.exe` from the
   [releases](https://github.com/johannhartmann/cubase-mcp/releases) after 1.0.2 instead.
2. Keep the checkboxes for the assistants it found (ChatGPT, Claude Desktop, Antigravity) and for the
   **Cubase MCP companion**, which appears in the notification area.
3. **Switch Cubase MCP on — once.** Start Cubase and open a project. In the right zone, click the puzzle icon
   (Project Plug-ins) and add **Cubase MCP**.
4. **Restart your assistant** and start a new chat.

**An assistant you install later:** in the menu bar app (macOS) or the companion (Windows), open
**Settings > Assistants** and click **Connect all**. The macOS app also offers it by itself when it finds a new one.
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

**Try the demo song.** In a new, empty project, choose **⋯ > Build the demo song** in the menu bar app (or the
companion): a 16-bar song in A minor with Cubase's own instruments ([more](docs/companion.md#the-demo-song)). Then:

1. In the app, click **Keep "before"** (the locators are already on the chorus).
2. Ask: *"Lower Demo Keys velocities by 25 in the chorus only."*
3. Click **Listen before/after** on the new change: from bar 9 the chords are softer, the rest is unchanged.
4. Click **Take back…** if you prefer the original.

Two more to try on the demo: *"Dry run first: let Demo Bass follow the groove of Demo Drums in the chorus. Show the
timing moves, change nothing yet."* (the bass off-beats would move about 80 ticks later, onto the swung hi-hats), and
*"Which chords are in the chorus? Put a marker on each bar."* (markers Am, F, C, G).

If the "before" is silent, an instrument is still loading its samples: wait a few seconds and keep it again.

**In your own songs**, for example:

- *"Render the chorus and tell me if the low end is muddy."*
- *"Quantize the selected notes to eighths, 70 %."*
- *"The chorus does not stand out although it is loud enough. Suggest three arrangement changes and let me hear them."*
- *"Write a countermelody for the strings in the second verse."*
- *"Make the chorus punchier, then show me what you changed."* … *"Take that back."*

Save your project before a bigger session, as you would before any larger edit.

## Listen, keep or take back

Every change an assistant makes shows up in the menu bar app (on Windows: the companion) with who made it and which
tracks and bars it touched. **Listen before/after** plays both versions in sync and at the same loudness;
**Take back…** says in plain words what will happen, then undoes it — your own edits made in between are kept.

<img src="docs/images/companion-revert.png" width="340" alt="Taking a change back: what happens to each part of it, said in plain words">

What can be taken back:

| Change | Taken back by |
|---|---|
| Notes, parts, tracks, arrangement, tempo, markers, automation | Cubase's own undo |
| Volume, pan, mute, solo, sends, EQ, effect settings | The old values are put back |
| Replacing or removing an effect or instrument | Not possible: its settings are lost, so the assistant must ask first |
| Saving over the project file | Not possible: ask for a copy instead |

You can also just tell the assistant *"take back the last change"*. Details: [docs/capabilities.md](docs/capabilities.md#how-changes-come-back).

## Permissions

You decide what assistants may do. Under **Settings > Permissions**: **only listen** (read and render, no changes),
**change with a way back** (recommended), or **everything**; and **Pause** stops all assistants at once.

<img src="docs/images/companion-permissions.png" width="420" alt="Settings > Permissions: pause, only listen, change with a way back (recommended) or everything, the extras and each assistant">

Only apps on your own computer can reach Cubase MCP; web pages cannot. Details and the settings file:
[Permissions and security](docs/permissions.md).

## Skills: the assistant's know-how

Cubase MCP comes with 32 skills: instructions that teach the assistant how a producer works — judging a mix by ear,
writing a bass line that locks to the kick, comparing versions blind, preparing release files. You do not call them;
ask for what you want and the assistant picks the skill that fits. They come with the installer and the
[plugin](https://github.com/johannhartmann/cubase-mcp-plugin). The list: [docs/skills.md](docs/skills.md).

## If something does not work

| What you see | What to do |
|---|---|
| The assistant knows nothing about Cubase | Restart the assistant and start a new chat. Check that it is connected: **Settings > Assistants** |
| "Connection refused" or "not connected" | Start Cubase, open a project, and check that **Cubase MCP** is switched on in the right zone (Project Plug-ins) |
| Cubase MCP is not in the list of Project Plug-ins | Restart Cubase after installing. On a Mac, Cubase must not run "using Rosetta" |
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
- **Uninstall on Windows:** Settings → Apps → Installed apps → Cubase MCP.
- **Uninstall on macOS:** quit Cubase, then in Terminal:
  `sudo "/Library/Application Support/cubase-mcp/uninstall"`. It also removes the connections the installer added.

Details: [docs/install.md](docs/install.md#update-and-uninstall).

## How it works

```mermaid
flowchart LR
    A["Your assistant"] -- "MCP, 127.0.0.1:7720" --> E
    C["Menu bar app / companion<br/>(listen, take back, settings)"] --> E
    subgraph Cubase["Cubase 16"]
        E["Cubase MCP extension"] --> P["open project:<br/>tracks, notes, mixer, renders"]
    end
```

Cubase MCP is a VST3 extension that Cubase loads as a Project Plug-in. It uses Cubase's own internal project and edit
functions, worked out by reverse engineering ([docs/internals.md](docs/internals.md)); no MIDI Remote script is needed.
Because these functions are not documented, a Cubase update can disable a feature: `diagnostics` then says which, and
the [compatibility table](docs/compatibility.md) lists what has been verified on which build. It is not made or
endorsed by Steinberg.

## More documentation

| For | Read |
|---|---|
| Installing in detail, per-user install, signatures, building from source | [docs/install.md](docs/install.md) |
| Connecting each assistant by hand | [docs/clients.md](docs/clients.md) |
| The menu bar app (macOS) | [docs/companion.md](docs/companion.md) |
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

Cubase and VST are trademarks of Steinberg Media Technologies GmbH. This project is not affiliated with or
endorsed by Steinberg or Yamaha.
