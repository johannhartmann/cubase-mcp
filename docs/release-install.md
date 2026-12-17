
## Install

Requires Cubase Pro 16 on a Mac with Apple silicon. Quit Cubase first.

- **For all users:** download `CubaseMCP-macos-arm64.pkg` below (when this release lists it: signed and notarized)
  and open it. It replaces a per-user installation (that copy goes to the Trash). To go back, install an earlier
  release's `.pkg`; to uninstall, see the README (Install).
- **For your user only, no admin rights:**

  ```bash
  curl -fsSL https://github.com/johannhartmann/cubase-mcp/releases/latest/download/install.sh | bash
  ```

  `--rollback` goes back to the version it replaced, `--uninstall` removes it.

Then start (or restart) Cubase, open the right zone and activate **Cubase MCP** among the Project Plug-ins, and
connect your client:

- **Claude Code:** `claude mcp add --scope user --transport http cubase-mcp http://127.0.0.1:7720/mcp`
- **Claude Desktop:** download `cubase-mcp.mcpb` below and open it.
- **Other clients:** Streamable HTTP at `http://127.0.0.1:7720/mcp`, or the stdio bridge as a command:
  `/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio` (`.pkg`) or
  `~/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio` (`install.sh`; after the `.pkg` a link to the
  former).

| File | What it is |
|---|---|
| `CubaseMCP-macos-arm64.pkg` | Installer for all users, signed and notarized (only in releases built with the Developer ID certificates) |
| `install.sh` | Installer for the current user (checks `SHA256SUMS`; keeps the replaced version for `--rollback`; `--uninstall` removes it again) |
| `CubaseMCP-macos-arm64.zip` | Extension (`CubaseMCP.vst3`), stdio bridge and the menu bar companion (`Cubase MCP.app`); unpacked from a browser download, install it with `install.sh --from` so macOS does not quarantine it |
| `cubase-mcp.mcpb` | MCP bundle for Claude Desktop (the stdio bridge; the extension must be installed) |
| `server.json` | Entry in the MCP Registry |
| `SHA256SUMS` | Checksums |
