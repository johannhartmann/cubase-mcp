# Security

MCP for Cubase runs inside Cubase and accepts requests on `127.0.0.1:7720` only. It rejects requests with a
non-local `Host` or `Origin` header and requests browsers mark as coming from a page, so web pages cannot reach it.
Local programs on macOS and Windows can reach the listener. The default permissions apply unless a client has a more specific policy.
What each client may do is set in `access.json` ([docs/permissions.md](docs/permissions.md)), which no tool can write. A client
names itself: a mode above the default needs the client's key from that file, so a client that only speaks MCP
cannot take another's rights; a program that reads your files can. Events tell every client that is not paused what
the user and other clients did in the open project (track names, change sets, client names). The debug tools that can call arbitrary code are off
unless the user enables them, and then only for clients in the mode `full` ([docs/architecture.md](docs/architecture.md#security)).

Please report vulnerabilities privately through
[GitHub's security advisories](https://github.com/johannhartmann/cubase-mcp/security/advisories/new), not in a public
issue. If that form is not available, open an issue that asks for a private contact, without details.
