#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Optional tool discovery against the isolated test host; no real plug-in files are touched."""
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request


def rpc(port, method, params=None, modern=False):
    args = dict(params or {})
    headers = {"Content-Type": "application/json"}
    if modern:
        args["_meta"] = {"io.modelcontextprotocol/protocolVersion": "2026-07-28"}
        headers.update({"MCP-Protocol-Version": "2026-07-28", "Mcp-Method": method})
        if method == "tools/call":
            headers["Mcp-Name"] = args["name"]
    req = urllib.request.Request(
        f"http://127.0.0.1:{port}/mcp",
        json.dumps({"jsonrpc": "2.0", "id": 1, "method": method, "params": args}).encode(),
        headers)
    with urllib.request.urlopen(req, timeout=10) as response:
        return json.load(response)["result"]


with tempfile.TemporaryDirectory(prefix="cubase-mcp-optional-") as temp:
    root = Path(temp)
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    env = dict(os.environ, CUBASE_MCP_TEST_PLUGIN_ROOT=temp)
    with open(root / "host.log", "w") as log:
        host = subprocess.Popen([sys.argv[1], str(port)], env=env, stdout=log, stderr=log)
        try:
            for attempt in range(100):
                if host.poll() is not None:
                    raise RuntimeError("test host exited")
                try:
                    rpc(port, "ping")
                    break
                except OSError:
                    time.sleep(0.05)
            else:
                raise RuntimeError("test host did not start")

            def expect(present, label):
                for modern in (False, True):
                    names = {t["name"] for t in rpc(port, "tools/list", modern=modern)["tools"]}
                    assert ("sing_melody" in names) == present, (label, modern, names)
                    assert {"write_notes", "list_plugins", "cubase_status"} <= names
                    if not present:
                        result = rpc(port, "tools/call", {"name": "sing_melody", "arguments": {"track": "unused"}}, modern)
                        assert result.get("isError"), result
                        assert "Omnivocal is not installed" in result["content"][0]["text"], result
                        assert "Nothing was changed" in result["content"][0]["text"], result
                print("ok  " + label)

            expect(False, "missing Omnivocal: hidden, cached calls refused on both protocol versions")
            bundle = root / "Yamaha" / "Omnivocal.vst3"
            module = bundle / "Contents" / "MacOS" / "Omnivocal"
            module.parent.mkdir(parents=True)
            expect(False, "empty bundle: hidden")
            module.write_bytes(b"fixture, never loaded")
            expect(True, "installed bundle: listed without a project")
            module.unlink()
            expect(False, "removed binary: hidden again, stale calls refused")
        finally:
            host.terminate()
            host.wait(timeout=10)
