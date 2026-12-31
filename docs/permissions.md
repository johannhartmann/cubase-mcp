# Permissions and security

On Windows and macOS open **Permissions** in the MCP for Cubase editor. **Default access** sets the
fallback for all projects. **Pause AI** pauses all assistants, including those with individual grants.
Status and diagnostics remain available. Changing the default does not clear individual grants.
Review **Individual assistants** and **Extra permissions for editing** before allowing changes.

The server listens on 127.0.0.1 and rejects non-local web origins. Any local process can reach it.
New installations start in assist mode. Updates preserve existing settings, including an absent file (full access).
A malformed client mode restricts that client to observe. An invalid clients container falls back to observe. Set the policy in `%LOCALAPPDATA%\cubase-mcp\access.json`
on Windows or `~/Library/Application Support/cubase-mcp/access.json` on macOS. Changes apply on the next
call. This example gives one authenticated client full access.

```json
{
  "paused": false,
  "default": "assist",
  "clients": {"claude-code": "full", "some-experiment": "observe", "old-script": "paused"},
  "keys": {"claude-code": "<64 hex digits; the editor makes them>"},
  "allow": ["run_command"]
}
```

| Mode | The client may |
|---|---|
| `paused` | nothing but `cubase_status` and `diagnostics` (a revoked client) |
| `observe` | read, render and analyze, play and stop, dry runs and revert plans; no changes |
| `assist` | Editing supports undo and restoration where history permits. Grant `run_command`, recording (`record`), `discard: true` and saving over the project's file (`save`) via `allow` only if you accept their effects |
| `full` | everything (the default without the file) |

Track selection (`set_selection`) and project actions (`project_view`) use the `run_command` permission.
Track and event searches and `trace_signal` only read project data. Preview `manage_inserts` before applying a
transfer. Moving, swapping or overwriting also requires permission to discard settings.

Clients are matched by the start of their name (from `initialize` `clientInfo`, otherwise the HTTP User-Agent),
the longest match wins. A client chooses its name, so a name alone can only lower its rights below the default.
A mode above the default counts only with the client's key from `"keys"` (at least 16 characters): sent as the
header `X-Cubase-MCP-Key` (`claude mcp add ... --header "X-Cubase-MCP-Key: <key>"`, or `"headers"` in an HTTP
entry), or as `CUBASE_MCP_KEY` in the stdio bridge's environment (`"env"`). Without it the client gets the
default, and `cubase_status` says why (`access.unproven`). The editor makes and copies keys (MCP for Cubase editor > Permissions > Individual assistants).
This keeps a client that reaches Cubase only through MCP (an assistant steered by text it read) to its own mode;
a program that can read your files can read the key too.


`"paused": true` blocks ordinary client operations, cancels a render that is running (Cubase removes the
partial file) and stops delivering events. A file that is not valid JSON lets clients only read. Events
([docs/events.md](events.md)) tell every client that is not paused what you and other clients did in the open
project, with track and client names. `CUBASE_MCP_ACCESS=observe` (etc.) sets the default for headless setups.
The debug tools that can call arbitrary code in Cubase are off by default and need the mode `full`
([docs/internals.md](internals.md#8-debug-tools)).

### Cubase commands in Assist

Under MCP for Cubase editor > Permissions, command execution requires `run_command`. File Save, Save As and Save New
Version also require `save`, Transport recording commands require `record`, and File Revert requires
`discard`. Macros need all four grants because their steps are opaque. Availability checks only require
the command grant. Other commands can still affect the project. Grant command access only to trusted clients.
