# SPDX-License-Identifier: Apache-2.0
"""Exercise the standalone MCP listener, fault latch and teardown with a pending connection."""
import json
import socket
import subprocess
import sys
import time
import urllib.request


def call(name, args):
    data = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": name, "arguments": args}}
    request = urllib.request.Request(f"http://127.0.0.1:{port}/mcp", json.dumps(data).encode(),
                                     {"Content-Type": "application/json"})
    with urllib.request.urlopen(request, timeout=2) as response:
        return json.load(response)["result"]


with socket.socket() as busy:
    busy.bind(("127.0.0.1", 0))
    busy.listen()
    port = busy.getsockname()[1]
    host = subprocess.Popen([sys.argv[1], str(port), "--lifecycle"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    try:
        time.sleep(0.5)
        busy.close()
        deadline = time.monotonic() + 16
        while True:
            try:
                status = call("cubase_status", {})
                break
            except OSError:
                if time.monotonic() >= deadline or host.poll() is not None:
                    raise
                time.sleep(0.2)
        assert not status.get("isError"), status
        host.stdin.write(b"f")
        host.stdin.flush()
        assert host.stdout.readline().strip() == b"ready"
        assert call("cubase_status", {})["structuredContent"]["restart_required"]
        result = call("set_tempo", {"bpm": 120})
        assert result["isError"] and result["structuredContent"]["recovery"]["kind"] == "unchanged", result
        with socket.create_connection(("127.0.0.1", port), timeout=2) as pending:
            pending.sendall(b"POST /mcp HTTP/1.1\r\n")
            time.sleep(0.1)
            host.stdin.write(b"q")
            host.stdin.flush()
            assert host.wait(timeout=5) == 0
    finally:
        if host.poll() is None:
            host.kill()
            host.wait()
print("PASS listener retry, restart-required refusal and shutdown with pending client")
