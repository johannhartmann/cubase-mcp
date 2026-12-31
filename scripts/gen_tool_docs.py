#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate docs/tools.md from the server's tools/list.

    CUBASE_MCP_DEBUG=1 build/bin/Release/cubase-mcp-testhost 7799 &
    python3 scripts/gen_tool_docs.py http://127.0.0.1:7799/mcp > docs/tools.md
"""
import json
import sys
import urllib.request

URL = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:7799/mcp"


def rpc(method, params=None):
    body = {"jsonrpc": "2.0", "id": 1, "method": method, "params": params or {}}
    req = urllib.request.Request(URL, json.dumps(body).encode(), {"Content-Type": "application/json", "User-Agent": "gen_tool_docs"})  # own client name
    return json.load(urllib.request.urlopen(req))["result"]


def type_of(s):
    if "enum" in s:
        return " \\| ".join(f"`{v}`" for v in s["enum"])
    t = s.get("type", "any")
    if isinstance(t, list):
        t = " or ".join(t)
    if t == "array" and "items" in s:
        it = s["items"]
        return f"array of {'objects' if it.get('type') == 'object' else type_of(it)}"
    return t


def table(schema, prefix=""):
    rows = []
    req = set(schema.get("required", []))
    for name, s in schema.get("properties", {}).items():
        desc = s.get("description", "").replace("|", "\\|")
        rows.append(f"| `{prefix}{name}` | {type_of(s)} | {'yes' if name in req else ''} | {desc} |")
        items = s.get("items", {})
        if "properties" in items:
            rows += table(items, f"{prefix}{name}[].")
    return rows


init = rpc("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "gen_tool_docs", "version": "1"}})
tools = rpc("tools/list")["tools"]
out = ["# Tool reference", "",
       "Generated from `tools/list` by `scripts/gen_tool_docs.py`. See the [project and mixer guide](capabilities.md#project-and-mixer-workflows) for examples.", "",
       "## Server instructions", "", "> " + init["instructions"], "",
       "## Conventions", "",
       "- **Positions**: bar number (`1` = project start, `9.5` = middle of bar 9), `\"bar.beat.sixteenth.tick\"` "
       "(`\"5.3.1.0\"`, 120 ticks per sixteenth) or seconds (`\"12.5s\"`). Positions in results use the "
       "`bar.beat.sixteenth.tick` form.",
       "- **Durations** of notes and ranges are in beats (quarter notes).",
       "- **Pitches** are MIDI numbers or names, C3 = 60 (Cubase convention).",
       "- **Results** come as `structuredContent` and as JSON text. Failures have `isError: true`. For edits check `structuredContent.recovery` when present. An unknown outcome requires a fresh project read.",
       "- **Availability**: this reference includes optional tools. `sing_melody` is only listed by the server when Omnivocal is installed.",
       "- **Hints**: `read-only` tools change nothing. A `destructive` hint means a tool can overwrite or remove "
       "existing material; it does not say whether you can undo the change. Check the result's `recovery` field.",
       "",
       "| Recovery kind | Example |",
       "|---|---|",
       "| `undo` | `write_notes`: the `undo` tool with `steps` = `undo_steps`, or `revert_changes`, takes it back. |",
       "| `restore` | `set_mixer`: run the returned restoration call; this is not in Cubase's undo history. |",
       "| `lost` | `set_insert` with `discard: true`: the replaced plug-in's old settings cannot be reconstructed. |",
       "| `unknown` | `run_command`: recovery depends on the command; do not assume it can be undone. |",
       "", "## Overview", "", "| Tool | Title | Hints |", "|---|---|---|"]
for t in tools:
    a = t.get("annotations", {})
    hints = ", ".join(h for h, on in (("read-only", a.get("readOnlyHint")), ("destructive", a.get("destructiveHint")),
                                       ("idempotent", a.get("idempotentHint"))) if on)
    out.append(f"| [`{t['name']}`](#{t['name']}) | {t.get('title', '')} | {hints} |")
for t in tools:
    out += ["", f"## {t['name']}", "", f"**{t.get('title', '')}**", "", t["description"], ""]
    rows = table(t["inputSchema"])
    if rows:
        out += ["| Parameter | Type | Required | Description |", "|---|---|---|---|"] + rows
    else:
        out.append("No parameters.")
print("\n".join(out))
