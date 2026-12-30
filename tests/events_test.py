#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""Events against the test host (no Cubase): the journal is fed with debug_event, then read the ways clients read it:
since_your_last_call in tool results, get_events, wait_for_event, and the Events extension (SEP-3415) on the
2026-07-28 endpoint (events/list, events/poll, events/stream), over HTTP and through the stdio bridge. Starts its own
host with debug tools on and a temporary HOME.

    tests/events_test.py <testhost binary> <stdio bridge binary> <port>"""
import json
import os
import select
import socket
import subprocess
import sys
import threading
import time
import urllib.request
import tmpdirs  # removes its temp folders at exit

HOST, BRIDGE, PORT = sys.argv[1], sys.argv[2], int(sys.argv[3])
URL = f"http://127.0.0.1:{PORT}/mcp"
V = "2026-07-28"
failures = 0


def report(ok, name, detail=""):
    global failures
    failures += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {name}" + (f": {detail}" if detail else ""))


def meta(client):
    return {"io.modelcontextprotocol/protocolVersion": V,
            "io.modelcontextprotocol/clientInfo": {"name": client, "version": "1"},
            "io.modelcontextprotocol/clientCapabilities": {"extensions": {"io.modelcontextprotocol/events": {}}}}


def rpc(method, params=None, client="ev-a", name=None, timeout=30):
    params = dict(params or {})
    params["_meta"] = meta(client)
    body = {"jsonrpc": "2.0", "id": 1, "method": method, "params": params}
    h = {"Content-Type": "application/json", "Accept": "application/json, text/event-stream", "MCP-Protocol-Version": V,
         "Mcp-Method": method}
    if name is not None:
        h["Mcp-Name"] = name
    req = urllib.request.Request(URL, json.dumps(body).encode(), h)
    return json.load(urllib.request.urlopen(req, timeout=timeout))


def tool(name, args=None, client="ev-a"):
    r = rpc("tools/call", {"name": name, "arguments": args or {}}, client, name)["result"]
    return r.get("isError", False), r["content"][0]["text"], r.get("structuredContent") or {}


def emit(name, data=None, origin="user"):
    return tool("debug_event", {"name": name, "data": data or {}, "origin": origin}, client="ev-injector")[2]


class Stream:
    """events/stream over a raw socket: SSE messages arrive one by one; close() cancels."""

    def __init__(self, params, client="ev-a", rid=7):
        p = dict(params)
        p["_meta"] = meta(client)
        body = json.dumps({"jsonrpc": "2.0", "id": rid, "method": "events/stream", "params": p}).encode()
        self.s = socket.create_connection(("127.0.0.1", PORT))
        head = (f"POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:{PORT}\r\nContent-Type: application/json\r\n"
                f"Accept: application/json, text/event-stream\r\nMCP-Protocol-Version: {V}\r\nMcp-Method: events/stream\r\n"
                f"Mcp-Name: {params.get('name', '')}\r\nContent-Length: {len(body)}\r\nConnection: close\r\n\r\n")
        self.s.sendall(head.encode() + body)
        self.buf = b""
        self.headers = None

    def next(self, timeout=5):
        end = time.time() + timeout
        while True:
            if self.headers is None and b"\r\n\r\n" in self.buf:
                self.headers, self.buf = self.buf.split(b"\r\n\r\n", 1)
            if self.headers is not None and b"\n\n" in self.buf:
                ev, self.buf = self.buf.split(b"\n\n", 1)
                data = "".join(l[5:].strip() for l in ev.decode().split("\n") if l.startswith("data:"))
                return json.loads(data) if data else None
            left = end - time.time()
            if left <= 0:
                return None
            r, _, _ = select.select([self.s], [], [], left)
            if not r:
                return None
            chunk = self.s.recv(65536)
            if not chunk:
                return None
            self.buf += chunk

    def close(self):
        self.s.close()


home = tmpdirs.mkdtemp(prefix="cubase-mcp-events-")
env = dict(os.environ, HOME=home, CUBASE_MCP_DEBUG="1")
env.pop("CUBASE_MCP_ACCESS", None)
host = subprocess.Popen([HOST, str(PORT)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
try:
    for _ in range(50):
        try:
            tool("cubase_status")
            break
        except Exception:
            time.sleep(0.1)

    # --- discovery ---
    d = rpc("server/discover")["result"]
    report("io.modelcontextprotocol/events" in d["capabilities"].get("extensions", {}), "server/discover declares the Events extension",
           json.dumps(d["capabilities"]))
    lst = rpc("events/list")["result"]
    names = [e["name"] for e in lst["events"]]
    report(lst["resultType"] == "complete" and names == ["project.edited", "project.opened", "project.closed", "selection.changed", "mixer.changed", "transport.started", "transport.stopped", "render.finished"],
           "events/list: the five event types", str(names))
    report(all(set(e["delivery"]) == {"poll", "push"} and "inputSchema" in e and "payloadSchema" in e for e in lst["events"]),
           "every type: poll and push, input and payload schema")

    # --- tool results: since_your_last_call ---
    tool("cubase_status", client="ev-a")  # first call: starts at now, no backlog
    emit("project.edited", {"by": "user", "summary": "The user edited \"Song\" in Cubase: Keys", "tracks": [{"id": "trk_1", "name": "Keys", "change": "changed"}]})
    emit("selection.changed", {"empty": False, "summary": "The user selected 1 part(s)"})
    emit("selection.changed", {"empty": False, "summary": "The user selected 2 part(s)"})
    emit("project.edited", {"by": "client", "summary": "ev-a: own change"}, origin="ev-a 1")
    _, text, st = tool("cubase_status", client="ev-a")
    since = st.get("since_your_last_call", {})
    sums = [e["summary"] for e in since.get("events", [])]
    report(sums == ["The user edited \"Song\" in Cubase: Keys", "The user selected 2 part(s)"],
           "a result lists the user's edit and the latest selection, not the client's own change", str(sums))
    report("Since your last call" in since.get("note", "") and "Keys" in since.get("note", ""), "with a one-line note", since.get("note", ""))
    _, _, st = tool("cubase_status", client="ev-a")
    report("since_your_last_call" not in st, "the next result: nothing new")
    tool("cubase_status", client="ev-n")
    for i in range(15):
        emit("project.edited", {"by": "user", "summary": f"n{i}"})
    _, _, st = tool("cubase_status", client="ev-n")
    since = st.get("since_your_last_call", {})
    sums = [e["summary"] for e in since.get("events", [])]
    report(sums[-1:] == ["n14"] and sums[:1] == ["n3"] and since.get("more") == 3,
           "more than 12 since the last call: the newest are listed, the oldest counted", str(sums) + " more " + str(since.get("more")))
    _, _, st = tool("cubase_status", client="ev-b")
    report("since_your_last_call" not in st, "a new client starts at now (no backlog)")
    err, text, _ = tool("get_notes", {"track": 1}, client="ev-b")
    emit("project.opened", {"project": {"id": "prj_2", "name": "Other"}, "summary": "\"Other\" is now the open project"})
    err, text, _ = tool("get_notes", {"track": 1}, client="ev-b")
    report(err and "Since your last call: \"Other\" is now the open project" in text, "an error result carries the note too", text[-120:])

    # --- get_events ---
    _, _, g = tool("get_events", {"limit": 3}, client="ev-c")
    report(len(g["events"]) == 3 and g["events"][-1]["type"] == "project.opened" and g["cursor"], "get_events: the latest events", json.dumps(g)[:200])
    cur = g["cursor"]
    _, _, g2 = tool("get_events", {"cursor": cur}, client="ev-c")
    report(g2["events"] == [] and "nothing new" in g2.get("note", ""), "get_events with a cursor: nothing new yet")
    emit("render.finished", {"tool": "export_mix", "file": "/tmp/x.wav", "summary": "ev-d rendered 9-17 (export_mix)"}, origin="ev-d 1")
    _, _, g3 = tool("get_events", {"cursor": cur, "types": ["render.finished"]}, client="ev-c")
    report([e["type"] for e in g3["events"]] == ["render.finished"] and g3["events"][0]["file"] == "/tmp/x.wav", "get_events: by type after a cursor")
    # issue #35: compare_reference with 'file' only reads two existing files: no render.finished
    import math, struct, wave
    wavs = []
    for i, f in enumerate((440.0, 660.0)):
        path = os.path.join(home, f"tone-{i}.wav")
        with wave.open(path, "wb") as w:
            w.setnchannels(2); w.setsampwidth(2); w.setframerate(44100)
            w.writeframes(b"".join(struct.pack("<hh", v, v) for v in
                                   (int(8000 * math.sin(2 * math.pi * f * n / 44100)) for n in range(44100))))
        wavs.append(path)
    _, _, before = tool("get_events", {"cursor": g3["cursor"], "types": ["render.finished"]}, client="ev-c")
    err, text, cr = tool("compare_reference", {"file": wavs[0], "reference": wavs[1]}, client="ev-c")
    _, _, after = tool("get_events", {"cursor": before["cursor"], "types": ["render.finished"]}, client="ev-c")
    report(not err and "mix" in cr and after["events"] == [], "compare_reference of two existing files: no render.finished",
           (text if err else json.dumps(after))[:200])
    err, text, _ = tool("compare_reference", {"file": wavs[0], "reference": "/nonexistent/ref.wav"}, client="ev-c")
    _, _, after2 = tool("get_events", {"cursor": after["cursor"], "types": ["render.finished"]}, client="ev-c")
    report(err and after2["events"] == [], "a failed compare_reference: no render.finished", json.dumps(after2)[:200])
    for w_ in wavs:
        os.remove(w_)
    ch = [{"id": "trk_1", "track": "Bass", "changes": {"eq": [{"band": 2, "what": "gain_db", "from": 0, "to": 3}]}}]
    emit("mixer.changed", {"channels": ch, "may_conflict_with": ["cs_1"], "summary": "The user changed the mixer in Cubase: Bass EQ band 2 gain_db 3"})
    _, _, g5 = tool("get_events", {"cursor": g3["cursor"], "types": ["mixer.changed"]}, client="ev-c")
    report(g5["events"] and g5["events"][0].get("channels") == ch and g5["events"][0]["may_conflict_with"] == ["cs_1"],
           "get_events: mixer.changed with what changed per channel", json.dumps(g5)[:200])
    err, text, _ = tool("get_events", {"types": ["nope"]}, client="ev-c")
    report(err and "arguments.types[0] must be one of" in text and "project.edited" in text, "an unknown type is refused", text[:100])
    _, _, g4 = tool("get_events", {"cursor": "deadbeef-5"}, client="ev-c")
    report("truncated" in g4, "a cursor from an earlier run: truncated", json.dumps(g4)[:150])
    t0 = time.time()
    _, _, w = tool("wait_for_event", {"cursor": "deadbeef-5", "timeout_s": 5}, client="ev-c")
    report(w.get("timed_out") is False and "truncated" in w and time.time() - t0 < 2,
           "wait_for_event with a cursor of an earlier run returns what is kept (it used to wait forever)", json.dumps(w)[:150])

    # --- wait_for_event ---
    t0 = time.time()
    _, _, w = tool("wait_for_event", {"timeout_s": 1}, client="ev-c")
    report(w.get("timed_out") is True and 0.9 < time.time() - t0 < 3, "wait_for_event: times out", json.dumps(w)[:120])
    threading.Timer(0.7, lambda: emit("selection.changed", {"empty": True, "summary": "The user cleared the selection"})).start()
    t0 = time.time()
    _, _, w = tool("wait_for_event", {"timeout_s": 10, "types": ["selection.changed"]}, client="ev-c")
    report(w.get("timed_out") is False and w["events"][0]["summary"] == "The user cleared the selection" and time.time() - t0 < 3,
           "wait_for_event returns when the user acts", f"{time.time() - t0:.1f} s")
    threading.Timer(0.5, lambda: emit("project.edited", {"by": "client", "summary": "own"}, origin="ev-c 1")).start()
    threading.Timer(1.0, lambda: emit("project.closed", {"project": {"id": "prj_2"}, "summary": "closed"})).start()
    _, _, w = tool("wait_for_event", {"timeout_s": 10}, client="ev-c")
    report([e["type"] for e in w.get("events", [])] == ["project.closed"], "wait_for_event ignores the client's own change", json.dumps(w)[:200])

    # --- events/poll ---
    p = rpc("events/poll", {"name": "project.edited", "arguments": {}, "cursor": None}, name="project.edited")["result"]
    report(p["events"] == [] and p["cursor"] and p["truncated"] is False and p["hasMore"] is False and p["nextPollMs"] >= 1000,
           "events/poll with cursor null: from now", json.dumps(p))
    c = p["cursor"]
    emit("project.edited", {"by": "user", "summary": "u1"})
    emit("project.edited", {"by": "client", "summary": "other client"}, origin="ev-z 1")
    emit("project.edited", {"by": "client", "summary": "mine"}, origin="ev-a 1")
    emit("selection.changed", {"empty": True, "summary": "s"})
    p = rpc("events/poll", {"name": "project.edited", "cursor": c}, name="project.edited")["result"]
    got = [e["data"]["summary"] for e in p["events"]]
    report(got == ["u1", "other client"], "poll: this type, not the client's own", str(got))
    ev = p["events"][0]
    report(ev["eventId"].startswith("evt_") and ev["name"] == "project.edited" and ev["timestamp"].endswith("Z") and "data" in ev,
           "occurrence: eventId, name, timestamp, data", json.dumps(ev)[:200])
    p2 = rpc("events/poll", {"name": "project.edited", "arguments": {"by": "user"}, "cursor": c}, name="project.edited")["result"]
    report([e["data"]["summary"] for e in p2["events"]] == ["u1"], "poll with by: user")
    p3 = rpc("events/poll", {"name": "project.edited", "arguments": {"include_own": True}, "cursor": c}, name="project.edited")["result"]
    report(len(p3["events"]) == 3, "poll with include_own")
    p4 = rpc("events/poll", {"name": "project.edited", "cursor": p["cursor"]}, name="project.edited")["result"]
    report(p4["events"] == [], "poll from the returned cursor: nothing again")
    e = rpc("events/poll", {"name": "nope"}, name="nope")
    report(e.get("error", {}).get("code") == -32023, "unknown event: NotFound -32023", json.dumps(e))
    e = rpc("events/poll", {"name": "project.edited", "arguments": {"by": "robot"}}, name="project.edited")
    report(e.get("error", {}).get("code") == -32602, "bad arguments: -32602", json.dumps(e))
    try:
        rpc("events/poll", {"name": "project.edited"}, name="other.name")
        report(False, "Mcp-Name must match params.name")
    except urllib.error.HTTPError as x:
        report(x.code == 400, "Mcp-Name must match params.name", str(x.code))
    p5 = rpc("events/poll", {"name": "project.edited", "cursor": "abc-1"}, name="project.edited")["result"]
    report(p5["truncated"] is True and len(p5["events"]) >= 1,
           "poll with a cursor of an earlier run: truncated, from the oldest event kept (as documented)", json.dumps(p5)[:200])

    # --- events/stream ---
    s = Stream({"name": "selection.changed", "cursor": None, "heartbeatMs": 5000})
    a = s.next()
    report(a and a["method"] == "notifications/events/active" and a["params"]["heartbeatMs"] == 5000 and
           a["params"]["_meta"]["io.modelcontextprotocol/subscriptionId"] == 7 and b"text/event-stream" in (s.headers or b""),
           "stream: active first (cursor, heartbeat, subscription id)", json.dumps(a)[:200])
    emit("project.edited", {"by": "user", "summary": "not this type"})
    emit("selection.changed", {"empty": False, "summary": "picked"})
    m = s.next()
    report(m and m["method"] == "notifications/events/event" and m["params"]["data"]["summary"] == "picked" and m["params"]["cursor"],
           "stream: the event, pushed", json.dumps(m)[:200])
    t0 = time.time()
    h = s.next(timeout=8)
    report(h and h["method"] == "notifications/events/heartbeat" and 4 < time.time() - t0 < 7.5, "stream: heartbeat after heartbeatMs",
           f"{time.time() - t0:.1f} s")
    s.close()
    time.sleep(0.5)
    # replay from a cursor
    s = Stream({"name": "selection.changed", "cursor": a["params"]["cursor"]})
    a2, r1 = s.next(), s.next()
    report(a2["method"] == "notifications/events/active" and r1 and r1["params"]["data"]["summary"] == "picked", "stream: replay from a cursor")
    s.close()
    s = Stream({"name": "nope"})
    r = s.next() if False else None
    s.close()
    raw = socket.create_connection(("127.0.0.1", PORT))
    body = json.dumps({"jsonrpc": "2.0", "id": 9, "method": "events/stream", "params": {"name": "nope", "_meta": meta("ev-a")}}).encode()
    raw.sendall((f"POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:{PORT}\r\nContent-Type: application/json\r\nAccept: application/json, text/event-stream\r\n"
                 f"MCP-Protocol-Version: {V}\r\nMcp-Method: events/stream\r\nMcp-Name: nope\r\nContent-Length: {len(body)}\r\n\r\n").encode() + body)
    resp = b""
    while True:
        chunk = raw.recv(65536)
        if not chunk:
            break
        resp += chunk
    raw.close()
    report(b'"code":-32023' in resp and b"application/json" in resp, "stream of an unknown event: a JSON error, no stream", resp[-120:].decode())

    # --- pause ends streams and refuses polls ---
    cfg_dir = os.path.join(home, "Library", "Application Support", "cubase-mcp")
    os.makedirs(cfg_dir, exist_ok=True)
    s = Stream({"name": "project.edited"})
    s.next()
    with open(os.path.join(cfg_dir, "access.json"), "w") as f:
        json.dump({"paused": True}, f)
    t = s.next(timeout=4)
    report(t and t["method"] == "notifications/events/terminated" and t["params"]["error"]["code"] == -32024, "pause: the stream is terminated",
           json.dumps(t)[:200])
    fin = s.next(timeout=2)
    report(fin and fin.get("result", {}).get("resultType") == "complete", "then the stream's result")
    s.close()
    e = rpc("events/poll", {"name": "project.edited"}, name="project.edited")
    report(e.get("error", {}).get("code") == -32024, "pause: poll is Forbidden")
    with open(os.path.join(cfg_dir, "access.json"), "w") as f:
        json.dump({"clients": {"ev-p": "paused"}}, f)
    time.sleep(1.1)
    e = rpc("events/poll", {"name": "project.edited"}, client="ev-p", name="project.edited")
    error = e.get("error", {})
    reason = error.get("data", {}).get("reason", "")
    report(error.get("code") == -32024 and "paused" in reason and "this client" in reason,
           "a client set to paused gets no events", json.dumps(e)[:200])
    e = rpc("events/poll", {"name": "project.edited"}, client="ev-a", name="project.edited")
    report("result" in e, "the other clients still do", json.dumps(e)[:120])
    os.remove(os.path.join(cfg_dir, "access.json"))
    time.sleep(1.1)

    # --- issue #34: resuming from what a cut-off stream announced loses nothing ---
    def seq_cursor():
        return emit("debug.marker", {"summary": "marker"})["cursor"]
    base = seq_cursor()
    emit("project.opened", {"project": {"id": "prj_r", "name": "R1"}, "summary": "R1"})
    emit("project.opened", {"project": {"id": "prj_r", "name": "R2"}, "summary": "R2"})

    def names_from(cursor, stop_after=None):
        st = Stream({"name": "project.opened", "cursor": cursor}, client="ev-r")
        got, last = [], None
        act = st.next()
        last = act["params"]["cursor"] if act else None
        while stop_after is None or len(got) < stop_after:
            m = st.next(timeout=1.5)
            if not m or m.get("method") != "notifications/events/event":
                break
            got.append(m["params"]["data"]["project"]["name"])
            last = m["params"]["cursor"]
        st.close()
        return got, last, act
    got, _, act = names_from(base, stop_after=0)  # cut off right after 'active'
    again, _, _ = names_from(act["params"]["cursor"])
    report(again == ["R1", "R2"], "cut off after 'active': resuming from its cursor replays both pending events", json.dumps(again))
    got, cur, _ = names_from(base, stop_after=1)  # cut off after the first event
    again, _, _ = names_from(cur)
    report(got == ["R1"] and again == ["R2"], "cut off after the first event: resuming from its cursor gives only the second", json.dumps([got, again]))
    got, cur, _ = names_from(base)  # the whole batch
    again, _, _ = names_from(cur)
    report(got == ["R1", "R2"] and again == [], "after the whole batch: nothing again", json.dumps([got, again]))

    # --- through the stdio bridge (2026-07-28 client) ---
    br = subprocess.Popen([BRIDGE], env=dict(env, CUBASE_MCP_PORT=str(PORT)), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL, text=True, bufsize=1)
    def send(o):
        br.stdin.write(json.dumps(o) + "\n")
        br.stdin.flush()
    def recv(timeout=5):
        r, _, _ = select.select([br.stdout], [], [], timeout)
        return json.loads(br.stdout.readline()) if r else None
    send({"jsonrpc": "2.0", "id": 1, "method": "events/list", "params": {"_meta": meta("ev-stdio")}})
    m = recv()
    report(m and len(m.get("result", {}).get("events", [])) == 8, "stdio: events/list")
    send({"jsonrpc": "2.0", "id": 2, "method": "events/stream", "params": {"name": "project.opened", "cursor": None, "_meta": meta("ev-stdio")}})
    m = recv()
    report(m and m.get("method") == "notifications/events/active", "stdio: stream opens", json.dumps(m)[:150])
    emit("project.opened", {"project": {"id": "prj_9", "name": "Nine"}, "summary": "\"Nine\" is now the open project"})
    m = recv()
    report(m and m.get("method") == "notifications/events/event" and m["params"]["data"]["project"]["name"] == "Nine", "stdio: the event arrives live",
           json.dumps(m)[:150])
    send({"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"requestId": 2, "_meta": meta("ev-stdio")}})
    m = recv(timeout=2)
    report(m is None, "stdio: cancelled, nothing more", json.dumps(m)[:150] if m else "")
    br.stdin.close()
    br.wait(timeout=5)

    # --- issue #33: two running instances of the same client (same name and version) through two bridges ---
    def bridge():
        b = subprocess.Popen([BRIDGE], env=dict(env, CUBASE_MCP_PORT=str(PORT)), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                             stderr=subprocess.DEVNULL, text=True, bufsize=1)
        def call(i, name, args):
            b.stdin.write(json.dumps({"jsonrpc": "2.0", "id": i, "method": "tools/call",
                                      "params": {"name": name, "arguments": args, "_meta": meta("AppC")}}) + "\n")
            b.stdin.flush()
            r, _, _ = select.select([b.stdout], [], [], 10)
            m = json.loads(b.stdout.readline()) if r else {}
            res = m.get("result", {})
            return res.get("isError", False), res.get("structuredContent") or {}, res.get("content", [{}])[0].get("text", "")
        return b, call
    b1, c1 = bridge()
    b2, c2 = bridge()
    e1, s1, t1 = c1(7, "begin_changes", {"name": "Song one"})
    e2, s2, t2 = c2(7, "begin_changes", {"name": "Song two"})  # the same request id as the other instance
    report(not e1 and not e2 and s1.get("change_set") and s2.get("change_set") and s1["change_set"] != s2["change_set"]
           and "finished_previous" not in s2, "two instances of AppC 1: each begins its own set, the second does not end the first",
           json.dumps([s1, s2, t1[:80], t2[:80]])[:300])
    _, f1, _ = c1(8, "end_changes", {})
    _, f2, _ = c2(8, "end_changes", {})
    report(f1.get("change_set") == s1.get("change_set") and f2.get("change_set") == s2.get("change_set"),
           "each instance ends only its own set", json.dumps([f1, f2])[:300])
    emit("project.edited", {"by": "client", "summary": "AppC 1: an edit by the first instance"}, origin="AppC 1")  # its connection: the last caller (b2)
    _, g_b2, _ = c2(9, "get_events", {"types": ["project.edited"]})
    _, g_b1, _ = c1(9, "get_events", {"types": ["project.edited"]})
    report(not any("first instance" in x.get("summary", "") for x in g_b2.get("events", [])) and
           any("first instance" in x.get("summary", "") for x in g_b1.get("events", [])),
           "an instance is not told its own event, the other instance of the same client is",
           json.dumps([g_b1.get("events", [])[-1:], g_b2.get("events", [])[-1:]])[:300])
    for b in (b1, b2):
        b.stdin.close()
        b.wait(timeout=5)

    # issue #33: two instances of one HTTP client with the same User-Agent: the session id handed out with initialize
    # keeps them apart; a client that never sends it back is keyed by its User-Agent as before
    def legacy(body, sid=None):
        h = {"Content-Type": "application/json", "Accept": "application/json, text/event-stream", "User-Agent": "SameApp/1.0",
             "MCP-Protocol-Version": "2025-06-18"}
        if body.get("method") == "initialize":
            del h["MCP-Protocol-Version"]
        if sid:
            h["Mcp-Session-Id"] = sid
        r = urllib.request.urlopen(urllib.request.Request(URL, json.dumps(body).encode(), h), timeout=30)
        return r.headers.get("Mcp-Session-Id"), json.load(r)
    init = {"jsonrpc": "2.0", "id": 1, "method": "initialize",
            "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "SameApp", "version": "1"}}}
    sid1, _ = legacy(init)
    sid2, _ = legacy(init)
    report(sid1 and sid2 and sid1 != sid2, "initialize hands each instance its own Mcp-Session-Id", f"{sid1} {sid2}")
    def lcall(sid, i, name, args):
        _, m = legacy({"jsonrpc": "2.0", "id": i, "method": "tools/call", "params": {"name": name, "arguments": args}}, sid)
        return m.get("result", {}).get("structuredContent") or {}
    h1 = lcall(sid1, 3, "begin_changes", {"name": "Same UA one"})
    h2 = lcall(sid2, 3, "begin_changes", {"name": "Same UA two"})
    report(h1.get("change_set") and h2.get("change_set") and h1["change_set"] != h2["change_set"] and "finished_previous" not in h2,
           "two HTTP instances with one User-Agent: each begins its own set", json.dumps([h1, h2])[:300])
    x1, x2 = lcall(sid1, 4, "end_changes", {}), lcall(sid2, 4, "end_changes", {})
    report(x1.get("change_set") == h1.get("change_set") and x2.get("change_set") == h2.get("change_set"),
           "... and each ends only its own", json.dumps([x1, x2])[:300])
    lst = tool("list_changes", {"limit": 10})[2].get("change_sets", [])
    named = {c.get("name"): c.get("client") for c in lst}
    report(named.get("Same UA one") == "SameApp 1" and named.get("Same UA two") == "SameApp 1",
           "both keep the name from their initialize", json.dumps(named)[:200])

    # issue #63: the review is opt-in per client; without Cubase nothing can be armed, and nothing is reviewed unasked
    err, text, st = tool("review_passage", {"action": "check"}, client="ev-review")
    report(not err and st.get("armed") is False, "review_passage: nothing armed, nothing reviewed (opt-in)", text[:120])
    err, text, _ = tool("review_passage", {"action": "arm", "track": "Bass", "from": 1, "to": 5}, client="ev-review")
    report(err, "review_passage: arming needs the track in Cubase (the passage's parts are captured)", text[:120])
    err, text, st = tool("review_passage", {"action": "status"}, client="ev-review")
    report(not err and st.get("armed") is False, "review_passage: status without a review", text[:120])
    err, text, _ = tool("review_passage", {"action": "sing"}, client="ev-review")
    report(err, "review_passage: an unknown action is refused", text[:120])

    # issue #38: cubase_status names the clients that called successfully (a read counts), not the failed ones
    tool("get_events", {"types": ["nope"]}, client="ev-reader")  # refused: not counted
    tool("cubase_status", client="ev-reader2")
    cl = tool("cubase_status", client="ev-probe")[2].get("clients", [])
    names = [c["name"] for c in cl]
    report("ev-reader2 1" in names and "ev-reader 1" not in names and all(c.get("last_success", "").endswith("Z") and c.get("last_tool") for c in cl),
           "cubase_status clients: successful callers with time and tool, failed calls left out", json.dumps(cl)[:300])
finally:
    host.terminate()
    host.wait()

print(f"{failures} failure(s)")
sys.exit(1 if failures else 0)
