#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Read-only live routing check. Usage: python tests/live_host_selection.py <bridge>"""
import json
from pathlib import Path
import queue
import subprocess
import sys
import threading
import urllib.request

MESSAGE = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "cubase_status", "arguments": {}}}

def http(selector=""):
    headers = {"Content-Type": "application/json"}
    if selector:
        headers["X-Cubase-MCP-Host-Major"] = str(selector)
    request = urllib.request.Request("http://127.0.0.1:7720/mcp", json.dumps(MESSAGE).encode(), headers)
    with urllib.request.urlopen(request, timeout=15) as response:
        return json.load(response)

def stdio(bridge, selector):
    with subprocess.Popen([bridge, "--cubase", str(selector)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, text=True, encoding="utf-8") as process:
        replies = queue.Queue()
        def read():
            for line in process.stdout:
                value = json.loads(line)
                if value.get("id") == 1:
                    replies.put(value)
                    return
        threading.Thread(target=read, daemon=True).start()
        process.stdin.write(json.dumps(MESSAGE) + "\n")
        process.stdin.flush()
        try:
            return replies.get(timeout=20)
        finally:
            process.stdin.close()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()

if __name__ == "__main__":
    bridge = str(Path(sys.argv[1]).resolve())
    status = http()["result"]["structuredContent"]
    major = int(status["cubase"]["version"].split(".")[0])
    if sys.platform == "win32":
        assert status["cubase"]["major"] == major
    project = status["project"]
    assert project["open"] and type(project.get("count")) is int and project["count"] == 1, project
    unknown = major + 1000
    assert http(major)["result"]["structuredContent"]["connected"]
    assert http(unknown)["error"]["code"] == -32000
    routed = stdio(bridge, major)["result"]["structuredContent"]
    assert routed["connected"] and routed["project"]["id"] == project["id"]
    assert routed["project"]["count"] == project["count"]
    assert stdio(bridge, unknown)["error"]["code"] == -32000
    print(f"PASS HTTP and stdio accept the running host {major} and refuse a different, unknown selector {unknown}")
