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


def call(name, args=None, client="access-test", key=None):
    body = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": name, "arguments": args or {}}}
    headers = {"Content-Type": "application/json", "User-Agent": client}
    if key:
        headers["X-Cubase-MCP-Key"] = key
    req = urllib.request.Request(URL, json.dumps(body).encode(), headers)
    r = json.load(urllib.request.urlopen(req, timeout=30))["result"]
    return r.get("isError", False), r["content"][0]["text"], r.get("structuredContent")


def refused(name, args=None, client="access-test", key=None):
    err, text, _ = call(name, args, client, key)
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

    # arguments are of their schema's type: a flag given as text is refused, not read as false (then really done)
    for name, args, field, expected in [
            ("export_midi", {"path": "x", "dry_run": "true"}, "dry_run", "boolean"),
            ("save_project", {"dry_run": 1}, "dry_run", "boolean"),
            ("set_tempo", {"bpm": "fast"}, "bpm", "number")]:
        err, text, data = call(name, args)
        report(err and "arguments." + field in text and expected in text and "type_error" not in text
               and (data or {}).get("recovery") == {"kind": "unchanged"},
               f"{name}: invalid {field} identifies its type and leaves state unchanged", text[:160])
    err, text, _ = call("export_midi", {"path": None, "dry_run": True})
    report("must be" not in text and "type_error" not in text, "null counts as left out, not as a wrong type", text[:160])

    write({"default": "observe"})
    r, text = refused("set_tempo", {"bpm": 120})
    report(r and "Nothing was changed" in text and "MCP for Cubase editor > Permissions" in text, "observe: a change is refused and says where to change it", text[:160])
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

    report(refused("save_project", {"copy": True})[0] and not refused("save_project", {"dry_run": True})[0],
           "observe: saving and copying are refused, asking where the project is saved is not")
    report(refused("export_midi", {"path": "x"})[0] and not refused("export_midi", {"path": "x", "dry_run": True})[0],
           "observe: writing a MIDI file is refused, its preview is not")

    report(refused("set_recording_setup", {"metronome": True})[0] and not refused("get_recording_setup", {})[0],
           "observe: arming and the metronome are refused, reading them is not")

    write({"default": "assist"})
    report(not refused("set_recording_setup", {"metronome": True})[0], "assist: preparing a recording is allowed (starting it is not)")
    report(not refused("set_tempo", {"bpm": 120})[0], "assist: an undoable change is allowed")
    report(refused("run_command", {"category": "Edit", "name": "Undo"})[0], "assist: arbitrary Cubase commands need consent")
    report(refused("transport", {"action": "record"})[0], "assist: recording needs consent")
    report(not refused("transport", {"action": "play"})[0], "assist: playing is allowed")
    report(refused("set_instrument", {"track": 1, "plugin": None, "discard": True})[0], "assist: discard (settings thrown away) needs consent")
    report(refused("save_project", {})[0], "assist: saving over the project's file needs consent")
    report(not refused("save_project", {"copy": True})[0] and not refused("save_project", {"dry_run": True})[0],
           "assist: a copy of the project and the question where it is saved are allowed")
    write({"default": "assist", "allow": ["save"]})
    report(not refused("save_project", {})[0], "assist + allow save: allowed")
    write({"default": "assist", "allow": ["run_command"]})
    report(not refused("run_command", {"category": "Edit", "name": "Undo"})[0], "assist + allow run_command: allowed")
    report(refused("transport", {"action": "record"})[0], "assist + allow run_command: recording still needs consent")

    def command_denied(category, name, **more):
        return refused("run_command", dict(category=category, name=name, **more))[0]

    for cat, cmd in [("File", "Save"), ("File", "Revert"), ("Transport", "Record"), ("Macro", "Zoom to Project")]:
        report(command_denied(cat, cmd), f"assist: run_command alone does not grant {cat}/{cmd}")
    report(not command_denied("Edit", "Split at Cursor"), "ordinary commands still allowed")
    report(not command_denied("File", "Save", check_only=True), "checking availability does not save")
    write({"default": "assist", "allow": ["run_command", "save"]})
    report(not command_denied("File", "Save") and command_denied("Transport", "Record"), "save is separate from record")
    write({"default": "assist", "allow": ["run_command", "save", "record", "discard"]})
    report(not command_denied("Macro", "Zoom to Project"), "macros require all grants")

    K1, K2 = "k" * 8 + "0123456789abcdef", "c" * 8 + "fedcba9876543210"
    # #140: the check inside a running call must honor the same grant as admission.
    write({"default": "paused", "clients": {"trusted": "full"}, "keys": {"trusted": K1}})
    err, text, data = call("wait_for_event", {"timeout_s": 1}, client="Trusted 1.2", key=K1)
    report(not err and (data or {}).get("timed_out"), "a keyed client can wait with a paused default", text[:120])
    report(refused("wait_for_event", {"timeout_s": 1}, client="Trusted 1.2")[0], "no key means no wait")
    report(refused("export_mix", {"from": 3, "to": 5}, client="Trusted 1.2", key=K2)[0], "wrong key means no export")

    write({"default": "observe", "clients": {"trusted": "full", "trusted-but-careful": "assist", "revoked": "paused"},
           "keys": {"trusted": K1, "trusted-but-careful": K2}})
    report(not refused("run_command", {"category": "Edit", "name": "Undo"}, client="Trusted 1.2", key=K1)[0], "a client by name prefix gets its own mode (full), with its key")
    report(refused("run_command", {"category": "Edit", "name": "Undo"}, client="trusted-but-careful 3", key=K2)[0], "the longest matching name wins (assist)")
    # a name is what the client says: alone it never raises a client above the default
    r, text = refused("set_tempo", {"bpm": 120}, client="Trusted 1.2")
    report(r and "X-Cubase-MCP-Key" in text, "a trusted name without its key gets the default (observe), and is told why", text[:240])
    report(refused("set_tempo", {"bpm": 120}, client="Trusted 1.2", key=K2)[0], "another client's key does not prove the name")
    report(refused("set_tempo", {"bpm": 120}, client="Trusted 1.2", key=K1[:-1] + "x")[0], "a wrong key gets the default")
    _, _, st = call("cubase_status", client="Trusted 1.2")
    report(st["access"]["mode"] == "observe" and "unproven" in st["access"], "cubase_status says the mode needs the key",
           json.dumps(st["access"])[:200])
    write({"default": "observe", "clients": {"trusted": "full"}, "keys": {"trusted": "short"}})
    report(refused("set_tempo", {"bpm": 120}, client="Trusted 1.2", key="short")[0], "a key shorter than 16 characters proves nothing")
    write({"default": "observe", "clients": {"trusted": "full", "trusted-but-careful": "assist", "revoked": "paused"},
           "keys": {"trusted": K1, "trusted-but-careful": K2}})
    report(refused("set_tempo", {"bpm": 120}, client="someone")[0], "other clients get the default (observe)")
    r, text = refused("get_notes", {"track": 1}, client="revoked/1.0")
    report(r and "paused for this client" in text, "a revoked client may do nothing", text[:120])
    report(not call("cubase_status", client="revoked/1.0")[0], "a revoked client still sees cubase_status (to learn why)")

    for clients in ({"access-test": 3}, {"access-test": None}, ["access-test"], "full"):
        write({"default": "full", "clients": clients})
        report(refused("set_tempo", {"bpm": 120})[0], "invalid client policy cannot inherit full access", str(clients))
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

    SK = "s" * 8 + "0123456789abcdef"
    write({"default": "observe", "clients": {"stdio-access-test": "assist"}, "keys": {"stdio-access-test": SK}})
    os.environ["CUBASE_MCP_KEY"] = SK  # the bridges below send it (the observer's name has no entry: observe)
    # stdio bridge: the client is named by its initialize
    p = subprocess.Popen([BRIDGE, "--port", str(PORT)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    msgs = [{"jsonrpc": "2.0", "id": 1, "method": "initialize",
             "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "stdio-access-test", "version": "1"}}},
            {"jsonrpc": "2.0", "method": "notifications/initialized"},
            {"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": "set_tempo", "arguments": {"bpm": 120}}},
            {"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "run_command", "arguments": {"category": "Edit", "name": "Undo"}}}]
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

    os.environ.pop("CUBASE_MCP_KEY", None)
    # a bridge without the key: the name in its initialize alone does not give it assist
    b = subprocess.Popen([BRIDGE, "--port", str(PORT)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    for m in ({"jsonrpc": "2.0", "id": 1, "method": "initialize",
               "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "stdio-access-test", "version": "1"}}},
              {"jsonrpc": "2.0", "method": "notifications/initialized"},
              {"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": "set_tempo", "arguments": {"bpm": 120}}}):
        b.stdin.write(json.dumps(m) + "\n")
    b.stdin.flush()
    answers = [json.loads(b.stdout.readline()) for _ in range(2)]
    t3 = [a for a in answers if a.get("id") == 2][0]["result"]["content"][0]["text"]
    report("Refused" in t3 and "X-Cubase-MCP-Key" in t3, "stdio without CUBASE_MCP_KEY: the name alone gets the default", t3[:160])
    b.stdin.close()
    b.wait(5)

    # the debug tools: only the user switches them on, never a client through a tool
    write({"default": "full"})
    sup = os.path.join(home, "Library", "Application Support", "cubase-mcp")
    for tool_name, args in (("export_delivery", {"folder": os.path.join(sup, "debug"), "confirm": True, "from": 1, "to": 2, "versions": [{"name": "Final"}]}),
                            ("check_delivery", {"files": ["/nonexistent.wav"], "encode": ["aac"], "preview_folder": os.path.join(sup, "debug")})):
        err, text, _ = call(tool_name, args)
        report("own settings folder" in text and not os.path.exists(os.path.join(sup, "debug")),
               f"{tool_name} cannot write into cubase-mcp's settings folder (no debug switch made)", text[:160])
    err, text, _ = call("export_delivery", {"folder": os.path.join(sup, "x", "..", "debug"), "confirm": True, "from": 1, "to": 2, "versions": [{"name": "Final"}]})
    report("own settings folder" in text, "... nor by a path with '..'", text[:120])
    os.makedirs(os.path.join(sup, "debug"))
    listed = lambda: [t["name"] for t in json.load(urllib.request.urlopen(urllib.request.Request(
        URL, json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/list"}).encode(),
        {"Content-Type": "application/json"}), timeout=30))["result"]["tools"]]
    report("debug_inspect" not in listed(), "a folder named debug does not switch the debug tools on")
    os.rmdir(os.path.join(sup, "debug"))
    open(os.path.join(sup, "debug"), "w").close()
    report("debug_inspect" in listed(), "the user's file does")
    write({"default": "observe", "clients": {"dbg": "assist"}, "keys": {"dbg": K1}})
    r, text = refused("debug_inspect", {"action": "roots"})
    report(r and "mode full" in text, "observe: the debug tools are refused", text[:120])
    report(refused("debug_inspect", {"action": "roots"}, client="dbg", key=K1)[0], "assist: the debug tools are refused too")
    os.remove(os.path.join(sup, "debug"))
    # observe may listen, but not write into the user's folders
    out = tmpdirs.mkdtemp(prefix="cubase-mcp-out-")
    r, text = refused("export_delivery", {"folder": out, "confirm": True, "from": 1, "to": 2, "versions": [{"name": "Final"}]})
    report(r and "writes files" in text, "observe: export_delivery (confirm) is refused", text[:120])
    report(not refused("export_delivery", {"folder": out, "from": 1, "to": 2, "versions": [{"name": "Final"}]})[0], "observe: its preview is allowed")
    report(refused("check_delivery", {"files": ["/x.wav"], "encode": ["aac"], "preview_folder": out})[0],
           "observe: check_delivery writing previews into a folder of the client's choosing is refused")
    report(not refused("check_delivery", {"files": ["/x.wav"], "encode": ["aac"]})[0], "observe: check_delivery into its own cache is allowed")

    os.remove(cfg)
    report(not refused("set_tempo", {"bpm": 120})[0], "access.json removed: back to full")
finally:
    host.terminate()
    host.wait(5)

print(f"{failures} failure(s)")
sys.exit(1 if failures else 0)
