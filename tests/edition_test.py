#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""What the running Cubase edition lacks is refused with the reason, and only that (docs/compatibility.md).

    python3 tests/edition_test.py build/bin/Release/cubase-mcp-testhost 7810

Starts the test host with CUBASE_MCP_TEST_EDITION set (Cubase itself reads the edition from its menu): in Artist the
Expression Map tools refuse with the edition named, other tools run; in Pro and without an edition nothing is refused
for the edition. Standard library only.
"""
import json
import os
import subprocess
import sys
import time
import urllib.request

HOST_BIN = sys.argv[1] if len(sys.argv) > 1 else "build/bin/Release/cubase-mcp-testhost"
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 7810
failures = 0
EDITION_WORDS = "Expression Maps are a Cubase Pro feature"


def check(name, cond, detail=""):
    global failures
    failures += not cond
    print(f"{'ok  ' if cond else 'FAIL'} {name}{': ' + str(detail)[:200] if detail else ''}")


def call(name, args=None):
    body = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": name, "arguments": args or {}}}
    req = urllib.request.Request(f"http://127.0.0.1:{PORT}/mcp", json.dumps(body).encode(),
                                 {"Content-Type": "application/json", "Accept": "application/json, text/event-stream"})
    r = json.load(urllib.request.urlopen(req, timeout=30))["result"]
    return r.get("isError", False), r["content"][0]["text"]


def host(edition):
    env = dict(os.environ)
    env.pop("CUBASE_MCP_TEST_EDITION", None)
    if edition:
        env["CUBASE_MCP_TEST_EDITION"] = edition
    p = subprocess.Popen([HOST_BIN, str(PORT)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(100):
        try:
            call("cubase_status")
            return p
        except OSError:
            time.sleep(0.1)
    p.kill()
    raise SystemExit("test host did not start")


for edition in ("artist", "elements", "pro", None):
    p = host(edition)
    try:
        err, text = call("cubase_status")
        check(f"{edition}: cubase_status names the edition", not err and json.loads(text)["cubase"].get("edition") == edition, text[:120])
        limits = json.loads(text)["cubase"].get("limits", {}) if not err else {}
        want = {"elements": (8, 8, 48), "artist": (16, 8, None)}.get(edition, (16, 8, None))
        check(f"{edition or 'no edition'}: cubase_status gives the edition's limits",
              (limits.get("insert_slots"), limits.get("sends"), limits.get("tracks", {}).get("audio")) == want, str(limits))
        for tool, args in (("get_expression_maps", {}), ("set_expression_map", {"track": "x", "map": None})):
            err, text = call(tool, args)
            if edition in ("artist", "elements"):
                check(f"{edition}: {tool} refused, the edition named", err and EDITION_WORDS in text and
                      f"Cubase {edition.capitalize()}" in text and "Nothing was changed" in text, text)
            else:
                check(f"{edition or 'no edition'}: {tool} not refused for the edition", EDITION_WORDS not in text, text)
        err, text = call("list_commands", {"filter": "quantize", "limit": 1})
        check(f"{edition or 'no edition'}: a tool the edition has is not refused for it", EDITION_WORDS not in text, text)
    finally:
        p.terminate()
        p.wait(timeout=10)

print(f"\n{failures} failure(s)")
sys.exit(1 if failures else 0)
