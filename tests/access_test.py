#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""Access modes (issue #8) against the test host: starts its own host with a temporary HOME, so the user's real
~/Library/Application Support/cubase-mcp/access.json is never read or written.

    tests/access_test.py <testhost binary> <stdio bridge binary> <port>

The test host has no Cubase, so a call that is let through fails later with another error; a refusal by the
access mode says "Refused by" or "paused" and comes before anything runs."""
import json
import os
import subprocess
import sys
import time
import urllib.request
import tmpdirs  # removes its temp folders at exit

HOST, BRIDGE, PORT = sys.argv[1], sys.argv[2], int(sys.argv[3])
URL = f"http://127.0.0.1:{PORT}/mcp"
failures = 0


def report(ok, name, detail=""):
    global failures
    failures += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {name}" + (f": {detail}" if detail else ""))


def call(name, args=None, client="access-test"):
    body = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": name, "arguments": args or {}}}
    req = urllib.request.Request(URL, json.dumps(body).encode(), {"Content-Type": "application/json", "User-Agent": client})
    r = json.load(urllib.request.urlopen(req, timeout=30))["result"]
    return r.get("isError", False), r["content"][0]["text"], r.get("structuredContent")


def refused(name, args=None, client="access-test"):
    err, text, _ = call(name, args, client)
    return err and ("Refused by" in text or "paused" in text), text


home = tmpdirs.mkdtemp(prefix="cubase-mcp-access-")
cfg_dir = os.path.join(home, "Library", "Application Support", "cubase-mcp")
os.makedirs(cfg_dir)
cfg = os.path.join(cfg_dir, "access.json")


def write(obj, raw=None):
    with open(cfg, "w") as f:
        f.write(raw if raw is not None else json.dumps(obj))
    os.utime(cfg, (time.time(), time.time() + 1 + write.n))  # a new mtime even within the same second
    write.n += 1


write.n = 0

env = dict(os.environ, HOME=home)
env.pop("CUBASE_MCP_ACCESS", None)
host = subprocess.Popen([HOST, str(PORT)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
try:
    for _ in range(50):
        try:
            call("cubase_status")
            break
        except Exception:
            time.sleep(0.1)

    # no file: full, as before 1.0
    report(not refused("set_tempo", {"bpm": 120})[0], "no access.json: changes allowed (full)")
    _, _, st = call("cubase_status")
    report(st["access"]["mode"] == "full" and st["access"]["client"] == "access-test", "cubase_status reports mode and client",
           json.dumps(st["access"])[:200])

    write({"default": "observe"})
    r, text = refused("set_tempo", {"bpm": 120})
    report(r and "Nothing was changed" in text and "access.json" in text, "observe: a change is refused and says where to change it", text[:160])
    report(not refused("get_notes", {"track": 1})[0], "observe: reading is allowed")
    report(not refused("analyze_audio", {"from": 1, "to": 2})[0], "observe: listening (render, analysis) is allowed")
    report(not refused("list_changes")[0], "observe: the change history can be read")
    report(not refused("create_variations", {"track": 1, "variations": [{"kind": "revoice"}]})[0],
           "observe: proposing variations (revoice, combine) only reads")
    r, text = refused("create_variations", {"track": 1, "preview": ["var_0"], "revision": "rev_0"})
    report(r, "observe: a preview (written, rendered, undone) is a change", text[:120])
    report(not refused("review_passage", {"action": "check"})[0] and not refused("check_delivery", {"files": ["/nonexistent.wav"]})[0]
           and not refused("compare_structure", {"reference": "/nonexistent.wav"})[0]
           and not refused("export_delivery", {"versions": [{"name": "Full"}]})[0],
           "observe: reviews, structure comparison and delivery checks and previews are allowed (they change nothing)")
    report(not refused("render_contexts", {"views": [{"name": "Full"}], "from": 1, "to": 2})[0],
           "observe: render_contexts is allowed (it renders, restores solo and changes nothing)")
    # mix findings (issue #59): reviewing and previewing a whole-track experiment read; trying one is a change
    report(not refused("review_mix", {"tracks": [1, 2], "from": 1, "to": 5})[0], "observe: review_mix is allowed (it changes nothing)")
    report(not refused("try_mix_experiment", {"track": 1, "from": 1, "to": 2, "kind": "eq_cut", "band": "bass"})[0],
           "observe: the preview of a whole-track eq_cut experiment is allowed (nothing changes without confirm_whole_track)")
    report(refused("try_mix_experiment", {"track": 1, "from": 1, "to": 2})[0], "observe: a dip experiment is a change")
    report(refused("try_mix_experiment", {"track": 1, "from": 1, "to": 2, "kind": "eq_cut", "band": "bass", "confirm_whole_track": True})[0],
           "observe: a confirmed eq_cut experiment is a change")

    write({"default": "assist"})
    report(not refused("set_tempo", {"bpm": 120})[0], "assist: an undoable change is allowed")
    report(refused("run_command", {"command": "Edit/Undo"})[0], "assist: arbitrary Cubase commands need consent")
    report(refused("transport", {"action": "record"})[0], "assist: recording needs consent")
    report(not refused("transport", {"action": "play"})[0], "assist: playing is allowed")
    report(refused("set_instrument", {"track": 1, "plugin": None, "discard": True})[0], "assist: discard (settings thrown away) needs consent")
    write({"default": "assist", "allow": ["run_command"]})
    report(not refused("run_command", {"command": "Edit/Undo"})[0], "assist + allow run_command: allowed")
    report(refused("transport", {"action": "record"})[0], "assist + allow run_command: recording still needs consent")

    write({"default": "observe", "clients": {"trusted": "full", "trusted-but-careful": "assist", "revoked": "paused"}})
    report(not refused("run_command", {"command": "Edit/Undo"}, client="Trusted 1.2")[0], "a client by name prefix gets its own mode (full)")
    report(refused("run_command", {"command": "Edit/Undo"}, client="trusted-but-careful 3")[0], "the longest matching name wins (assist)")
    report(refused("set_tempo", {"bpm": 120}, client="someone")[0], "other clients get the default (observe)")
    r, text = refused("get_notes", {"track": 1}, client="revoked/1.0")
    report(r and "paused for this client" in text, "a revoked client may do nothing", text[:120])
    report(not call("cubase_status", client="revoked/1.0")[0], "a revoked client still sees cubase_status (to learn why)")

    write({"paused": True, "default": "full", "clients": {"trusted": "full"}})
    r, text = refused("get_notes", {"track": 1}, client="trusted")
    report(r and "paused by the user" in text, "paused: every client stops, reading included", text[:100])
    report(not call("diagnostics")[0], "paused: diagnostics still answer")

    write(None, raw="{ not json")
    _, _, st = call("cubase_status")
    report(refused("set_tempo", {"bpm": 120})[0] and "error" in st["access"], "a broken access.json falls back to observe, not full",
           st["access"].get("error", ""))

    for bad in ({"paused": "true"}, {"default": None}, {"default": 3}):
        write(bad)
        _, _, st = call("cubase_status")
        report(refused("set_tempo", {"bpm": 120})[0] and "error" in st["access"],
               f"access.json with a value of the wrong type {json.dumps(bad)}: observe, not a crash", st["access"].get("error", ""))

    write({"default": "assist"})
    for args in ({"discard": "true"}, {"discard": None}):
        err, text, _ = call("project_overview", args)
        report("Refused" not in text, f"assist: discard of the wrong type {json.dumps(args)} is no consent and no crash", text[:100])
    err, text, _ = call("transport", {"action": 1})
    report(err and "Refused" not in text, "assist: transport with a numeric action is an argument error, not a crash", text[:100])

    write({"default": "observe", "clients": {"stdio-access-test": "assist"}})
    # stdio bridge: the client is named by its initialize
    p = subprocess.Popen([BRIDGE, "--port", str(PORT)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    msgs = [{"jsonrpc": "2.0", "id": 1, "method": "initialize",
             "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "stdio-access-test", "version": "1"}}},
            {"jsonrpc": "2.0", "method": "notifications/initialized"},
            {"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": "set_tempo", "arguments": {"bpm": 120}}},
            {"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "run_command", "arguments": {"command": "Edit/Undo"}}}]
    out = {}
    for m in msgs:
        p.stdin.write(json.dumps(m) + "\n")
        p.stdin.flush()
        if "id" in m:
            line = json.loads(p.stdout.readline())
            out[line["id"]] = line
    p.stdin.close()
    p.wait(5)
    t2 = out[2]["result"]["content"][0]["text"]
    t3 = out[3]["result"]["content"][0]["text"]
    report("Refused" not in t2, "stdio: the client named in initialize gets its mode (assist allows set_tempo)", t2[:100])
    report("Refused" in t3 and "stdio-access-test" in t3, "stdio: and assist refuses run_command", t3[:140])

    # two bridges at once: each keeps its own name (the server used to tell bridges apart only by User-Agent,
    # the same for all, so the last initialize named both)
    def bridge(name):
        b = subprocess.Popen([BRIDGE, "--port", str(PORT)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        def ask(m):
            b.stdin.write(json.dumps(m) + "\n")
            b.stdin.flush()
            return json.loads(b.stdout.readline()) if "id" in m else None
        ask({"jsonrpc": "2.0", "id": 1, "method": "initialize",
             "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": name, "version": "1"}}})
        ask({"jsonrpc": "2.0", "method": "notifications/initialized"})
        return b, ask
    a1, ask1 = bridge("stdio-access-test")
    a2, ask2 = bridge("stdio-observer")
    t1 = ask1({"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": "set_tempo", "arguments": {"bpm": 120}}})["result"]["content"][0]["text"]
    t2 = ask2({"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": "set_tempo", "arguments": {"bpm": 120}}})["result"]["content"][0]["text"]
    report("Refused" not in t1 and "Refused" in t2 and "stdio-observer" in t2,
           "stdio: two bridges at once keep their own names and modes (assist / observe)", (t1[:80] + " | " + t2[:120]))
    for b in (a1, a2):
        b.stdin.close()
        b.wait(5)

    os.remove(cfg)
    report(not refused("set_tempo", {"bpm": 120})[0], "access.json removed: back to full")
finally:
    host.terminate()
    host.wait(5)

print(f"{failures} failure(s)")
sys.exit(1 if failures else 0)
