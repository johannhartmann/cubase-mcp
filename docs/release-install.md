
## Install

### Windows

Check the installer signature for **Mayflower GmbH** and compare the SHA-256 hash with `SHA256SUMS`.
Quit Cubase, run **CubaseMCP-windows-x64-Setup.exe**, or **CubaseMCP-windows-arm64-Setup.exe** on Windows on Arm,
and select any clients to configure. The installer targets Cubase 16 and skips experimental Cubase 15.
Open a project and add **MCP for Cubase** under Project Plug-ins in the right zone.
Local applications have edit access by default. Setup offers a read-only option.
See the [Windows instructions](https://github.com/johannhartmann/cubase-mcp/blob/main/docs/windows.md).

### macOS

Requires Cubase 16 on a Mac with Apple silicon (tested with Pro, Artist and Elements; Expression Maps need Pro, see
[Cubase editions](https://github.com/johannhartmann/cubase-mcp/blob/main/docs/compatibility.md#cubase-editions)). Quit Cubase first.

- **Recommended, for all users:** download `CubaseMCP-macos-arm64.pkg` below (signed and notarized) and
  double-click it. The setup utility is optional: deselect it under **Customize**.
  It replaces a per-user installation (that copy goes to the Trash). To go back, install an earlier
  release's `.pkg`; to uninstall, see docs/install.md (Update and uninstall) in the repository.
- **For your user only, no admin rights:**

  ```bash
  curl -fsSL https://github.com/johannhartmann/cubase-mcp/releases/latest/download/install.sh | bash
  ```

  `--rollback` goes back to the version it replaced, `--uninstall` removes it, `--connect claude-code,codex,antigravity,gemini-cli`
  also adds the server to these clients, and `--skills` links the Agent Skills (both after the `.pkg` too).

Open a project before using the puzzle icon in the right zone. Choose **+ Add Extension > MCP for Cubase**.
Use the editor to pause access or choose the default. **Settings** opens the companion. Under **Permissions**,
review access, then under **Assistants** connect the app you want. Connecting all assistants at installation
is optional. Restart your assistant and open a new chat. See the
[Mac editor and troubleshooting guide](https://github.com/johannhartmann/cubase-mcp/blob/main/docs/companion.md#macos-controls).

Other connection options

- **Claude Code, Codex, ChatGPT, Gemini, Antigravity:** the plugin brings the connection and 32 Agent Skills. The steps for
  each: [Connect your assistant](https://github.com/johannhartmann/cubase-mcp/blob/main/docs/clients.md).
- **Streamable HTTP**, any other client: `http://127.0.0.1:7720/mcp`
- **stdio:** the bridge as a command, `/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio` (`.pkg`) or
  `~/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio` (`install.sh`; after the `.pkg` a link to the
  former).
- Claude Desktop: download `cubase-mcp.mcpb` below and open it. The setup utility does that too (Settings > Assistants).

Connecting each assistant: docs/clients.md; troubleshooting: the README, "If something does not work".

| File | What it is |
|---|---|
| `CubaseMCP-windows-x64-Setup.exe` | Windows x64 installer for the current user |
| `CubaseMCP-windows-x64.zip` | Windows x64 plug-in, bridge and PowerShell installer |
| `CubaseMCP-windows-arm64-Setup.exe` | Windows on Arm installer for the current user, for the native Arm version of Cubase |
| `CubaseMCP-windows-arm64.zip` | Windows on Arm plug-in, bridge and PowerShell installer |
| `CubaseMCP-macos-arm64.pkg` | Installer for all users, signed and notarized (only in releases built with the Developer ID certificates) |
| `install.sh` | Installer for the current user (checks `SHA256SUMS`; keeps the replaced version for `--rollback`; `--uninstall` removes it again) |
| `CubaseMCP-macos-arm64.zip` | Extension (`CubaseMCP.vst3`), stdio bridge and the setup utility (`Cubase MCP.app`); unpacked from a browser download, install it with `install.sh --from` so macOS does not quarantine it |
| `cubase-mcp.mcpb` | MCP bundle for Claude Desktop (the stdio bridge; the extension must be installed) |
| `cubase-mcp-plugin.zip` | The plugin as a file (the repository above has the same content) |
| `server.json` | Entry in the MCP Registry |
| `SHA256SUMS` | Checksums |
