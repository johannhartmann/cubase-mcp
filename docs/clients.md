# Connect your assistant

How to connect an AI assistant to MCP for Cubase, check that it works, keep it up to date and remove it again. One
section per assistant; you need only yours.

First install the extension on [Windows x64](install.md#windows-setup) or [macOS](install.md#macos-installer-package).
On macOS open **MCP for Cubase** in Applications. Check **MCP for Cubase editor > Permissions**, then choose
**Connect** next to the desired app under **Assistants**. The installer also offers **Connect all installed
assistants** under **Customize**. Choose it only if you want to configure every supported app on this account.
Open a Cubase project, then use the puzzle icon in the right zone to add **MCP for Cubase**. Restart the
assistant and begin a new chat. Use the manual instructions below for other clients or a custom setup.

![Mac assistant list with a separate Connect button for Claude Desktop](images/companion-assistants.png)

Starting in 1.0.1, the [Windows wizard](windows.md#desktop-connections) preselects ChatGPT Desktop,
Claude Desktop and Google Antigravity when detected and bundles the skills. Gemini for Windows
is a separate client. If setup registered `cubase-mcp-16` or `cubase-mcp` for your client,
[check the existing connection](#check-that-it-works)
before adding a plugin or another server entry.

| Your assistant | What to do | Server | Skills |
|---|---|---|---|
| [Claude Code](#claude-code) | plugin | yes | yes |
| [Claude Desktop](#claude-desktop) | macOS bundle or Windows stdio bridge | yes | from the plugin |
| [Codex and the ChatGPT desktop app](#codex-and-the-chatgpt-desktop-app) | plugin | yes | yes |
| [Gemini for Mac](#gemini-for-mac) | plugin, used through its **Antigravity** button | yes | yes |
| [Antigravity](#antigravity) | plugin | yes | yes |
| [Gemini CLI](#gemini-cli) | extension | yes | yes |
| [Another MCP client](#other-clients) | add the URL | yes | depends |
| Gemini, ChatGPT or Claude in a browser or on a phone | not possible | | |

**Server** and **skills** are two things. The server gives the assistant the tools: read notes, write notes, render.
The 27 [skills](skills.md) teach it how to use them well: how to judge a mix by ear, write a bass line, compare
versions. The tools work without the skills. The
[plugin](https://github.com/johannhartmann/cubase-mcp-plugin) brings both.

The server listens on the loopback interface of the computer running Cubase.
New installations start in assist mode. Existing installations without a policy retain full access. See [access modes](permissions.md) to restrict them.

## Check that it works

Start a **new** chat in your assistant (running chats do not pick up new tools) and ask:

> Which project is open in Cubase, and what sections does it contain? Leave it unchanged.

It should name your project. Some assistants ask before they use a tool for the first time; allow it. If it does not
work, see [When it does not work](#when-it-does-not-work).

## Claude Code

If plugin validation rejects `displayName`, check `claude --version`. On Windows, Claude Code 2.1.63
rejected that manifest field and 2.1.353 passed strict validation. You can also use the
[direct MCP connection](#without-the-plugin).

In a terminal:

```bash
claude plugin marketplace add johannhartmann/cubase-mcp-plugin
```

```bash
claude plugin install cubase-mcp@cubase-mcp
```

Restart Claude Code. `claude mcp list` then shows `cubase-mcp … Connected` while Cubase runs. Ask in plain words and
the fitting skill loads by itself, or name one: `/cubase-mcp:cubase-mix-by-ear`.

- **Update:** `claude plugin marketplace update cubase-mcp`, then `claude plugin update cubase-mcp@cubase-mcp`
- **Remove:** `claude plugin uninstall cubase-mcp@cubase-mcp`, then `claude plugin marketplace remove cubase-mcp`

## Claude Desktop

On Windows, use the [installed stdio bridge](#other-clients) for the server.
The release's `.mcpb` bundles the macOS binary. On macOS, follow these steps.

1. **Server:** open `cubase-mcp.mcpb` from the [release](https://github.com/johannhartmann/cubase-mcp/releases) and
   confirm the installation. The setup utility has a button for it: Settings > Assistants > **Install as a Claude Desktop extension…**
2. **Skills:** in the plugin settings, add the marketplace `johannhartmann/cubase-mcp-plugin` and install
   `cubase-mcp`. The chat takes the skills from it and ignores its server entry, which is why step 1 is needed.

Remove both where you added them, in Claude Desktop's settings.

## Codex and the ChatGPT desktop app

Both use the same configuration (`~/.codex`), so one installation serves both. On a Mac use **Settings > Assistants > Connect** in the setup utility. You can also opt into connecting all assistants in the installer. By hand, in a
terminal, first the server, then the plugin for the skills:

```bash
codex mcp add cubase-mcp --url http://127.0.0.1:7720/mcp
```

```bash
codex plugin marketplace add johannhartmann/cubase-mcp-plugin
```

```bash
codex plugin add cubase-mcp@cubase-mcp
```

**`codex: command not found`?** The ChatGPT app brings the command along. Use
`/Applications/ChatGPT.app/Contents/Resources/codex-cli/bin/codex` instead of `codex`.

Restart the ChatGPT app. `codex mcp list` shows `cubase-mcp … enabled`; the skills are named `cubase-mcp:cubase-…`.

**Why the server is its own entry:** Codex shows the tools of a plugin only up to 64 KB in all and hides the rest
without a message. That leaves out most of MCP for Cubase's tools (it saw 23, up to `edit_time`). Its own entry has no
such limit and takes the place of the server of a plugin with the same name, so the plugin brings only
the skills to Codex. An older plugin installed? Add the server entry: that is all. Check: ask the assistant how many
`cubase-mcp` tools it has; `cubase_status` alone does not show it.

- **Update:** `codex plugin marketplace upgrade cubase-mcp`, then `codex plugin add cubase-mcp@cubase-mcp`
- **Remove:** `codex mcp remove cubase-mcp`, `codex plugin remove cubase-mcp@cubase-mcp`, then `codex plugin marketplace remove cubase-mcp`

## Gemini for Mac

The desktop app contains Antigravity, Google's agent, and that is the part that can work with Cubase. The normal
Gemini chat usually cannot (see below).

1. In a terminal, with the command that comes inside the app:

   ```bash
   /Applications/Gemini.app/Contents/Helpers/agy plugin install https://github.com/johannhartmann/cubase-mcp-plugin
   ```

2. Open Gemini and click **Antigravity** at the top right. The first time it shows an introduction and asks two
   questions about data and newsletters; both boxes may stay empty.
3. Ask there, not in the Gemini chat. Before a tool runs, Antigravity asks **Allow using this MCP tool?** Choose an
   answer and click **Submit**; *always allow in this conversation* covers one tool, not all, so the first task in a
   chat asks often. If a notice at the bottom right covers that button, dismiss the notice first.

**The normal Gemini chat:** Customize > Connectors > **Custom** accepts only `https://` addresses on the internet for
most accounts, so it cannot reach Cubase. Google has built a tab **Local MCP** into that window, but does not show it
to everyone. If you have it, enter `http://127.0.0.1:7720/mcp` as the command there. Such servers then run in Task
mode, or in a new chat when you mention them with @.

- **Update:** run the command from step 1 again.
- **Remove:** `/Applications/Gemini.app/Contents/Helpers/agy plugin uninstall cubase-mcp`

## Antigravity

On Windows, the [1.0.1 setup wizard](windows.md#desktop-connections) can register
the server with `agy mcp add --type http cubase-mcp http://127.0.0.1:7720/mcp`
and install the skills locally. Check `agy mcp list` and **Plugins → Installed**
in Antigravity Desktop. These standalone skills and the server do not create an
entry in `agy plugin list`. In two tests, Gemini Desktop for Windows 1.29.2
could not call `cubase_status` through this configuration.

If you prefer the plugin, skip the wizard's Antigravity and skills tasks and run

```bash
agy plugin install https://github.com/johannhartmann/cubase-mcp-plugin
```

Without `agy` in your terminal, use the one inside Gemini for Mac (above); both write to `~/.gemini/config`.
`agy plugin list` shows `32 skills, 1 MCP server`.

- **Update:** run the command again.
- **Remove:** `agy plugin uninstall cubase-mcp`

## Gemini CLI

```bash
gemini extensions install https://github.com/johannhartmann/cubase-mcp-plugin
```

- **Update:** `gemini extensions update cubase-mcp`
- **Remove:** `gemini extensions uninstall cubase-mcp`

## Other clients

Add a server with the URL `http://127.0.0.1:7720/mcp` (Streamable HTTP, no login). Many clients take a configuration
like this; the names of the keys differ (`url`, `serverUrl`, `httpUrl`), see your client's documentation:

```json
{
  "mcpServers": {
    "cubase-mcp": { "type": "http", "url": "http://127.0.0.1:7720/mcp" }
  }
}
```

**A client that only starts programs** (stdio) uses the bridge, which forwards everything to the same address. Write
the full path. On Windows, copy the `cubase-mcp-16` entry from the `mcpServers` section of
`%LOCALAPPDATA%\cubase-mcp\runtime\hosts.json` into your client's configuration.
The following PowerShell command displays the installed command and arguments.

```powershell
$config = Get-Content "$env:LOCALAPPDATA\cubase-mcp\runtime\hosts.json" -Raw | ConvertFrom-Json
$config.mcpServers.'cubase-mcp-16' | ConvertTo-Json
```

On macOS after installing the `.pkg`, use this entry.

```json
{
  "mcpServers": {
    "cubase-mcp": { "command": "/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio" }
  }
}
```

After `install.sh` the path is `/Users/YOU/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio`. The bridge
may start before Cubase: it announces the tools as soon as Cubase is there. Options: `--port N`, `--version`.

**Skills:** a client with MCP's [Skills extension](https://modelcontextprotocol.io/seps/2640-skills-extension) gets
them from the server. For one that reads `~/.agents/skills`, see the next section.

## Without the plugin

Use this if you want only the server, a port other than 7720, or an [access key](permissions.md); the plugin
has a fixed address and no key. Do not combine it with the plugin, or every tool appears twice.

```bash
claude mcp add --scope user --transport http cubase-mcp http://127.0.0.1:7720/mcp    # Claude Code
codex mcp add cubase-mcp --url http://127.0.0.1:7720/mcp                             # Codex, ChatGPT app
agy mcp add --type http cubase-mcp http://127.0.0.1:7720/mcp                         # Antigravity, Gemini for Mac
gemini mcp add --transport http --scope user cubase-mcp http://127.0.0.1:7720/mcp    # Gemini CLI
```

The installer runs these for you and can add the skills as links to the installed extension, in `~/.agents/skills`
(Codex, Antigravity, Gemini CLI) and `~/.claude/skills` (Claude Code). The links follow its updates:

```bash
curl -fsSL https://github.com/johannhartmann/cubase-mcp/releases/latest/download/install.sh | bash -s -- --connect claude-code,codex --skills
```

`--connect` takes any of `claude-code`, `codex`, `antigravity`, `gemini-cli`. After the `.pkg` it only connects and
links. With `--uninstall` in addition it removes the entries and links, and an installation by `install.sh`.

## Can the assistant hear the music?

That depends on the client, not on MCP for Cubase. The server sends a render as audio when the assistant asks for it
(`preview_audio`), but a client may not pass it on to the model.

| Assistant | Does it hear a render? |
|---|---|
| Gemini for Mac (Antigravity) | **Yes**, by opening the excerpt that the server saves for it: in two blind tests it named 16 of 16 tone pairs correctly (higher or lower). Audio sent directly does not reach it. If it only measures, ask it to *"open the excerpt file and listen"* |
| Claude Code 2.1 | No: it saves the audio as a file, and the model does not hear it |
| Others | Not tested ([how to test yours](evaluation.md#audio-delivery-issue-72)) |

Without audio the assistant still measures loudness, frequency bands, stereo image and timing (`analyze_audio` and
others) and can see spectrograms. The skills tell it to say so then, instead of claiming that it listened.

## When it does not work

| What you see | Why, and what to do |
|---|---|
| The assistant knows no Cubase tools | The chat is older than the installation: restart the assistant, start a new chat |
| `Connection refused`, `Failed to connect` | Cubase is not running, or **MCP for Cubase** is off in the right zone (Project Plug-ins). Test: [Check from a terminal](install.md#check-from-a-terminal) |
| It connects but finds no project | Open a project in Cubase |
| Every tool appears twice | Server added by hand and by the plugin: remove the entry by hand, for example `claude mcp remove --scope user cubase-mcp`, `codex mcp remove cubase-mcp`, `agy mcp remove cubase-mcp` |
| Skills, but no tools (Claude Desktop) | The plugin brings only the skills there; also install `cubase-mcp.mcpb` |
| The assistant says a tool from a skill is missing | Plugin and MCP for Cubase are of different versions: update both |
| A change is refused with the name of an access mode | Your own setting: the setup utility (MCP for Cubase editor > Permissions), or `access.json` ([Security](permissions.md)) |
| Everything waits | Cubase shows a dialog: close it |

More: [If something does not work](../README.md#if-something-does-not-work) in the README.

## What has been tested

Installing from the public plugin repository, in December 2026: Claude Code 2.1 (also connected to a running Cubase),
the Codex CLI 0.179 from the ChatGPT app, and Antigravity 1.5 in Gemini for Mac 1.159, which loaded all tools from a
running Cubase. There, asked for a second voice to a melody, Gemini picked the fitting skill by itself, added a
track with a cello, wrote the notes, listened and set the level. Updating and removing were tested with the same Claude Code and Codex,
removing also with Antigravity. Not tested: Gemini CLI, Claude Desktop's plugin settings and Gemini's Local MCP tab; these follow the documentation or
the app's own texts.
