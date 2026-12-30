# Minimal client for the MCP for Cubase debug tools (enable them first, see docs/internals.md).
# Usage from other scripts:  from insp import *;  I(action="describe", handle="context")
import json, os, urllib.request

URL = os.environ.get("CUBASE_MCP_URL", "http://127.0.0.1:7720/mcp")


def tool(name, args, timeout=60):
    req = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": name, "arguments": args}}
    http_req = urllib.request.Request(URL, json.dumps(req).encode(), {"Content-Type": "application/json"})
    r = json.load(urllib.request.urlopen(http_req, timeout=timeout))
    if "error" in r:
        raise RuntimeError(r["error"])
    r = r["result"]
    if "structuredContent" in r:
        return r["structuredContent"]
    t = r["content"][0]["text"]
    try:
        return json.loads(t)
    except ValueError:
        return {"raw": t}


def I(**kw):
    return tool("debug_inspect", kw)
