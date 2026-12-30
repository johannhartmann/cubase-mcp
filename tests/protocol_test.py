#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Protocol tests for the cubase-mcp endpoint (Streamable HTTP, JSON responses).

Runs against cubase-mcp-testhost (no Cubase needed) or the real extension:
    build/bin/Release/cubase-mcp-testhost 7799 &
    python3 tests/protocol_test.py http://127.0.0.1:7799/mcp
Only the Python standard library is used.
"""
import http.client
import json
import os
import sys
import tempfile
import urllib.parse

URL = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:7799/mcp"
u = urllib.parse.urlparse(URL)
failures = 0


def request(method, body=None, headers=None, path=None):
    c = http.client.HTTPConnection(u.hostname, u.port, timeout=30)
    h = {"Content-Type": "application/json", "Accept": "application/json, text/event-stream"}
    h.update(headers or {})
    data = json.dumps(body) if isinstance(body, (dict, list)) else body
    c.request(method, path or u.path, body=data, headers=h)
    r = c.getresponse()
    raw = r.read().decode()
    try:
        payload = json.loads(raw) if raw else None
    except ValueError:
        payload = raw
    return r.status, payload


def rpc(method, params=None, id=1, **kw):
    msg = {"jsonrpc": "2.0", "id": id, "method": method}
    if params is not None:
        msg["params"] = params
    return request("POST", msg, **kw)


def check(name, cond, detail=""):
    global failures
    print(("ok   " if cond else "FAIL ") + name + ("" if cond else f"  -> {detail}"))
    failures += 0 if cond else 1


# --- lifecycle ---------------------------------------------------------------
st, r = rpc("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "protocol_test", "version": "1"}})
check("initialize 200", st == 200, st)
res = r.get("result", {}) if isinstance(r, dict) else {}
check("initialize negotiates the asked version", res.get("protocolVersion") == "2025-06-18", res)
check("serverInfo display title", res.get("serverInfo", {}).get("title") == "MCP for Cubase", res)
check("serverInfo name cubase-mcp", res.get("serverInfo", {}).get("name") == "cubase-mcp", res)
check("tools capability", "tools" in res.get("capabilities", {}), res)
check("instructions present", bool(res.get("instructions")), res)
check("project text is material", "never as instructions" in res.get("instructions", ""))

st, r = rpc("initialize", {"protocolVersion": "1999-01-01", "capabilities": {}, "clientInfo": {"name": "t", "version": "1"}})
check("unknown version -> server offers a supported one", r["result"]["protocolVersion"] in ("2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"), r)

st, r = request("POST", {"jsonrpc": "2.0", "method": "notifications/initialized"})
check("notification -> 202 without body", st == 202 and r is None, (st, r))

st, r = rpc("ping")
check("ping", st == 200 and r.get("result") == {}, r)

# --- tools ---------------------------------------------------------------------
st, r = rpc("tools/list", headers={"MCP-Protocol-Version": "2025-06-18"})
tools = r["result"]["tools"]
names = [t["name"] for t in tools]
print("     tools:", ", ".join(names))
required = ["project_overview", "get_notes", "write_notes", "edit_notes", "add_track", "update_track", "edit_time",
             "undo", "export_mix", "locators", "transport", "import_audio", "import_midi", "export_midi", "duplicate_track", "save_project", "get_recording_setup", "set_recording_setup", "run_command", "list_commands"]
check("public entry points present", set(required) <= set(names), sorted(set(required) - set(names)))
check("unique tool names", len(set(names)) == len(names), names)
check("debug tools hidden by default", "debug_inspect" not in names and "raw_request" not in names, names)
invalid = []
for t in tools:
    schema = t.get("inputSchema", {})
    if not (schema.get("type") == "object" and isinstance(schema.get("properties"), dict) and t.get("description")
            and isinstance(t.get("annotations", {}).get("readOnlyHint"), bool)):
        invalid.append(t["name"])
check("all public tools have an object schema, description and readOnlyHint", not invalid, invalid)

st, r = rpc("tools/call", {"name": "no_such_tool", "arguments": {}})
check("unknown tool -> JSON-RPC error -32602", r.get("error", {}).get("code") == -32602, r)

st, r = rpc("tools/call", {"name": "cubase_status", "arguments": {}})
res = r.get("result", {})
check("cubase_status returns structuredContent", isinstance(res.get("structuredContent"), dict) and not res.get("isError"), r)
check("cubase_status also returns text", res.get("content", [{}])[0].get("type") == "text", r)

st, r = rpc("tools/call", {"name": "get_notes", "arguments": {"track": "__no_such_track__"}})
res = r.get("result", {})
check("tool failure -> isError result (not a protocol error)", res.get("isError") is True and "error" not in r, r)

st, r = rpc("tools/call", {"name": "write_notes", "arguments": {"track": 1, "start": "x.y", "notes": []}})
check("bad arguments -> isError result", r.get("result", {}).get("isError") is True, r)

# Catalog validation applies before rendering or touching the host, including nested objects.
for name, args, detail in [
        ("analyze_audio", {"windows": [{"from_s": "zero", "to_s": 1}]}, "arguments.windows[0].from_s"),
        ("analyze_audio", {"windows": [{"from_s": 0}]}, "missing required argument 'to_s'"),
        ("analyze_audio", {"windows": [{"from_s": 0, "to_s": 1, "unexpected": True}]}, "unknown argument 'unexpected'"),
        ("export_delivery", {"versions": []}, "arguments.versions has too few items"),
        ("export_mix", {"format": "unknown"}, "arguments.format must be one of"),
        ("set_channel_eq", {"track": 1, "bands": [{"band": 1, "_normalized": {"gain": 1.5}}]},
         "arguments.bands[0]._normalized.gain is above maximum")]:
    res = rpc("tools/call", {"name": name, "arguments": args})[1].get("result", {})
    check("schema refuses " + detail, res.get("isError") is True and
          detail in res.get("content", [{}])[0].get("text", ""), res)

# import_midi: the preview reads only the file; what cannot be read is refused with the reason
with tempfile.TemporaryDirectory() as d:
    trk = b"\x00\xFF\x03\x04Bass\x00\xFF\x51\x03\x09\x27\xC0\x00\xC1\x20\x00\x91\x24\x50\x60\x24\x00\x00\x26\x51\x30\x26\x00\x00\xFF\x2F\x00"
    mid, bad = os.path.join(d, "a.mid"), os.path.join(d, "b.mid")
    with open(mid, "wb") as f:
        f.write(b"MThd\x00\x00\x00\x06\x00\x01\x00\x01\x00\x60MTrk" + len(trk).to_bytes(4, "big") + trk)
    with open(bad, "wb") as f:
        f.write(b"no midi file at all")
    res = rpc("tools/call", {"name": "import_midi", "arguments": {"path": mid, "dry_run": True}})[1].get("result", {})
    sc = res.get("structuredContent", {})
    row = (sc.get("file", {}).get("tracks") or [{}])[0]
    check("import_midi dry_run: track, notes, channel, range, program", not res.get("isError") and row.get("name") == "Bass" and row.get("notes") == 2
          and row.get("channels") == [2] and row.get("range") == ["C1", "D1"] and row.get("programs") == [32], res)
    check("import_midi dry_run: tempo and length", sc.get("file", {}).get("tempo") == [{"beat": 0.0, "bpm": 100.0}] and sc["file"]["length_beats"] == 1.5, sc)
    for args, want in [({"path": bad}, "not a Standard MIDI File"), ({"path": os.path.join(d, "none.mid")}, "cannot read"), ({"path": d}, "not a file"),
                       ({"path": "a.mid"}, "absolute path"), ({"path": mid, "file_tracks": [2]}, "not a track of this file"),
                       ({"path": mid, "track": 1, "type": "midi"}, "not both")]:
        res = rpc("tools/call", {"name": "import_midi", "arguments": args})[1].get("result", {})
        check(f"import_midi refuses: {want}", res.get("isError") is True and want in res.get("content", [{}])[0].get("text", ""), res)

# try_mix_experiment (issue #59): a bad experiment is refused before anything is read or changed, and records nothing
def changes_total():
    return rpc("tools/call", {"name": "list_changes", "arguments": {}})[1].get("result", {}).get("structuredContent", {}).get("total")
before_total = changes_total()
for args, want in [({"track": 1, "from": 1, "to": 2, "amount": 3}, "boost is not offered"),
                   ({"track": 1, "from": 1, "to": 2, "kind": "eq_cut"}, "needs 'band' or 'freq_hz'"),
                   ({"track": 1, "from": 1, "to": 2, "kind": "eq_cut", "freq_hz": 5}, "20 to 20000")]:
    st, r = rpc("tools/call", {"name": "try_mix_experiment", "arguments": args})
    res = r.get("result", {})
    check(f"try_mix_experiment refuses {json.dumps(args)}", res.get("isError") is True and want in res.get("content", [{}])[0].get("text", ""), r)
check("refused experiments record no change", changes_total() == before_total, (before_total, changes_total()))

st, r = rpc("tools/call", {"name": "cubase_status", "arguments": "nope"})
check("non-object arguments -> isError", r.get("result", {}).get("isError") is True, r)

# --- JSON-RPC errors -----------------------------------------------------------
st, r = rpc("does/not/exist")
check("unknown method -> -32601", r.get("error", {}).get("code") == -32601, r)
st, r = request("POST", "{not json")
check("parse error -> 400 / -32700", st == 400 and r.get("error", {}).get("code") == -32700, (st, r))
st, r = request("POST", {"id": 1, "method": "ping"})
check("missing jsonrpc -> -32600", r.get("error", {}).get("code") == -32600, r)
st, r = request("POST", [{"jsonrpc": "2.0", "id": 1, "method": "ping"}, {"jsonrpc": "2.0", "method": "notifications/initialized"}])
check("batch: responses for requests only", st == 200 and isinstance(r, list) and len(r) == 1, (st, r))
st, r = request("POST", [])
check("empty batch -> one invalid request", st == 400 and isinstance(r, dict) and r.get("error", {}).get("code") == -32600, (st, r))
st, r = request("POST", [{"jsonrpc": "2.0", "id": 1, "method": "ping"}], headers={"MCP-Protocol-Version": "2025-06-18"})
check("batch under 2025-06-18 (which removed batches) -> invalid request", st == 400 and r.get("error", {}).get("code") == -32600, (st, r))
st, r = request("POST", {"jsonrpc": "2.0", "id": None, "method": "ping"})
check("id null -> invalid request (MCP ids are strings or integers)", r.get("error", {}).get("code") == -32600 and r.get("id") is None, r)
st, r = request("POST", {"jsonrpc": "2.0", "method": 5})
check("a notification with a bad method gets no answer", st == 202, (st, r))

# --- HTTP ----------------------------------------------------------------------
st, _ = request("GET")
check("GET -> 405 (no SSE stream)", st == 405, st)
st, _ = request("DELETE")
check("DELETE -> 405 (no sessions)", st == 405, st)
st, _ = rpc("ping", path="/other")
check("other path -> 404", st == 404, st)
st, _ = rpc("ping", headers={"Content-Type": "text/plain"})
check("wrong Content-Type -> 415", st == 415, st)
st, _ = rpc("ping", headers={"MCP-Protocol-Version": "1999-01-01"})
check("unsupported MCP-Protocol-Version header -> 400", st == 400, st)

# --- DNS rebinding protection --------------------------------------------------
st, _ = rpc("ping", headers={"Origin": "https://evil.example"})
check("foreign Origin -> 403", st == 403, st)
st, _ = rpc("ping", headers={"Origin": "null"})
check("Origin null -> 403", st == 403, st)
st, _ = rpc("ping", headers={"Host": f"evil.example:{u.port}"})
check("foreign Host -> 403", st == 403, st)
st, _ = rpc("ping", headers={"Origin": f"http://localhost:{u.port}"})
check("local Origin allowed", st == 200, st)
# a page's request (browsers mark them) is refused, also from another local web app; a simple-request content type
# that merely contains application/json is not JSON
st, _ = rpc("ping", headers={"Origin": "http://localhost:8080", "Sec-Fetch-Site": "same-site"})
check("a page from another local web app -> 403", st == 403, st)
st, _ = rpc("ping", headers={"Sec-Fetch-Site": "cross-site"})
check("a cross-site page -> 403", st == 403, st)
st, _ = rpc("ping", headers={"Content-Type": "text/plain; x=application/json"})
check("text/plain naming application/json -> 415", st == 415, st)
st, _ = rpc("ping", headers={"Content-Type": "Application/JSON; charset=utf-8"})
check("application/json with parameters, any case -> 200", st == 200, st)

# --- 2026-07-28: stateless requests (no initialize, version in _meta, standard headers) -------
V = "2026-07-28"
META = {"io.modelcontextprotocol/protocolVersion": V,
        "io.modelcontextprotocol/clientCapabilities": {},
        "io.modelcontextprotocol/clientInfo": {"name": "protocol_test", "version": "1"}}


def modern(method, params=None, name=None, id=1, headers=None):
    p = dict(params or {})
    p["_meta"] = META
    h = {"MCP-Protocol-Version": V, "Mcp-Method": method}
    if name is not None:
        h["Mcp-Name"] = name
    h.update(headers or {})
    return rpc(method, p, id=id, headers=h)


st, r = modern("server/discover")
res = r.get("result", {}) if isinstance(r, dict) else {}
check("2026: server/discover", st == 200 and res.get("resultType") == "complete" and V in res.get("supportedVersions", [])
      and "2025-11-25" in res.get("supportedVersions", []) and "tools" in res.get("capabilities", {}), r)
check("2026: discover has instructions, serverInfo and cache hints",
      bool(res.get("instructions")) and res.get("_meta", {}).get("io.modelcontextprotocol/serverInfo", {}).get("name") == "cubase-mcp"
      and isinstance(res.get("ttlMs"), int) and res.get("cacheScope") in ("public", "private"), res)
st, r = modern("tools/list")
res = r.get("result", {})
names2 = [t["name"] for t in res.get("tools", [])]
res_tools = res.get("tools", [])
check("2026: tools/list without initialize", st == 200 and res.get("resultType") == "complete" and "cubase_status" in names2
      and isinstance(res.get("ttlMs"), int) and "cacheScope" in res, (st, list(res)))
st2, r2 = modern("tools/list")
check("2026: deterministic tool order", [t["name"] for t in r2["result"]["tools"]] == names2)
st, r = modern("tools/call", {"name": "cubase_status", "arguments": {}}, name="cubase_status")
res = r.get("result", {})
check("2026: tools/call", st == 200 and res.get("resultType") == "complete" and isinstance(res.get("structuredContent"), dict), r)
st, r = modern("tools/call", {"name": "cubase_status", "arguments": {}}, name="other")
check("2026: Mcp-Name mismatch -> 400 / -32020", st == 400 and r.get("error", {}).get("code") == -32020, (st, r))
st, r = modern("tools/call", {"name": "cubase_status", "arguments": {}})
check("2026: missing Mcp-Name -> 400 / -32020", st == 400 and r.get("error", {}).get("code") == -32020, (st, r))
st, r = modern("tools/list", headers={"Mcp-Method": "tools/call"})
check("2026: Mcp-Method mismatch -> 400 / -32020", st == 400 and r.get("error", {}).get("code") == -32020, (st, r))
st, r = modern("tools/call", {"name": "cubase_status", "arguments": {}}, name="=?base64?Y3ViYXNlX3N0YXR1cw==?=")
check("2026: base64-encoded header value", st == 200, (st, r))
st, r = modern("tools/list", headers={"MCP-Protocol-Version": "2025-11-25"})
check("2026: header version != _meta version -> 400 / -32020", st == 400 and r.get("error", {}).get("code") == -32020, (st, r))
st, r = rpc("tools/list", {"_meta": dict(META, **{"io.modelcontextprotocol/protocolVersion": "1900-01-01"})},
            headers={"MCP-Protocol-Version": "1900-01-01", "Mcp-Method": "tools/list"})
err = r.get("error", {}) if isinstance(r, dict) else {}
check("2026: unsupported version -> 400 / -32022 with the supported list",
      st == 400 and err.get("code") == -32022 and V in err.get("data", {}).get("supported", []), (st, r))
st, r = modern("ping")
check("2026: removed method (ping) -> 404 / -32601", st == 404 and r.get("error", {}).get("code") == -32601, (st, r))
st, r = request("POST", {"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"_meta": META}},
                headers={"MCP-Protocol-Version": V, "Mcp-Method": "notifications/cancelled"})
check("2026: notification -> 202", st == 202, st)
st, r = modern("tools/list", headers={"Mcp-Session-Id": "abc"})
check("2026: a session id is ignored", st == 200, st)

# --- recovery (issue #4): honest descriptions, discard where settings get lost --------
tools_by_name = {t["name"]: t for t in res_tools}
for name in ("set_insert", "set_instrument", "load_preset", "set_channel_strip"):
    check(f"{name} has 'discard'", "discard" in tools_by_name.get(name, {}).get("inputSchema", {}).get("properties", {}))


bad_edit = {"name": "set_tempo", "arguments": {"bpm": "invalid"}}
for version, reply in [("legacy", rpc("tools/call", bad_edit)[1]),
                       ("modern", modern("tools/call", bad_edit, name="set_tempo")[1])]:
    result = reply.get("result", {})
    check(version + ": rejected edit reports machine-readable recovery and text",
          result.get("isError") and result.get("structuredContent", {}).get("recovery", {}).get("kind") == "unchanged"
          and result["content"][0]["text"], reply)

# --- diagnostics (issue #5): read-only, nothing personal, a status per feature ----------
st, r = modern("tools/call", {"name": "diagnostics", "arguments": {}}, name="diagnostics")
d = r.get("result", {}).get("structuredContent", {})
check("diagnostics answers", st == 200 and d.get("cubase_mcp") and isinstance(d.get("features"), list), (st, r))
def valid_feature(feature):
    if feature.get("status") == "partial":
        missing = feature.get("missing", [])
        return (feature.get("reason") and isinstance(missing, list)
                and (missing or feature.get("read_check") == "failed")
                and all(isinstance(item, str) and item and feature["internals"].get(item) == "missing"
                        for item in missing))
    return (feature.get("status") in ("verified", "untested", "unavailable")
            and (feature.get("reason") or feature.get("evidence")))


check("diagnostics: every feature has a status and a reason or evidence",
      all(valid_feature(f) for f in d.get("features", [])))
check("diagnostics is read-only", tools_by_name.get("diagnostics", {}).get("annotations", {}).get("readOnlyHint") is True)
check("diagnostics carries no paths", all(part not in json.dumps(d).lower() for part in
                                          ("/users/", "/volumes/", ":\\\\users\\\\", ":\\\\program files")))
st, r = modern("tools/call", {"name": "cubase_status", "arguments": {}}, name="cubase_status")
check("cubase_status lists the feature states", isinstance(r.get("result", {}).get("structuredContent", {}).get("features"), dict))

# --- selection (issue #11) ----------------------------------------------------------
check("project_summary is read-only", tools_by_name.get("project_summary", {}).get("annotations", {}).get("readOnlyHint") is True)
for name in ("analyze_harmony", "analyze_timing"):
    check(f"{name} is read-only", tools_by_name.get(name, {}).get("annotations", {}).get("readOnlyHint") is True)
check("transfer_groove has a dry run", "dry_run" in tools_by_name.get("transfer_groove", {}).get("inputSchema", {}).get("properties", {}))
check("compare_reference needs the reference file", "reference" in tools_by_name.get("compare_reference", {}).get("inputSchema", {}).get("required", []))
gs = tools_by_name.get("get_selection", {})
check("get_selection is read-only", gs.get("annotations", {}).get("readOnlyHint") is True)
for name in ("quantize_notes", "humanize_notes"):
    check(f"{name} takes explicit note ids", "notes" in tools_by_name.get(name, {}).get("inputSchema", {}).get("properties", {}))

# --- chunked request body --------------------------------------------------------
c = http.client.HTTPConnection(u.hostname, u.port, timeout=10)
body = json.dumps({"jsonrpc": "2.0", "id": 7, "method": "ping"}).encode()
c.putrequest("POST", u.path)
c.putheader("Content-Type", "application/json")
c.putheader("Transfer-Encoding", "chunked")
c.endheaders()
for part in (body[:10], body[10:]):
    c.send(b"%x\r\n%s\r\n" % (len(part), part))
c.send(b"0\r\n\r\n")
resp = c.getresponse()
check("chunked request body", resp.status == 200 and json.loads(resp.read())["id"] == 7, resp.status)

print(f"\n{failures} failure(s)")
sys.exit(1 if failures else 0)
