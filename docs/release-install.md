
## Install

Requires Cubase 16 on a Mac with Apple silicon (tested with Pro, Artist and Elements; Expression Maps need Pro, see
[Cubase editions](https://github.com/johannhartmann/cubase-mcp/blob/main/docs/compatibility.md#cubase-editions)). Quit Cubase first.

- **Recommended, for all users:** download `CubaseMCP-macos-arm64.pkg` below (signed and notarized) and
  double-click it. The menu bar app is optional: deselect it under **Customize**.
  It replaces a per-user installation (that copy goes to the Trash). To go back, install an earlier
  release's `.pkg`; to uninstall, see the README (Install).
- **For your user only, no admin rights:**

  ```bash
  curl -fsSL https://github.com/johannhartmann/cubase-mcp/releases/latest/download/install.sh | bash
  ```

  `--rollback` goes back to the version it replaced, `--uninstall` removes it, `--connect claude-code,codex`
  also adds the server to Claude Code and Codex (after the `.pkg` too: then it only connects).

Then start (or restart) Cubase, open the right zone and activate **Cubase MCP** among the Project Plug-ins, and
connect your client:

- **Streamable HTTP:** `http://127.0.0.1:7720/mcp`
- **stdio:** the bridge as a command, `/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio` (`.pkg`) or
  `~/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio` (`install.sh`; after the `.pkg` a link to the
  former).
- Examples: Claude Code, `claude mcp add --scope user --transport http cubase-mcp http://127.0.0.1:7720/mcp`;
  Codex, `codex mcp add cubase-mcp --url http://127.0.0.1:7720/mcp`;
  Claude Desktop, download `cubase-mcp.mcpb` below and open it. The menu bar companion (Connect) sets these up.

Configuration snippets, the Agent Skills (in the source repository, `.agents/skills/`) and troubleshooting: see the
README.

| File | What it is |
|---|---|
| `CubaseMCP-macos-arm64.pkg` | Installer for all users, signed and notarized (only in releases built with the Developer ID certificates) |
| `install.sh` | Installer for the current user (checks `SHA256SUMS`; keeps the replaced version for `--rollback`; `--uninstall` removes it again) |
| `CubaseMCP-macos-arm64.zip` | Extension (`CubaseMCP.vst3`), stdio bridge and the menu bar companion (`Cubase MCP.app`); unpacked from a browser download, install it with `install.sh --from` so macOS does not quarantine it |
| `cubase-mcp.mcpb` | MCP bundle for Claude Desktop (the stdio bridge; the extension must be installed) |
| `server.json` | Entry in the MCP Registry |
| `SHA256SUMS` | Checksums |
