#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""Tests for cubase-mcp-stdio, the stdio bridge, against a running server (the test host or Cubase).

    python3 tests/stdio_test.py build/bin/Release/cubase-mcp-stdio 7799

Checks the handshake era and the 2026-07-28 era through the bridge, concurrent requests, and the answers the bridge
gives on its own when nothing listens (initialize with an empty tool list, then tools/list_changed once the server
is up).
"""
import json
import os
import queue
import threading
import socket
import subprocess
import sys
import time

BRIDGE = sys.argv[1] if len(sys.argv) > 1 else "build/bin/Release/cubase-mcp-stdio"
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 7799
TESTHOST = os.path.join(os.path.dirname(BRIDGE), "cubase-mcp-testhost" + (".exe" if os.name == "nt" else ""))
META = "io.modelcontextprotocol/protocolVersion"
failures = 0


def check(name, ok, detail=""):
    global failures
    print(("ok   " if ok else "FAIL ") + name + ("" if ok else f"  {detail}"))
    if not ok:
        failures += 1


class Bridge:
    def __init__(self, port):
        self.p = subprocess.Popen([BRIDGE, "--port", str(port)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, bufsize=0)
        self.buf = b""
        # Windows select() can only wait on sockets. Read the anonymous pipe
        # in a thread so the same timeout and buffering checks work everywhere.
        self.chunks = queue.Queue()
        self.received = set()
        threading.Thread(target=self._pump, daemon=True).start()

    def _pump(self):
        while True:
            data = self.p.stdout.read(65536)
            self.chunks.put(data)
            if not data:
                return

    def send(self, msg):
        self.p.stdin.write((json.dumps(msg) + "\n").encode())

    def read(self, timeout=10):
        end = time.time() + timeout
        while b"\n" not in self.buf:
            left = end - time.time()
            if left <= 0:
                return None
            try:
                chunk = self.chunks.get(timeout=left)
            except queue.Empty:
                return None
            if not chunk:
                return None
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        msg = json.loads(line)
        self.received.add(msg.get("id"))
        return msg

    def request(self, msg, timeout=10):
        self.send(msg)
        while True:
            m = self.read(timeout)
            if m is None or m.get("id") == msg["id"]:
                return m

    def close(self):
        self.p.stdin.close()
        try:
            return self.p.wait(5)
        except subprocess.TimeoutExpired:
            self.p.kill()
            return None


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def main():
    v = subprocess.run([BRIDGE, "--version"], capture_output=True, text=True).stdout.strip()
    check("--version prints a version", len(v.split(".")) == 3, v)

    # handshake era
    b = Bridge(PORT)
    r = b.request({"jsonrpc": "2.0", "id": 1, "method": "initialize",
                   "params": {"protocolVersion": "2025-11-25", "capabilities": {},
                              "clientInfo": {"name": "stdio_test", "version": "1"}}})
    check("server display title", r and r.get("result", {}).get("serverInfo", {}).get("title") == "MCP for Cubase", r)
    check("initialize answered by the server", r and r.get("result", {}).get("serverInfo", {}).get("name") == "cubase-mcp", r)
    check("initialize negotiates 2025-11-25", r and r["result"].get("protocolVersion") == "2025-11-25", r)
    b.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
    # a deep message would overflow the bridge's recursion: refused as a parse error, the bridge lives on
    b.p.stdin.write(b"[" * 5000 + b"]" * 5000 + b"\n")
    m = b.read()
    check("a message nested 5000 deep: parse error, the bridge goes on", m and m.get("error", {}).get("code") == -32700 and b.p.poll() is None, m)
    # a cancellation that arrives before its request was sent: the request is not sent at all
    b.send({"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"requestId": 77}})
    time.sleep(0.2)
    b.send({"jsonrpc": "2.0", "id": 77, "method": "ping"})
    r = b.request({"jsonrpc": "2.0", "id": 78, "method": "ping"})
    check("cancelled before it went out: no answer for it, the next request answered", r and r.get("id") == 78 and 77 not in b.received, b.buf[:100])
    r = b.request({"jsonrpc": "2.0", "id": 2, "method": "tools/list"})
    tools = r.get("result", {}).get("tools", []) if r else []
    check("tools/list returns the tools", len(tools) > 20, r and str(r)[:200])
    r = b.request({"jsonrpc": "2.0", "id": "s3", "method": "tools/call", "params": {"name": "cubase_status", "arguments": {}}})
    check("tools/call cubase_status (string id)", r and "result" in r and r["id"] == "s3", r)
    r = b.request({"jsonrpc": "2.0", "id": 4, "method": "nope/unknown"})
    check("unknown method gives a JSON-RPC error", r and "error" in r, r)
    # concurrent requests: all answered, ids kept apart
    for i in range(10, 20):
        b.send({"jsonrpc": "2.0", "id": i, "method": "ping"})
    seen = set()
    for _ in range(10):
        m = b.read()
        if m:
            seen.add(m.get("id"))
    check("10 concurrent pings all answered", seen == set(range(10, 20)), seen)
    check("bridge exits when stdin closes", b.close() == 0)

    # 2026-07-28 era (stateless, version per request)
    b = Bridge(PORT)
    r = b.request({"jsonrpc": "2.0", "id": 1, "method": "server/discover", "params": {"_meta": {META: "2026-07-28"}}})
    check("server/discover (2026-07-28)", r and "result" in r, r)
    r = b.request({"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {"_meta": {META: "2026-07-28"}}})
    check("tools/list (2026-07-28)", r and len(r.get("result", {}).get("tools", [])) > 20, r and str(r)[:200])
    r = b.request({"jsonrpc": "2.0", "id": 3, "method": "tools/call",
                   "params": {"name": "cubase_status", "arguments": {}, "_meta": {META: "2026-07-28"}}})
    check("tools/call with Mcp-Name header (2026-07-28)", r and "result" in r, r)
    r = b.request({"jsonrpc": "2.0", "id": 4, "method": "tools/list", "params": {"_meta": {META: "1999-01-01"}}})
    check("unsupported version: the server's error comes through with the id", r and r.get("error") and r["id"] == 4, r)
    b.close()

    # nothing listening: the bridge answers itself, then announces the tools once a server is up
    port = free_port()
    b = Bridge(port)
    r = b.request({"jsonrpc": "2.0", "id": 1, "method": "initialize",
                   "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                              "clientInfo": {"name": "stdio_test", "version": "1"}}})
    res = r.get("result", {}) if r else {}
    check("offline: initialize answered by the bridge", res.get("protocolVersion") == "2025-06-18"
          and res.get("capabilities", {}).get("tools", {}).get("listChanged") is True, r)
    check("offline: instructions say how to start Cubase", "Cubase" in res.get("instructions", ""), res)
    r = b.request({"jsonrpc": "2.0", "id": 2, "method": "tools/list"})
    check("offline: empty tool list", r and r.get("result", {}).get("tools") == [], r)
    r = b.request({"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "project_overview", "arguments": {}}})
    check("offline: tools/call is a tool error that names Cubase",
          r and r.get("result", {}).get("isError") is True and "Cubase" in r["result"]["content"][0]["text"], r)
    host = None
    if os.path.exists(TESTHOST):
        host = subprocess.Popen([TESTHOST, str(port)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        m = b.read(timeout=10)
        check("tools/list_changed once the server is up", m and m.get("method") == "notifications/tools/list_changed", m)
        r = b.request({"jsonrpc": "2.0", "id": 4, "method": "tools/list"})
        check("tools/list now returns the tools", r and len(r.get("result", {}).get("tools", [])) > 20, r and str(r)[:200])
    b.close()
    if host:
        host.terminate()
        host.wait()

    print(f"\n{failures} failure(s)")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
