#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Live regression suite: runs against the cubase-mcp server inside a running Cubase.

    python3 tests/live_test.py [http://127.0.0.1:7720/mcp] [--keep] [--test-instrument]

Use a new, empty scratch project that is never saved: the suite refuses any other project (scratch_guard.py),
and bars 1-3 must be silent. The suite adds its
own tracks (names starting with "LiveTest"), checks every mutating tool by what it does to the sound
(analyze_audio renders the mix), and deletes those tracks again (--keep leaves them for inspection).
It also prints how each Cubase internal was located (cubase_status). Run it after every Cubase update.
Standard library only.
"""
import functools
import threading
import hashlib
import json
import math
import os
import re
from functools import partial
import shutil
import struct
import sys
import time
import urllib.request

# Redirected Windows output otherwise uses a legacy code page, including for lyric diagnostics.
for stream in (sys.stdout, sys.stderr):
    if hasattr(stream, "reconfigure"):
        stream.reconfigure(encoding="utf-8")

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from live_checks import assistant_edit_ignored, input_matches, isolated, tone_hz, manifest_ok, plan, roundtrip, reverted, conflict, snapshot  # noqa: E402
from live_fixture import GroupFixture  # noqa: E402
from scratch_guard import disposable  # noqa: E402
import tmpdirs  # noqa: E402

ARGS = [a for a in sys.argv[1:] if not a.startswith("--")]
URL = ARGS[0] if ARGS else "http://127.0.0.1:7720/mcp"
KEEP = "--keep" in sys.argv
TEST_INSTRUMENT = "--test-instrument" in sys.argv
SYNTH = "MCP Test Keys" if TEST_INSTRUMENT else "Retrologue"
SECOND_SYNTH = "MCP Test Spare" if TEST_INSTRUMENT else "Groove Agent SE"
# --only=a,b runs just these steps (by the names given to step(); for debugging one area), always with import_audio
ONLY = next((a.split("=", 1)[1].split(",") for a in sys.argv if a.startswith("--only=")), None)
PREFIX = "LiveTest"
failures = 0
warnings = 0
planned = set()
executed = {}
initial = None
optional = []
marker_track = None
pending_imports = []  # requests whose response may be lost after Cubase created the track


def skip(name, reason):
    optional.append(name)
    print("SKIP", name, reason, flush=True)


class ToolError(RuntimeError):
    pass


# Per-phase wall time is independent of the sum of concurrent MCP requests.
_phase = "setup"
_since = time.monotonic()
_calls = {}
_lock = threading.Lock()
_covered = set()


def phase(next_name):
    global _since, _phase
    with _lock:
        now = time.monotonic()
        print("TIMING", json.dumps(dict(phase=_phase, seconds=round(now - _since, 4), tools=_calls)), flush=True)
        _calls.clear()
        _phase, _since = next_name, now


def measure(fn):
    @functools.wraps(fn)
    def measured(name, *args, **kwargs):
        start = time.monotonic()
        try:
            result = fn(name, *args, **kwargs)
            # A refused call or a disconnected stream is not positive coverage.
            if os.environ.get("CUBASE_MCP_LIVE_COVERAGE"):
                final = result[1] if fn.__name__ == "stream_call" else None
                if fn.__name__ != "stream_call" or (isinstance(final, dict) and "result" in final
                                                     and not final["result"].get("isError")):
                    with _lock:
                        if name not in _covered:
                            print("COVERED", name, flush=True)
                            _covered.add(name)
            return result
        finally:
            elapsed = time.monotonic() - start
            with _lock:
                row = _calls.setdefault(name, dict(calls=0, seconds=0.0))
                row["calls"] += 1
                row["seconds"] = round(row["seconds"] + elapsed, 5)
    return measured


@measure
def stream_call(name, args, modern=True, token=None, close_after=None, req_id=1, close_after_events=None, close_at=None):
    """tools/call that accepts SSE; returns (progress events, final message or 'closed')"""
    import http.client
    import socket
    import urllib.parse
    u = urllib.parse.urlparse(URL)
    params = {"name": name, "arguments": args, "_meta": {}}
    headers = {"Content-Type": "application/json", "Accept": "application/json, text/event-stream"}
    if modern:
        params["_meta"].update({"io.modelcontextprotocol/protocolVersion": "2026-07-28",
                                "io.modelcontextprotocol/clientInfo": {"name": "live_test", "version": "1"},
                                "io.modelcontextprotocol/clientCapabilities": {}})
        headers.update({"MCP-Protocol-Version": "2026-07-28", "Mcp-Method": "tools/call", "Mcp-Name": name})
    if token is not None:
        params["_meta"]["progressToken"] = token
    c = http.client.HTTPConnection(u.hostname, u.port, timeout=700)
    c.request("POST", u.path, json.dumps({"jsonrpc": "2.0", "id": req_id, "method": "tools/call", "params": params}), headers)
    sock = c.sock
    r = c.getresponse()
    events, final, t0 = [], None, time.time()
    if not r.getheader("Content-Type", "").startswith("text/event-stream"):
        return events, json.loads(r.read() or b"null")
    while True:
        if close_after and time.time() - t0 > close_after:
            sock.shutdown(socket.SHUT_RDWR)
            sock.close()
            r.close()
            return events, "closed"
        line = r.fp.readline()
        if not line:
            return events, final
        if line.startswith(b"data: "):
            m = json.loads(line[6:])
            if m.get("method") == "notifications/progress":
                events.append(m["params"])
                if (close_after_events and len(events) >= close_after_events) or (close_at and events[-1]["progress"] >= close_at):
                    sock.shutdown(socket.SHUT_RDWR)
                    sock.close()
                    r.close()
                    return events, "closed"
            else:
                final = m


@measure
def tool(name, args=None, timeout=180, client=None):
    global marker_track
    first_markers = (name == "write_markers" and (args or {}).get("add") and marker_track is None and initial
                     and all(t["type"] != "marker" for t in initial["tracks"])
                     and all(t["type"] != "marker" for t in tool("project_overview")["tracks"]))
    body = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": name, "arguments": args or {}}}
    headers = {"Content-Type": "application/json"}
    if client:
        headers["User-Agent"] = client
    req = urllib.request.Request(URL, json.dumps(body).encode(), headers)
    pending = None
    if name == "import_audio" and initial and (args or {}).get("track_name"):
        ensure_fixture_project()
        tracks = tool("project_overview")["tracks"]
        track_name = args["track_name"]
        if not any(t["name"] == track_name for t in tracks):
            pending = {"name": track_name, "before": {t["id"] for t in tracks}}
            pending_imports.append(pending)
    r = json.load(urllib.request.urlopen(req, timeout=timeout))
    if "error" in r:
        raise ToolError(f"{name}: {r['error']}")
    r = r["result"]
    if r.get("isError"):
        exc = ToolError(f"{name}: {r['content'][0]['text']}")
        exc.recovery = (r.get("structuredContent") or {}).get("recovery")
        raise exc
    if first_markers:
        marker_track, = [t["id"] for t in tool("project_overview")["tracks"] if t["type"] == "marker"]
    if pending is not None:
        pending_imports.remove(pending)
    return r.get("structuredContent") or json.loads(r["content"][0]["text"])


def ensure_fixture_project():
    if initial and tool("cubase_status")["project"]["id"] != initial["project"]:
        raise RuntimeError("active project changed; refusing cleanup in a different project")


def recover_imports():
    """Recover only a uniquely named new track from an interrupted import of this fixture."""
    ensure_fixture_project()
    if not pending_imports:
        return
    tracks = tool("project_overview")["tracks"]
    for pending in list(pending_imports):
        matches = [t for t in tracks if t["name"] == pending["name"] and t["id"] not in pending["before"]]
        if len(matches) > 1:
            raise RuntimeError(f"ambiguous interrupted import: {pending['name']}")
        if matches and matches[0]["id"] not in created and pending["name"] not in created:
            created.append(matches[0]["id"])
        pending_imports.remove(pending)


def stop_fixture():
    ensure_fixture_project()
    try:
        tool("transport", {"action": "stop"})
    finally:
        recover_imports()


def remove_fixture_track(name):
    ensure_fixture_project()
    tool("update_track", {"track": name, "delete": True})


def tool_error(name, args=None, client=None):
    """(True, message) if the call is refused, (False, "") if it went through"""
    try:
        tool(name, args, client=client)
        return False, ""
    except ToolError as e:
        return True, str(e)


def report(ok, name, detail=""):
    global failures
    failures += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {name}" + (f": {detail}" if detail else ""), flush=True)
    return ok


def precondition(ok, name, detail=""):
    if not ok:
        return report(False, name, detail)
    print("SETUP", name, flush=True)
    return True


def warn(name, detail):
    global warnings
    warnings += 1
    print(f"warn {name}: {detail}", flush=True)


# scratch projects are never saved, so this step runs only when it is named: --only=save_project
ON_REQUEST = {"save_project", "record_take"}  # record_take records a second from the audio input


def step(name, fn):
    """Keep scenario accounting; a failed shared fixture stops dependent scenarios."""
    if name not in planned:
        return
    phase(name)
    before = failures, len(optional)
    failed = False
    fixture = GroupFixture(created,
                           remove_fixture_track,
                           stop_fixture,
                           lambda: failures)
    try:
        fixture.run(name, fn)
    except Exception:
        failed = True
        if os.environ.get("LIVE_TRACEBACK"):
            import traceback
            traceback.print_exc()
        raise
    finally:
        executed[name] = "failed" if failed or failures > before[0] else "incomplete" if len(optional) > before[1] else "passed"
        print("STEP", name, executed[name], flush=True)


# The suite's sounds: Steinberg's factory presets that come with Cubase Pro, chosen by name, so it tests the same
# sounds on every machine and never whatever third-party library happens to sort first.
FACTORY = "/Steinberg Media Technologies/"
PIANOS = ["Jazz Grand Piano A", "Jazz Grand Piano B", "Hard Grand Piano", "Closed Lid"]  # HALion Sonic, sampled from A0


def instrument_presets(need):
    if not TEST_INSTRUMENT:
        return factory_presets("instrument", PIANOS, need, category="Piano")
    return test_key_presets()[:need]


@functools.lru_cache(maxsize=1)
def test_preset_directory():
    # The file scanner and find_similar_sounds must see the same presets we load.
    root = os.path.expanduser("~/Documents/VST3 Presets" if os.name == "nt" else "~/Library/Audio/Presets")
    os.makedirs(root, exist_ok=True)
    return tmpdirs.mkdtemp(prefix="cubase-mcp-keys-", dir=root)


@functools.lru_cache(maxsize=1)
def test_key_presets():
    directory = test_preset_directory()
    info = ('<?xml version="1.0" encoding="utf-8"?>\n<MetaInfo>\n'
            '<Attr id="MediaType" value="VstPreset" type="string" flags="writeProtected"></Attr>\n'
            '<Attr id="PlugInCategory" value="Instrument|Synth" type="string" flags="writeProtected"></Attr>\n'
            '<Attr id="PlugInName" value="MCP Test Keys" type="string" flags="writeProtected"></Attr>\n'
            '</MetaInfo>\n').encode()
    presets = []
    for name, cutoff in [("Test medium", 0.6), ("Test soft", 0.4), ("Test bright", 0.95)]:
        state = struct.pack("<dd", 0.5, cutoff)
        path = os.path.join(directory, name + ".vstpreset")
        with open(path, "xb") as f:
            f.write(struct.pack("<4sI32sQ", b"VST3", 1, b"EF784950C71940A1981CA72CA1BCF30D", 48 + len(state) + len(info)))
            f.write(state + info + struct.pack("<4sI", b"List", 2))
            f.write(struct.pack("<4sQQ", b"Comp", 48, len(state)))
            f.write(struct.pack("<4sQQ", b"Info", 48 + len(state), len(info)))
        presets.append({"preset": path, "plugin": SYNTH, "name": name})
    return presets


def factory_presets(kind, prefer, need, **filters):
    """the factory presets named in 'prefer' (in that order); others of the factory library only if some are missing,
    with a warning that says which"""
    got = [p for p in tool("list_presets", {"kind": kind, "limit": 500, **filters}).get("presets", [])
           if p["preset"].startswith("vstsound://") and FACTORY in p["preset"]]
    by = {}
    for p in got:
        by.setdefault(p["name"], p)
    chosen = [by[n] for n in prefer if n in by]
    if len(chosen) < need:
        rest = sorted((p for p in got if p not in chosen), key=lambda p: (p["plugin"], p["name"]))[:need - len(chosen)]
        if prefer:
            warn("factory presets", f"not found: {[n for n in prefer if n not in by]}; using {[p['name'] for p in rest]}")
        chosen += rest
    return chosen


if os.name == "nt":
    SUPPORT = os.path.join(os.environ["LOCALAPPDATA"], "cubase-mcp")
    CACHE = os.path.join(SUPPORT, "cache")
else:
    CACHE = os.path.expanduser("~/Library/Caches/cubase-mcp")

MISSING_DIR = os.path.join(CACHE, "test-presets")  # read in debug mode only


missing_preset = None


def missing_plugin_preset():
    """a preset of a fictitious plug-in, written by the suite (removed again by cleanup): the refusal of presets
    whose plug-in Cubase does not offer is tested everywhere, not only where an old library is left over"""
    root = test_preset_directory() if TEST_INSTRUMENT or os.name == "nt" else MISSING_DIR
    d = os.path.join(root, "Nonexistent Test Synth")
    os.makedirs(d, exist_ok=True)
    global missing_preset
    path = os.path.join(d, "LiveTest Missing Synth.vstpreset")
    info = ('<?xml version="1.0" encoding="utf-8"?>\n<MetaInfo>\n'
            '\t<Attribute id="MediaType" value="VstPreset" type="string" flags="writeProtected"/>\n'
            '\t<Attribute id="PlugInName" value="Nonexistent Test Synth" type="string" flags="writeProtected"/>\n'
            '\t<Attribute id="PlugInCategory" value="Instrument|Synth" type="string" flags="writeProtected"/>\n'
            '</MetaInfo>\n').encode()
    comp = bytes(16)
    data = comp + info
    entries = [(b"Comp", 48, len(comp)), (b"Info", 48 + len(comp), len(info))]
    lst = b"List" + struct.pack("<i", len(entries)) + b"".join(i + struct.pack("<qq", at, n) for i, at, n in entries)
    head = b"VST3" + struct.pack("<i", 1) + b"C0BE3A1D5E6F47A8B9C0D1E2F3A4B5C6" + struct.pack("<q", 48 + len(data))
    with open(path, "xb") as f:
        missing_preset = path
        f.write(head + data + lst)
    return path


def lufs(frm=1, to=3):
    r = tool("analyze_audio", {"from": frm, "to": to, "timeline": "none"})
    return None if r.get("silent") else r["loudness"]["integrated_lufs"], r


def shared_lufs(*ranges):
    """Same mixer state in the suite's fixed 120 BPM, 4/4 passages only."""
    first = int(min(a for a, _ in ranges))
    end = math.ceil(max(b for _, b in ranges))
    windows = [{"from_s": (a - first) * 2, "to_s": (b - first) * 2} for a, b in ranges]
    r = tool("analyze_audio", {"from": first, "to": end, "windows": windows, "timeline": "none"})
    return [None if w["silent"] else w["loudness"]["integrated_lufs"] for w in r["windows"]]


def expect_lufs(name, want, frm=1, to=3, tol=0.6):
    got, _ = lufs(frm, to)
    return check_lufs(name, want, got, tol)


def check_lufs(name, want, got, tol=0.6):
    if want is None:
        return report(got is None, name, f"{got} (want silence)")
    return report(got is not None and abs(got - want) <= tol, name, f"{got} LUFS (want {want} ± {tol})")


def sine_wav(path, seconds=16, rate=48000, freq=1000.0, amp=0.1):
    """Stereo 1 kHz sine, peak -20 dBFS: -20 LUFS integrated."""
    n = seconds * rate
    with open(path, "wb") as f:
        data = bytearray()
        for i in range(n):
            s = int(round(amp * 32767 * math.sin(2 * math.pi * freq * i / rate)))
            data += struct.pack("<hh", s, s)
        f.write(b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVE")
        f.write(b"fmt " + struct.pack("<IHHIIHH", 16, 1, 2, rate, rate * 4, 4, 16))
        f.write(b"data" + struct.pack("<I", len(data)) + data)


created = []  # track names to delete at the end, most recent last


def scenario_shared_delivery(wav, verify_delivery):
    """Use a controlled accompaniment and one actual vocal print. No new take for the comparison."""
    backing = tool("import_audio", {"track_name": PREFIX + "PrintBacking", "files": [{"path": wav, "pos": 1}]})["track"]["id"]
    created.append(backing)
    voice = tool("add_track", {"type": "instrument", "name": PREFIX + "Print"})["id"]
    created.append(voice)
    try:
        if not tool("list_plugins", {"kind": "instrument", "track": voice, "filter": "Omnivocal"})["instruments"]:
            return skip("shared_delivery", "optional vocal instrument unavailable")
        verify_delivery(voice, backing)
    finally:
        tool("update_track", {"track": voice, "delete": True})
        created.remove(voice)
        tool("update_track", {"track": backing, "delete": True})
        created.remove(backing)


def scenario_map_pool_revert():
    if tool("cubase_status")["cubase"]["edition"] != "pro":
        return skip("map_pool_revert", "Pro edition required")
    if TEST_INSTRUMENT:
        preset = instrument_presets(1)[0]["preset"]
    else:
        presets = tool("list_presets", {"kind": "instrument", "query": "Large Strings VX", "limit": 5})["presets"]
        preset = next((p["preset"] for p in presets if p["name"] == "Large Strings VX"), None)
        if not preset:
            skip("map_pool_revert", "Large Strings VX unavailable")
            return

    def maps():
        return sorted(m["name"] for m in tool("get_expression_maps")["maps"])

    def create():
        tid = tool("add_track", {"type": "instrument", "name": PREFIX + "MapOwner"})["id"]
        created.append(tid)
        tool("load_preset", {"track": tid, "preset": preset})
        # No waiting in the client. A sampler may still be loading.
        result = tool("set_expression_map", {"track": tid, "from_instrument": True, "map": PREFIX + "Pool"})
        return tid, result["created"]

    owned = tool("begin_changes", {"name": "map assigned after close"})["change_set"]
    try:
        inst = tool("add_track", {"type": "instrument", "name": PREFIX + "LaterMap"})["id"]
        created.append(inst)
        tool("load_preset", {"track": inst, "preset": preset})
    finally:
        tool("end_changes")
    old = tool("revert_changes", {"change_set": owned})
    late = tool("set_expression_map", {"track": inst, "from_instrument": True, "map": PREFIX + "Outside"})["created"]
    changed = tool("revert_changes", {"change_set": owned})
    report(old["plan_id"] != changed["plan_id"] and all(i["status"] == "conflict" for i in changed["plan"]),
           "later map assignment prevents removal of its owner")
    tool("set_expression_map", {"track": inst, "map": None})
    tool("delete_expression_map", {"map": late})
    before = maps()
    tid, name = create()
    tool("set_expression_map", {"track": tid, "map": None})
    cs = tool("begin_changes", {"name": "map reassignment"})["change_set"]
    try:
        tool("set_expression_map", {"track": tid, "map": name})
    finally:
        tool("end_changes")
    other = tool("set_expression_map", {"track": tid, "map": PREFIX + "Later", "from_instrument": True})["created"]
    plan = tool("revert_changes", {"change_set": cs})
    report(plan["plan"][0]["status"] == "conflict" and tool("get_expression_maps", {"track": tid})["map"] == other,
           "later map assignment is protected")
    tool("set_expression_map", {"track": tid, "map": None})
    tool("delete_expression_map", {"map": other})
    tool("set_expression_map", {"track": tid, "map": None})
    tool("update_track", {"track": tid, "delete": True})
    created.remove(tid)
    report(maps() == sorted(before + [name]), "map remains visible without its owner track")
    report(tool("delete_expression_map", {"map": name})["verified"] and maps() == before,
           "delete a project map after its last track is gone")
    cs = tool("begin_changes", {"name": "map pool rollback"})["change_set"]
    try:
        tid, name = create()
    finally:
        tool("end_changes")
    result = tool("revert_changes", {"change_set": cs, "confirm": True})
    remaining = {t["id"] for t in tool("project_overview")["tracks"]}
    if tid not in remaining:
        created.remove(tid)
    report(result["complete"] and tid not in remaining and maps() == before,
           "revert removes both the instrument and its project map", str(result)[:350])


def scenario_incremental_rollback():
    # Cross a capture batch boundary and rewrite two previously read parts.
    ids = []
    cs = tool("begin_changes", {"name": "incremental rollback"})["change_set"]
    try:
        for i in range(5):
            tid = tool("add_track", {"type": "instrument", "name": PREFIX + "Cache" + str(i)})["id"]
            ids.append(tid)
            created.append(tid)
            tool("write_notes", {"track": tid, "start": 1, "notes": [{"pitch": 55+i, "length": 1}]})
        tool("set_mixer", {"track": ids[1], "volume_db": -12})
        tool("write_notes", {"track": ids[0], "start": 1, "notes": [{"pitch": 62, "start": 2}]})
        tool("write_notes", {"track": ids[-1], "start": 1, "notes": [{"pitch": 64, "start": 2}]})
    finally:
        tool("end_changes")
    result = tool("revert_changes", {"change_set": cs, "confirm": True})
    remaining = {t["id"] for t in tool("project_overview")["tracks"]}
    for tid in ids:
        if tid not in remaining:
            created.remove(tid)
    report(result["complete"] and not remaining.intersection(ids),
           "incremental undo agrees with fresh reads across channel batches", str(result)[:350])


def scenario_imported_mixer_revert(wav):
    cs = tool("begin_changes", {"name": "import and mix"})["change_set"]
    try:
        tid = tool("import_audio", {"track_name": PREFIX + "MixImport", "files": [{"path": wav}]})["track"]["id"]
        created.append(tid)
        tool("set_mixer", {"track": tid, "volume_db": -5})
        tool("set_channel_strip", {"track": tid, "bypass": True})
        tool("set_channel_eq", {"track": tid, "bands": [{"band": 2, "on": True, "gain_db": -1}]})
        tool("set_insert", {"track": tid, "slot": 1, "plugin": "Compressor"})
        tool("set_insert", {"track": tid, "slot": 1, "bypass": True})
        tool("write_automation", {"track": tid, "param": "pan", "read": False,
                                  "points": [{"pos": 1, "value": 0}, {"pos": 2, "value": -5}]})
        tool("try_mix_experiment", {"track": tid, "from": 1, "to": 3, "kind": "dip", "amount": -1})
    finally:
        tool("end_changes")
    result = tool("revert_changes", {"change_set": cs, "confirm": True})
    remaining = {t["id"] for t in tool("project_overview")["tracks"]}
    if tid not in remaining:
        created.remove(tid)
    report(result["complete"] and tid not in remaining, "import and mixer edits revert together", str(result)[:350])


def scenario_rollback_sources_and_lanes():
    def add(kind, label):
        tid = tool("add_track", {"type": kind, "name": PREFIX + label})["id"]
        created.append(tid)
        return tid

    def change(name, method, args):
        cs = tool("begin_changes", {"name": name})["change_set"]
        try:
            result = tool(method, args)
        finally:
            tool("end_changes")
        return cs, result

    def preview(cs):
        return tool("revert_changes", {"change_set": cs})

    def revert(cs):
        return tool("revert_changes", {"change_set": cs, "plan_id": preview(cs)["plan_id"], "confirm": True})

    def sends(tid):
        return tool("get_sends", {"track": tid})["sends"]

    src = add("audio", "OldSource")
    dst = add("audio", "Detector")
    folders_before = {t["id"] for t in tool("project_overview")["tracks"]}
    add("fx", "LaterFX")
    add("fx", "OtherFX")
    for track in tool("project_overview")["tracks"]:
        if track["type"] == "folder" and track["id"] not in folders_before:
            created.insert(0, track["id"])
    tool("set_insert", {"track": dst, "slot": 1, "plugin": "Compressor"})
    fx = {"track": src, "slot": 1, "destination": PREFIX + "LaterFX", "on": True, "volume_db": -23}
    # Issue 119: a later slot must not invalidate an earlier send on the same track.
    before_sends = sends(src)
    cs = tool("begin_changes", {"name": "independent sends"})["change_set"]
    try:
        tool("set_send", fx)
        tool("set_send", {**fx, "slot": 3, "destination": PREFIX + "OtherFX", "volume_db": -15})
    finally:
        tool("end_changes")
    steps = preview(cs)["plan"]
    report(len(steps) == 2 and all(step["status"] == "will do" for step in steps),
           "sparse sends are independently restorable", steps)
    report(revert(cs)["complete"] and sends(src) == before_sends,
           "one confirmation restores both sends")
    tool("set_send", fx)
    first, _ = change("level", "set_send", {"track": src, "slot": 1, "volume_db": -11})
    stale_plan = preview(first)
    later_set, _ = change("manual level", "set_send", {"track": src, "slot": 1, "volume_db": -7})
    stale = tool("revert_changes", {"change_set": first, "plan_id": stale_plan["plan_id"], "confirm": True})
    report(stale.get("plan_changed") and preview(first)["plan"][0]["status"] == "conflict"
           and sends(src)[0]["volume_db"] == -7, "later edit at the same send slot is protected")
    report(revert(later_set)["complete"] and revert(first)["complete"] and sends(src)[0]["volume_db"] == -23,
           "send levels can be reverted newest first")
    sc = {"track": dst, "slot": 1}
    tool("set_sidechain", {**sc, "sources": [src], "level_db": -17, "pre_fader": True})
    tool("set_send", {"track": src, "slot": 2, "on": False})
    tool("set_send", {"track": src, "slot": 1, "destination": None})
    old = sends(src)
    cs, _ = change("gap", "set_sidechain", {**sc, "active": False})
    report(revert(cs)["complete"] and sends(src) == old and old[0]["slot"] == 2,
           "sidechain restore keeps exact slot, switch, gain and pre-fader")
    cs, _ = change("later destination", "set_sidechain", {**sc, "active": False})
    plan = preview(cs)
    tool("set_send", {**fx, "slot": 2})
    later = sends(src)
    stale = tool("revert_changes", {"change_set": cs, "plan_id": plan["plan_id"], "confirm": True})
    report(stale.get("plan_changed") and not revert(cs)["complete"] and sends(src) == later,
           "later FX send blocks the entire sidechain restore")
    tool("set_send", {"track": src, "slot": 2, "destination": None})
    tool("update_track", {"track": src, "name": PREFIX + "RealSource"})
    other = add("audio", "OldSource")
    unrelated_before = sends(other)  # Cubase may initialize inactive sends from its last channel settings.
    restored, actual, unrelated = revert(cs), sends(src), sends(other)
    report(restored["complete"] and actual == old and unrelated == unrelated_before,
           "original identity wins over reused sidechain source name",
           {"restore": restored, "before": old, "after": actual, "unrelated_before": unrelated_before, "unrelated_after": unrelated})

    cs, added = change("owner", "add_track", {"type": "audio", "name": PREFIX + "Owner"})
    tid = added["id"]
    created.append(tid)
    tool("set_recording_setup", {"tracks": [{"track": tid, "armed": True}]})
    report(preview(cs)["plan"][0]["status"] == "conflict", "later arming protects the new track")
    tool("set_recording_setup", {"tracks": [{"track": tid, "armed": False}]})
    def mixer():
        return tool("get_mixer", {"track": tid})["channels"][0]
    before = mixer()["volume_db"]
    auto, _ = change("read on", "write_automation", {"track": tid, "read": True, "param": "volume",
                      "points": [{"pos": 1, "value": -9}, {"pos": 4, "value": -6}]})
    for _ in range(20):
        if mixer()["volume_db"] != before:
            break
        time.sleep(.05)
    report(revert(auto)["complete"] and mixer()["volume_db"] == before and not mixer()["automation_read"],
           "default volume lane restores static fader")
    pan, _ = change("pan lane", "write_automation", {"track": tid, "read": False, "param": "pan",
                     "points": [{"pos": 1, "value": 35}, {"pos": 4, "value": -35}]})
    report(revert(pan)["complete"] and revert(cs)["complete"] and
           tid not in [t["id"] for t in tool("project_overview")["tracks"]], "nested pan rollback removes empty audio owner")
    if tid not in [t["id"] for t in tool("project_overview")["tracks"]]:
        created.remove(tid)


def scenario_nested_group_revert():
    initial = [t["id"] for t in tool("project_overview")["tracks"]]
    group = PREFIX + "NestedBus"
    cs = tool("begin_changes", {"name": "nested bus"})["change_set"]
    try:
        gid = tool("add_track", {"type": "group", "name": group})["id"]
        tid = tool("add_track", {"type": "audio", "name": PREFIX + "NestedChild"})["id"]
        created.extend([gid, tid])
        tool("set_mixer", {"track": tid, "output": group})
    finally:
        tool("end_changes")
    inner = tool("begin_changes", {"name": "nested pan"})["change_set"]
    try:
        tool("write_automation", {"track": tid, "param": "pan", "read": False,
                                  "points": [{"pos": 1, "value": -80}, {"pos": 9, "value": 80}]})
    finally:
        tool("end_changes")
    for change in (inner, cs):
        rev = tool("revert_changes", {"change_set": change, "confirm": True})
        report(rev["complete"], "nested rollback completes", str(rev))
    remaining = [t["id"] for t in tool("project_overview")["tracks"]]
    for tid in (gid, tid):
        if tid not in remaining:
            created.remove(tid)
    report(initial == remaining, "nested automation undo leaves no group or new folder")


def scenario_own_change_revert():
    """Nobody touches Cubase here: time alone must not turn the suite's own change into a hand edit."""
    def check(title, wait):
        cs = tool("begin_changes", {"name": "own change"})["change_set"]
        try:
            tid = tool("add_track", {"type": "audio", "name": PREFIX + "Own"})["id"]
            created.append(tid)
        finally:
            tool("end_changes")
        wait()
        plan = tool("revert_changes", {"change_set": cs})["plan"]
        done = tool("revert_changes", {"change_set": cs, "confirm": True})["complete"]
        left = [t["id"] for t in tool("project_overview")["tracks"]]
        if tid not in left:
            created.remove(tid)
        report(done and tid not in left and [i["status"] for i in plan] == ["will do"] and plan[0]["action"].startswith("undo ("),
               "own change is undone " + title, json.dumps(plan)[:400])

    def unwatched():  # get_events counts as listening for 60 s; the one after the wait starts the watcher again
        time.sleep(62)
        tool("get_events", {"limit": 1})
        time.sleep(1)

    tool("get_events", {"limit": 1})
    check("at once", lambda: None)
    check("after Cubase's late reports of it", lambda: time.sleep(2.5))
    check("when a listener starts after a minute without one", unwatched)


def scenario_rollback_scope():
    def change(*calls):
        cs = tool("begin_changes", {"name": "restore scope"})["change_set"]
        try:
            for method, args in calls:
                result = tool(method, args)
        finally:
            tool("end_changes")
        return cs, result

    def preview(cs):
        return tool("revert_changes", {"change_set": cs})

    cs, result = change(("add_track", {"type": "audio", "name": PREFIX + "Restore"}))
    tid = result["id"]
    created.append(tid)
    old = preview(cs)
    tool("set_mixer", {"track": tid, "volume_db": -10})
    report(preview(cs)["plan_id"] != old["plan_id"] and preview(cs)["plan"][0]["status"] == "conflict",
           "owned audio track protects subsequent fader edits")
    cs, _ = change(("set_mixer", {"track": tid, "volume_db": -8}), ("set_mixer", {"track": tid, "pan": 22}))
    old = preview(cs)
    tool("set_mixer", {"track": tid, "volume_db": -12})
    plan = preview(cs)
    report(plan["plan_id"] != old["plan_id"] and sorted(i["status"] for i in plan["plan"]) == ["conflict", "will do"],
           "pan and volume have independent conflicts")
    before = tool("get_channel_strip", {"track": tid})
    cs, _ = change(("set_channel_strip", {"track": tid, "module": "compressor", "load": "Standard Compressor", "bypass": True}))
    rev = tool("revert_changes", {"change_set": cs, "confirm": True})
    after = tool("get_channel_strip", {"track": tid})
    report(rev["complete"] and before["modules_bypass"] == after["modules_bypass"] and before["modules"] == after["modules"],
           "strip unload restores global bypass")
    tool("set_insert", {"track": tid, "slot": 1, "plugin": "Compressor"})
    knobs = {"track": tid, "slot": 1, "params": [{"index": 0, "normalized": .41}, {"index": 1, "normalized": .36}]}
    cs, _ = change(("set_plugin_params", knobs))
    old = preview(cs)
    tool("set_plugin_params", {**knobs, "params": [{"index": 0, "normalized": .66}]})
    report(preview(cs)["plan_id"] != old["plan_id"], "partial parameter restore invalidates the plan id")


def scenario_rollback_identity(wav):
    def add(label):
        tid = tool("add_track", {"type": "audio", "name": label})["id"]
        created.append(tid)
        return tid

    def insert(ref):
        tool("set_insert", {"track": ref, "slot": 1, "plugin": "Compressor"})

    def state(tid):
        return (tool("get_channel_strip", {"track": tid})["modules_bypass"],
                [p["plugin"] for p in tool("get_inserts", {"track": tid})["inserts"]])

    def conflict(cs, plan):
        current = tool("revert_changes", {"change_set": cs})
        return current["plan_id"] != plan["plan_id"] and any(i["status"] == "conflict" for i in current["plan"])

    name = PREFIX + "Identity"
    tid = add(name)
    volume = lambda: tool("get_mixer", {"track": tid})["channels"][0]["volume_db"]
    original = volume()
    cs = tool("begin_changes", {"name": "rename after fader"})["change_set"]
    tool("set_mixer", {"track": name, "volume_db": -8})
    tool("update_track", {"track": tid, "name": name + " renamed"})
    tool("end_changes")
    report(tool("revert_changes", {"change_set": cs, "confirm": True})["complete"] and volume() == original,
           "rename does not invalidate a fader restore by name")
    cs = tool("begin_changes", {"name": "reuse a name"})["change_set"]
    tool("set_channel_strip", {"track": name, "bypass": True})
    insert(name)
    tool("end_changes")
    tool("update_track", {"track": tid, "name": name + " original"})
    other = add(name)
    tool("set_channel_strip", {"track": other, "bypass": True})
    insert(other)
    expected = state(other)
    rv = tool("revert_changes", {"change_set": cs, "confirm": True})
    report(rv["complete"] and state(tid) == (False, []) and state(other) == expected,
           "name reuse cannot redirect channel strip or insert restoration")
    cs = tool("begin_changes", {"name": "later threshold"})["change_set"]
    insert(tid)
    tool("end_changes")
    preview = tool("revert_changes", {"change_set": cs})
    tool("set_plugin_params", {"track": tid, "slot": 1, "params": [{"index": 0, "normalized": 0.42}]})
    report(conflict(cs, preview), "a later compressor edit invalidates the slot removal plan")
    cs = tool("begin_changes", {"name": "later volume"})["change_set"]
    imported = tool("import_audio", {"files": [{"path": wav}], "track_name": PREFIX + "Late"})["track"]["id"]
    created.append(imported)
    tool("set_mixer", {"track": imported, "volume_db": -4})
    tool("end_changes")
    preview = tool("revert_changes", {"change_set": cs})
    tool("set_mixer", {"track": imported, "volume_db": -10})
    report(conflict(cs, preview), "a later fader edit invalidates the imported track undo")
    for t in (other, tid, imported):
        tool("update_track", {"track": t, "delete": True})
        created.remove(t)


def scenario_locator_ramp():
    before = tool("locators")
    # No intervening read or delay. The new tempo map can arrive before
    # Cubase has recalculated the locators in seconds.
    for attempt in range(8):
        cs = tool("begin_changes", {"name": "tempo after locators"})["change_set"]
        try:
            tool("locators", {"left": 3, "right": 8})
            tool("set_tempo", {"at": 9, "bpm": 90, "ramp": True})
        finally:
            tool("end_changes")
        result = tool("revert_changes", {"change_set": cs, "confirm": True})
        after = tool("locators")
        if not report(result["complete"] and all(after[k] == before[k] for k in ("left", "right")),
                      f"tempo ramp rollback {attempt + 1} preserves locators", str(result)[:600]):
            return
    cs = tool("begin_changes", {"name": "protect later locator change"})["change_set"]
    try:
        tool("locators", {"left": 3, "right": 8})
    finally:
        tool("end_changes")
    try:
        later = tool("locators", {"left": 4, "right": 7})
        preview = tool("revert_changes", {"change_set": cs})
        after = tool("locators")
        report(conflict(preview, cs) and all(after[k] == later[k] for k in ("left", "right")),
               "a subsequent locator edit remains a conflict", str(preview)[:350])
    finally:
        tool("locators", {k: before[k] for k in ("left", "right")})


def scenario_history_gap():
    H = PREFIX + "Gap"
    h = tool("add_track", {"type": "audio", "name": H})["id"]
    created.append(h)
    v0 = tool("get_mixer", {"track": h})["channels"][0]["volume_db"]

    def edits(name, n):
        cs = tool("begin_changes", {"name": name})["change_set"]
        for i in range(n):
            tool("set_mixer", {"track": h, "volume_db": round(-20 + (i % 40) * 0.25, 2)})
        tool("end_changes")
        return cs
    old = edits("LiveTest gap: old", 1)
    big = edits("LiveTest gap: 501", 501)
    lc = {c["change_set"]: c for c in tool("list_changes", {"limit": 50})["change_sets"]}
    report(lc.get(old, {}).get("missing_from_history") == 1 and lc.get(big, {}).get("missing_from_history") == 1,
           "list_changes marks sets whose oldest changes left the history", json.dumps({k: lc.get(k, {}).get("missing_from_history") for k in (old, big)}))
    p_old = tool("revert_changes", {"change_set": old})
    report([x["status"] for x in p_old["plan"]] == ["unsupported"] and "history" in p_old["plan"][0].get("why", ""),
           "a set whose every change expired: the preview says so, nothing to do", json.dumps(p_old["plan"])[:200])
    p_big = tool("revert_changes", {"change_set": big})
    report(any(x["status"] == "unsupported" and "500" in x.get("why", "") for x in p_big["plan"]),
           "501 changes: the preview names the missing one", json.dumps(p_big["plan"][-1])[:200])
    r_big = tool("revert_changes", {"change_set": big, "confirm": True}, timeout=600)
    v1 = tool("get_mixer", {"track": h})["channels"][0]["volume_db"]
    report(r_big["complete"] is False and abs(v1 - (-20)) < 0.05,
           "501 changes: reverted as far as the history reaches (the first edit stays), not reported complete",
           json.dumps({"complete": r_big["complete"], "volume_db": v1}))
    r_old = tool("revert_changes", {"change_set": old, "confirm": True})
    report(r_old["complete"] is False, "a set whose every change expired is never reported reverted", json.dumps(r_old)[:200])
    tool("set_mixer", {"track": h, "volume_db": v0})
    full = edits("LiveTest gap: 500", 500)
    report("missing_from_history" not in {c["change_set"]: c for c in tool("list_changes", {"limit": 5})["change_sets"]}.get(full, {}),
           "500 changes all stay in the history")
    r_full = tool("revert_changes", {"change_set": full, "confirm": True}, timeout=600)
    v2 = tool("get_mixer", {"track": h})["channels"][0]["volume_db"]
    report(r_full["complete"] is True and abs(v2 - v0) < 0.05, "500 changes: reverted completely, the volume is back",
           json.dumps({"complete": r_full["complete"], "volume_db": v2, "v0": v0}))
    tool("update_track", {"track": h, "delete": True})
    created.remove(h)


def scenario_imp(A, wav):
    r = tool("import_audio", {"track_name": A, "files": [{"path": wav, "pos": 1, "name": "LT clip"}]})
    created.append(A)
    ev = r.get("track", {}).get("events", [])
    report(r.get("track", {}).get("name") == A and len(ev) == 1 and ev[0]["id"] and
           (ev[0]["name"] == "LT clip" or "name_note" in r),
           "import_audio: the result names the track and its events as they are in the project", json.dumps(r)[:300])
    expect_lufs("import_audio: -20 LUFS sine audible", -20)
    report(r.get("format", {}).get("channels") == 2 and r["format"]["verified"],
           "import_audio: stereo channel confirmed", str(r.get("format")))


def scenario_stereo_import(wav, A):
    # Equal samples on L and R hide a mono fold-down. Keep one side of the fixture at a time.
    with open(wav, "rb") as f:
        original = f.read()
    files = []
    for side in (0, 1):
        data = bytearray(original)
        for offset in (44 + 2 * (1 - side), 45 + 2 * (1 - side)):
            data[offset::4] = bytes(len(data[offset::4]))
        path = wav[:-4] + f"-side{side}.wav"
        with open(path, "wb") as f:
            f.write(data)
        files.append({"path": path, "pos": 1 + side * 64})
    name = A + " Stereo"
    r = tool("import_audio", {"track_name": name, "files": files})
    created.append(name)
    try:
        for file, active, muted in zip(files, ("left", "right"), ("right", "left")):
            pos = file["pos"]
            x = tool("analyze_audio", {"from": pos, "to": pos + 1, "tracks": [r["track"]["id"]], "timeline": "none"})
            st = x["stereo"]
            report(isolated(st["rms_dbfs_" + active], st["rms_dbfs_" + muted]),
                   "import_audio: only " + active + " audible", str(st))
    finally:
        tool("update_track", {"track": name, "delete": True})
        created.remove(name)

    # Cubase asks before it changes a channel's format (unless the user has turned the question off). The import
    # answers it for its own track: it comes back by itself, each time, and the track really is stereo.
    with open(wav, "rb") as f:
        both = f.read()
    rate, = struct.unpack("<I", both[24:28])
    mono_data = b"".join(both[i:i + 2] for i in range(44, len(both), 4))
    mono = wav[:-4] + "-mono.wav"
    with open(mono, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", 36 + len(mono_data)) + b"WAVEfmt " +
                struct.pack("<IHHIIHH", 16, 1, 1, rate, rate * 2, 2, 16) + b"data" + struct.pack("<I", len(mono_data)) + mono_data)
    tracks = {t["id"] for t in tool("project_overview")["tracks"]}
    for i, (path, channels) in enumerate(((files[0]["path"], 2), (files[1]["path"], 2), (mono, 1))):
        name = f"{A} Row{i}"
        t0 = time.time()
        r = tool("import_audio", {"track_name": name, "files": [{"path": path, "pos": 1}]}, timeout=30)
        took = time.time() - t0
        created.append(name)
        report(r["format"].get("channels") == channels and r["format"]["verified"] and took < 10,
               f"import_audio: {'stereo' if channels == 2 else 'mono'} import {i + 1} in a row needs no answer from the user",
               f"{took:.1f} s, {r['format']}")
        if channels == 2:
            st = tool("analyze_audio", {"from": 1, "to": 2, "tracks": [r["track"]["id"]], "timeline": "none"})["stereo"]
            active, muted = ("left", "right") if i == 0 else ("right", "left")
            report(isolated(st["rms_dbfs_" + active], st["rms_dbfs_" + muted]), f"import_audio: import {i + 1} plays {active} only", str(st))
        tool("undo", {"steps": r["recovery"]["undo_steps"]})
        left = {t["id"] for t in tool("project_overview")["tracks"]}
        if report(left == tracks, f"import_audio: undo takes import {i + 1} back"):
            created.remove(name)


def scenario_volume(A):
    tool("set_mixer", {"track": A, "volume_db": -6})
    expect_lufs("set_mixer volume -6 dB", -26)
    tool("set_mixer", {"track": A, "volume_db": 0})
    expect_lufs("set_mixer volume back to 0 dB", -20)


def scenario_pan(A):
    tool("set_mixer", {"track": A, "pan": -100})
    _, left = lufs()
    tool("set_mixer", {"track": A, "pan": 100})
    _, right = lufs()
    tool("set_mixer", {"track": A, "pan": 0})
    _, centre = lufs()
    def lr(x):
        st = x["stereo"]
        return st["rms_dbfs_left"], st["rms_dbfs_right"]
    (ll, lr_), (rl, rr) = lr(left), lr(right)
    quiet = lambda v: v is None or v < -60  # noqa: E731
    report(ll is not None and quiet(lr_), "set_mixer pan hard left", f"L {ll} / R {lr_} dBFS")
    report(rr is not None and quiet(rl), "set_mixer pan hard right", f"L {rl} / R {rr} dBFS")
    bc = centre["stereo"]["balance_db"]
    report(bc is not None and abs(bc) < 0.5, "set_mixer pan centre", f"balance {bc} dB")


def scenario_mute(A):
    tool("set_mixer", {"track": A, "mute": True})
    expect_lufs("set_mixer mute: silent", None)
    tool("set_mixer", {"track": A, "mute": False})
    expect_lufs("set_mixer unmute", -20)


def scenario_track_analysis(wav, A):
    d = os.path.dirname(wav)
    low, mid2 = os.path.join(d, "sine-100.wav"), os.path.join(d, "sine-1k-quiet.wav")
    sine_wav(low, freq=100.0)
    sine_wav(mid2, amp=0.07)  # 1 kHz, about -23 LUFS
    B, C = PREFIX + "Bass", PREFIX + "Mid2"
    tool("import_audio", {"track_name": B, "files": [{"path": low, "pos": 1}]})
    created.append(B)
    tool("import_audio", {"track_name": C, "files": [{"path": mid2, "pos": 1}]})
    created.append(C)
    tool("set_mixer", {"track": C, "solo": True})  # a solo the renders must leave as it was
    windows = [{"from_s": 0, "to_s": 1}, {"from_s": 1, "to_s": 2}]
    def buttons():
        return {v["id"]: (v.get("mute"), v.get("solo")) for v in tool("get_mixer")["channels"]}
    prior = buttons()
    r = tool("analyze_audio", {"from": 1, "to": 3, "tracks": [A], "timeline": "none", "windows": windows})
    report(buttons() == prior, "solo analysis restores the entire mixer including derived mutes and output")
    saved = tool("analyze_audio", {"file": r["file"], "revision": r["revision"], "windows": windows, "timeline": "none"})
    report(len(r["windows"]) == 2 and r["windows"] == saved["windows"] and saved["revision"] == r["revision"]
           and all(abs(w["loudness"]["integrated_lufs"] + 20) < .6 for w in saved["windows"]),
           "two windows from one solo render agree with verified file analysis")
    bad, why = tool_error("analyze_audio", {"file": r["file"], "revision": "stale"})
    report(bad and "revision" in why, "refuse stale render revision")
    got = r["loudness"]["integrated_lufs"]
    report(got is not None and abs(got + 20) <= 0.6, "analyze_audio tracks: only the given track", f"{got} LUFS {r.get('tracks')}")
    solos = {c["track"]: c.get("solo") for c in tool("get_mixer")["channels"]}
    report(solos.get(C) is True and solos.get(A) is False and solos.get(B) is False,
           "analyze_audio tracks: solo buttons restored", str({k: v for k, v in solos.items() if k.startswith(PREFIX)}))
    tool("set_mixer", {"track": C, "solo": False})
    tool("set_mixer", {"track": B, "mute": True})
    tool("set_mixer", {"track": C, "solo": True})
    prior = buttons()
    bad, why = tool_error("analyze_audio", {"from": 1, "to": 2, "tracks": [B]})
    report(bad and "muted" in why and buttons() == prior, "rejected muted solo restores manual mute and previous solo")
    tool("set_mixer", {"track": C, "solo": False})
    tool("set_mixer", {"track": B, "mute": False})
    cur35 = tool("get_events", {"types": ["render.finished"]}, client="cubase-mcp live test (watching)").get("cursor")  # a client is not told its own
    cmp = tool("compare_tracks", {"tracks": [A, B, C], "from": 1, "to": 3})
    bad35, _ = tool_error("compare_tracks", {"tracks": [A, "No Such Track 35"], "from": 1, "to": 3})
    ev35 = tool("get_events", {"cursor": cur35, "types": ["render.finished"]}, client="cubase-mcp live test (watching)").get("events", [])
    files35 = [t.get("file") for t in cmp.get("tracks", []) if t.get("file")]
    report(bad35 and len(ev35) == 1 and ev35[0].get("tool") == "compare_tracks" and len(files35) == 3 and
           sorted(ev35[0].get("files", [])) == sorted(files35),
           "render.finished: a comparison of several tracks names every file; a failed call announces nothing (#35)", json.dumps(ev35)[:300])
    lead = cmp["band_leaders"]
    report(lead.get("mid", {}).get("track") == A and lead.get("bass", {}).get("track") == B,
           "compare_tracks: band leaders", json.dumps({k: v["track"] for k, v in lead.items()}))
    conf = {c["band"]: sorted(c["levels_db"]) for c in cmp["conflicts"]}
    report(conf.get("mid") == sorted([A, C]) and "bass" not in conf, "compare_tracks: conflict A/Mid2 in mid only", json.dumps(conf))
    solos = [c["track"] for c in tool("get_mixer")["channels"] if c.get("solo")]
    report(not solos, "compare_tracks: no solo left", str(solos))
    mc = next((c for c in cmp["conflicts"] if c["band"] == "mid"), {})
    ov = (mc.get("overlap") or [{}])[0]
    report(ov.get("overlap_s", 0) > 1.5 and ov.get("strongest_ranges") and ov["strongest_ranges"][0]["from"].startswith("1."),
           "compare_tracks: the conflict says when they sound together, as positions", json.dumps(ov)[:300])
    ids = {t["name"]: t["id"] for t in tool("project_overview")["tracks"]}
    report(sorted(ov.get("track_ids", [])) == sorted([ids.get(A), ids.get(C)]) and all(i.startswith("trk_") for i in ov.get("track_ids", [])),
           "compare_tracks: the conflict names the tracks by their Cubase ids, not by what the call passed", json.dumps(ov.get("track_ids")))
    # issue #47: two bass tones that take turns (bar 5 and bar 7) are not a conflict, they alternate
    t1, t2 = os.path.join(d, "turn-a.wav"), os.path.join(d, "turn-b.wav")
    sine_wav(t1, seconds=2, freq=100.0)
    sine_wav(t2, seconds=2, freq=100.0)
    T1, T2 = PREFIX + "TurnA", PREFIX + "TurnB"
    tool("import_audio", {"track_name": T1, "files": [{"path": t1, "pos": 5}]})
    created.append(T1)
    tool("import_audio", {"track_name": T2, "files": [{"path": t2, "pos": 7}]})
    created.append(T2)
    alt = tool("compare_tracks", {"tracks": [T1, T2], "from": 5, "to": 9})
    report(not any(c["band"] == "bass" for c in alt["conflicts"]) and any(c["band"] == "bass" for c in alt.get("alternating", [])),
           "compare_tracks: instruments that take turns are listed as alternating, not as a conflict",
           json.dumps({"conflicts": [c["band"] for c in alt["conflicts"]], "alternating": [c["band"] for c in alt.get("alternating", [])]}))
    for t in (T2, T1):
        tool("update_track", {"track": t, "delete": True})
        created.remove(t)
    for t in (C, B):
        tool("update_track", {"track": t, "delete": True})
        created.remove(t)
    expect_lufs("tracks removed again", -20)


def scenario_routing(A):
    G, F = PREFIX + "Route", PREFIX + "Folder"
    before = {t["id"] for t in tool("project_overview")["tracks"]}
    g = tool("add_track", {"name": G, "type": "group"})
    created.append(G)
    if g.get("undo_steps") == 2:  # the suite created the group folder: delete it last (by id)
        created.insert(0, next((t["id"] for t in tool("project_overview")["tracks"]
                                if t["id"] not in before and t.get("type") == "folder"), None))
    tool("add_track", {"name": F, "type": "folder"})
    created.append(F)
    out = tool("set_mixer", {"track": A, "output": G})
    report(out.get("output") == G, "set_mixer output to a group", str(out.get("output")))
    tool("set_mixer", {"track": G, "volume_db": -6})
    expect_lufs("output through the group: group fader -6 dB", -26)
    tool("set_mixer", {"track": G, "volume_db": 0})
    try:
        tool("set_mixer", {"track": G, "output": A})
        report(False, "set_mixer refuses a feedback routing")
    except ToolError as e:
        report("offered" in str(e), "set_mixer refuses a feedback routing", str(e)[:120])
    tool("update_track", {"track": A, "folder": F})
    where = {t["name"]: t.get("folder") for t in tool("project_overview")["tracks"]}
    mix = tool("get_mixer", {"track": A})["channels"][0]
    report(where.get(A) == F and mix.get("output") == G, "update_track folder: moved, keeps its routing", f"{where.get(A)} {mix.get('output')}")
    expect_lufs("moved track still sounds", -20)
    tool("undo")
    where = {t["name"]: t.get("folder") for t in tool("project_overview")["tracks"]}
    report(where.get(A) is None, "undo of the folder move", str(where.get(A)))
    tool("update_track", {"track": A, "folder": F})
    tool("update_track", {"track": A, "folder": None})
    where = {t["name"]: t.get("folder") for t in tool("project_overview")["tracks"]}
    report(where.get(A) is None, "update_track folder null: top level", str(where.get(A)))
    out = tool("set_mixer", {"track": A, "output": "Stereo Out"})
    report(out.get("output") == "Stereo Out", "set_mixer output back to Stereo Out", str(out.get("output")))
    expect_lufs("routing restored", -20)
    for t in (F, G):
        tool("update_track", {"track": t, "delete": True})
        created.remove(t)


def scenario_sidechain(wav, A):
    d = os.path.dirname(wav)
    low = os.path.join(d, "sine-100-loud.wav")
    sine_wav(low, freq=100.0, amp=0.5)
    K = PREFIX + "Key"
    tool("import_audio", {"track_name": K, "files": [{"path": low, "pos": 1}]})
    created.append(K)
    original_sends = tool("get_sends", {"track": K})["sends"]
    tool("set_mixer", {"track": K, "output": None})  # heard only through the side-chain
    tool("set_insert", {"track": A, "slot": 1, "plugin": "Compressor"})
    tool("set_plugin_params", {"track": A, "slot": 1, "params": [{"index": 0, "value": "-20"}, {"index": 1, "value": "8"},
                                                                    {"index": 7, "value": "Off"}]})
    r = tool("set_sidechain", {"track": A, "slot": 1, "sources": [K]})
    sc = r["sidechain"]
    report(sc["active"] and sc.get("input") and [x["track"] for x in sc["sources"]] == [K], "set_sidechain: active, fed by the key track", json.dumps(sc))
    got, _ = lufs()
    report(got is not None and got < -29, "side-chain ducks the sine (compressor listens to the key)", f"{got} LUFS")
    tool("set_sidechain", {"track": A, "slot": 1, "sources": []})
    expect_lufs("side-chain without sources: no ducking", -20)
    tool("set_sidechain", {"track": A, "slot": 1, "sources": [K]})
    r = tool("set_sidechain", {"track": A, "slot": 1, "active": False})
    sends = [s_ for s_ in tool("get_sends", {"track": K})["sends"] if s_.get("destination")]
    report(not r["sidechain"]["active"] and sends == original_sends,
           "set_sidechain off clears its feeds and preserves other sends", str(sends))
    try:
        tool("set_insert", {"track": A, "slot": 2, "plugin": "DJ-Eq"})
        tool("set_sidechain", {"track": A, "slot": 2, "active": True})
        report(False, "set_sidechain refuses a plug-in without side-chain input")
    except ToolError as e:
        report("no side-chain input" in str(e), "set_sidechain refuses a plug-in without side-chain input", str(e)[:100])
    for slot in (2, 1):
        tool("set_insert", {"track": A, "slot": slot, "plugin": None, "discard": True})
    tool("set_mixer", {"track": K, "output": "Stereo Out"})
    tool("update_track", {"track": K, "delete": True})
    created.remove(K)
    expect_lufs("side-chain test cleaned up", -20)


def scenario_inserts(A):
    tool("set_insert", {"track": A, "slot": 1, "plugin": "DJ-Eq"})
    ins = tool("get_inserts", {"track": A})
    report("DJ-Eq" in json.dumps(ins), "set_insert DJ-Eq / get_inserts")
    params = tool("get_plugin_params", {"track": A, "slot": 1})
    report("MidGain" in json.dumps(params), "get_plugin_params names (MidGain)")
    tool("set_plugin_params", {"track": A, "slot": 1, "params": [{"name": "MidGain", "value": -12}]})
    got, _ = lufs()
    report(got is not None and got < -24, "set_plugin_params MidGain -12 dB cuts the 1 kHz sine", f"{got} LUFS")
    tool("set_insert", {"track": A, "slot": 1, "bypass": True})
    expect_lufs("set_insert bypass", -20)
    tool("set_insert", {"track": A, "slot": 1, "plugin": None, "discard": True})
    expect_lufs("set_insert remove", -20)
    report("DJ-Eq" not in json.dumps(tool("get_inserts", {"track": A})), "insert slot empty again")
    # a stepped list value is set by its shown text (Cubase's own parser reads "1 / 4" as a number)
    tool("set_insert", {"track": A, "slot": 1, "plugin": "PingPongDelay"})
    ch = tool("set_plugin_params", {"track": A, "slot": 1, "params": [{"name": "SyncNote", "value": "1 / 4"}]})["changed"]
    report(ch and ch[0].get("value") == "1 / 4", "set_plugin_params: a stepped value by its shown text", json.dumps(ch)[:200])
    # a revert takes back parameter by parameter: one changed again since keeps its value, the others go back
    def pv(name):
        return next(x for x in tool("get_plugin_params", {"track": A, "slot": 1})["params"] if x["name"] == name)["value"]
    fb0, mix0 = pv("Feedback"), pv("Mix")
    csp = tool("begin_changes", {"name": "LiveTest params"})["change_set"]
    tool("set_plugin_params", {"track": A, "slot": 1, "params": [{"name": "Feedback", "normalized": 0.9}, {"name": "Mix", "normalized": 0.9}]})
    tool("end_changes")
    tool("set_plugin_params", {"track": A, "slot": 1, "params": [{"name": "Mix", "normalized": 0.2}]})
    mix_hand = pv("Mix")
    pl = tool("revert_changes", {"change_set": csp})
    rv = tool("revert_changes", {"change_set": csp, "confirm": True, "plan_id": pl["plan_id"]})
    report(rv.get("applied") and pv("Feedback") == fb0 and pv("Mix") == mix_hand and fb0 != mix_hand,
           "revert_changes: a plug-in parameter changed since keeps its value, the other one goes back",
           json.dumps(pl.get("plan"))[:300])
    bad = tool_error("set_plugin_params", {"track": A, "slot": 1, "params": [{"name": "No Such Param", "value": 1}]})
    report(bad[0] and len(bad[1]) < 2000 and "nothing to take back" in bad[1], "an unknown parameter: a short error", str(len(bad[1])))
    tool("set_insert", {"track": A, "slot": 1, "plugin": None, "discard": True})


def scenario_channel_strip(A):
    cs = tool("get_channel_strip", {"track": A, "params": False})
    bands = cs.get("eq", {}).get("bands", [])
    kinds = [m["kind"] for m in cs.get("modules", [])]
    report(len(bands) == 4 and {"gate", "compressor", "limiter"} <= set(kinds), "get_channel_strip: 4 EQ bands, modules",
           f"{len(bands)} bands, {kinds}")
    old = bands[1] if len(bands) > 1 else {}
    r = tool("set_channel_eq", {"track": A, "bands": [{"band": 2, "on": True, "type": "Parametric II",
                                                         "freq_hz": 1000, "gain_db": -12, "q": 1}]})
    b2 = r["eq"]["bands"][1]
    report(b2["on"] and b2["freq_hz"] == 1000 and b2["gain_db"] == -12, "set_channel_eq values", json.dumps(b2))
    got, _ = lufs()
    report(got is not None and got < -29, "set_channel_eq -12 dB at 1 kHz cuts the sine", f"{got} LUFS")
    tool("set_channel_eq", {"track": A, "bypass": True})
    expect_lufs("set_channel_eq bypass", -20)
    tool("set_channel_eq", {"track": A, "bypass": False, "bands": [
        {"band": 2, **{k: old[k] for k in ("on", "type", "freq_hz", "gain_db", "q") if k in old}}]})
    expect_lufs("channel EQ restored", -20)
    def eq():
        return tool("get_channel_strip", {"track": A, "params": False})["eq"]
    before = eq()
    bad, msg = tool_error("set_channel_eq", {"track": A, "bands": [{"band": 2, "gain_db": 40}]})
    report(bad and re.search(r"gain|24", msg, re.I) is not None and eq() == before,
           "invalid EQ gain refused without mutation", msg[:200])

    # issue #28: a load with a parameter batch that is refused leaves no module behind
    _, e = tool_error("set_channel_strip", {"track": A, "module": "gate", "load": "Noise Gate", "params": [{"name": "NoSuchParam", "value": 1}]})
    gs = tool("get_channel_strip", {"track": A})
    report("no parameter" in e and not any(m.get("module") == "Noise Gate" for m in gs.get("modules", [])) and "taken back" in e,
           "set_channel_strip: a refused parameter batch takes the module it loaded back", e[:140])
    g = tool("set_channel_strip", {"track": A, "module": "gate", "load": "Noise Gate"})["module"]
    thr = [p for p in g.get("params", []) if "thresh" in p["name"].lower()]
    report(g.get("module") == "Noise Gate" and thr, "set_channel_strip loads the Noise Gate", json.dumps(g)[:200])
    tool("set_channel_strip", {"track": A, "module": "gate", "params": [{"index": thr[0]["index"], "value": -6}]})
    got, _ = lufs()
    report(got is None or got < -40, "gate threshold above the signal closes the gate", f"{got} LUFS")
    tool("set_channel_strip", {"track": A, "module": "gate", "bypass": True})
    expect_lufs("gate bypassed", -20)
    tool("set_channel_strip", {"track": A, "module": "gate", "load": None, "discard": True})
    expect_lufs("gate unloaded", -20)


def scenario_recovery(A):
    def restore(r):
        for c in r["recovery"]["restore"]:
            tool(c["tool"], c["arguments"])

    def refused(name, args):
        try:
            tool(name, args)
            return ""
        except ToolError as e:
            return str(e)

    R = PREFIX + "Recover"
    r = tool("add_track", {"type": "instrument", "name": R})
    created.append(R)
    report(r["recovery"] == {"kind": "undo", "undo_steps": 1}, "recovery: add_track is 1 counted undo step", json.dumps(r["recovery"]))
    r = tool("write_notes", {"track": R, "start": 1, "notes": [{"pitch": 60}]})
    report(r["recovery"]["undo_steps"] == 2 and r["undo_steps"] == 2, "recovery: write_notes creating a part = 2 steps",
           json.dumps(r["recovery"]))
    r = tool("write_notes", {"track": R, "start": 1, "notes": [{"pitch": 64, "start": 1}]})
    report(r["recovery"]["undo_steps"] == 1, "recovery: write_notes into the existing part = 1 step", json.dumps(r["recovery"]))
    tool("undo", {"steps": 3})
    report(not any(p.get("notes") for p in tool("get_notes", {"track": R}).get("parts", [])),
           "recovery: undo with the counted steps removes part and notes")

    m0 = tool("get_mixer", {"track": A})["channels"][0]
    try:
        tool("set_mixer", {"track": A, "volume_db": -17, "output": "Missing-MCP-regression-bus"})
    except ToolError as exc:
        report((exc.recovery or {}).get("kind") == "unchanged" and "no output" in str(exc),
               "invalid output reports unchanged", str(exc))
    else:
        report(False, "invalid mixer output must be refused")
    report(tool("get_mixer", {"track": A})["channels"][0] == m0, "invalid output leaves all mixer values unchanged")
    r = tool("set_mixer", {"track": A, "volume_db": -9, "pan": 40})
    report(r["recovery"]["kind"] == "restore" and r["recovery"]["undo_steps"] == 0, "recovery: set_mixer is a restore", json.dumps(r["recovery"]))
    restore(r)
    m1 = tool("get_mixer", {"track": A})["channels"][0]
    report(abs(m1["volume_db"] - m0["volume_db"]) < 0.01 and abs(m1["pan"] - m0["pan"]) < 0.01, "recovery: set_mixer restore", f"{m0} -> {m1}")
    expect_lufs("recovery: level back after the mixer restore", -20)
    # values between the shown steps come back exactly, not rounded to 0.1 dB / 1 pan step
    tool("set_mixer", {"track": A, "volume_db": -3.37, "pan": 12.5})
    r = tool("set_mixer", {"track": A, "volume_db": -9, "pan": 40})
    ra = r["recovery"]["restore"][0]["arguments"]
    report(abs(ra["volume_db"] + 3.37) < 1e-4 and abs(ra["pan"] - 12.5) < 0.01, "recovery: set_mixer restores the exact value",
           json.dumps(ra))
    restore(r)
    r = tool("set_mixer", {"track": A, "volume_db": m0["volume_db"], "pan": m0["pan"]})
    ra = r["recovery"]["restore"][0]["arguments"]
    report(abs(ra["volume_db"] + 3.37) < 1e-4 and abs(ra["pan"] - 12.5) < 0.01, "recovery: after the restore the exact value is there",
           json.dumps(ra))
    tool("set_mixer", {"track": A, "volume_db": m0["volume_db"], "pan": m0["pan"]})

    e0 = tool("get_channel_strip", {"track": A, "params": False})["eq"]
    restore(tool("set_channel_eq", {"track": A, "bands": [{"band": 2, "on": True, "freq_hz": 1000, "gain_db": -12}]}))
    report(tool("get_channel_strip", {"track": A, "params": False})["eq"] == e0, "recovery: set_channel_eq restore")
    # a gain between the shown steps: the restore puts back the normalized value Cubase had
    tool("set_channel_eq", {"track": A, "bands": [{"band": 3, "gain_db": -3.337, "freq_hz": 1234.5}]})
    g1 = tool("set_channel_eq", {"track": A, "bands": [{"band": 3, "gain_db": -12, "freq_hz": 500}]})
    restore(g1)
    g2 = tool("set_channel_eq", {"track": A, "bands": [{"band": 3, "gain_db": -12, "freq_hz": 500}]})
    n1 = g1["recovery"]["restore"][0]["arguments"]["bands"][0].get("_normalized")
    n2 = g2["recovery"]["restore"][0]["arguments"]["bands"][0].get("_normalized")
    report(n1 and n1 == n2, "recovery: set_channel_eq restores the exact gain and frequency", f"{n1} / {n2}")
    restore(g2)
    tool("set_channel_eq", {"track": A, "bands": [{"band": 3, "gain_db": e0["bands"][2]["gain_db"], "freq_hz": e0["bands"][2]["freq_hz"]}]})

    r = tool("set_insert", {"track": A, "slot": 1, "plugin": "DJ-Eq"})
    report(r["recovery"]["kind"] == "restore", "recovery: an insert into an empty slot can be removed", json.dumps(r["recovery"]))
    p0 = tool("get_plugin_params", {"track": A, "slot": 1})["params"]
    restore(tool("set_plugin_params", {"track": A, "slot": 1, "params": [{"name": "MidGain", "value": -12}]}))
    p1 = tool("get_plugin_params", {"track": A, "slot": 1})["params"]
    settings = lambda ps: [p["normalized"] for p in ps if not p.get("read_only")]
    report(any(p.get("read_only") for p in p0), "get_plugin_params marks meters read-only", ", ".join(p["name"] for p in p0 if p.get("read_only"))[:80])
    report(settings(p0) == settings(p1), "recovery: set_plugin_params restore")
    try:
        tool("set_plugin_params", {"track": A, "slot": 1, "params": [{"name": "OutVu Max", "normalized": 0.1}]})
        report(False, "writing a meter is refused")
    except ToolError as e:
        report("read-only" in str(e), "writing a meter is refused", str(e)[:100])
    # issue #28: a valid value before the meter in one batch is not written either
    mid = lambda: next(p["normalized"] for p in tool("get_plugin_params", {"track": A, "slot": 1})["params"] if p["name"] == "MidGain")
    m0 = mid()
    e = refused("set_plugin_params", {"track": A, "slot": 1, "params": [{"name": "MidGain", "value": -6}, {"name": "OutVu Max", "normalized": 0.1}]})
    report("read-only" in e and mid() == m0, "a batch with a meter after a valid value changes nothing", f"MidGain {m0} -> {mid()}; {e[:80]}")
    e = refused("set_plugin_params", {"track": A, "slot": 1, "params": [{"name": "MidGain", "value": -6}, {"name": "NoSuchParam", "value": 1}]})
    report("no parameter" in e and mid() == m0, "a batch with an unknown parameter after a valid value changes nothing", e[:80])
    e = refused("set_plugin_params", {"track": A, "slot": 1, "params": [{"name": "MidGain", "value": -6}, {"name": "MidGain", "value": "banana"}]})
    report("cannot take the value" in e and mid() == m0, "a value text the parameter cannot read is refused, the batch changes nothing", e[:100])
    e = refused("set_plugin_params", {"track": A, "slot": 1, "params": [{"name": "MidGain", "value": -6}, {"name": "MidGain", "normalized": 1.5}]})
    report("from 0 to 1" in e and mid() == m0, "a normalized value outside 0..1 is refused, not clamped", e[:100])
    e = refused("set_insert", {"track": A, "slot": 1, "plugin": "Compressor"})
    report("discard" in e and "DJ-Eq" in json.dumps(tool("get_inserts", {"track": A})),
           "recovery: replacing a plug-in is refused without discard and changes nothing", e[:120])
    r = tool("set_insert", {"track": A, "slot": 1, "plugin": "DJ-Eq"})
    report(r["recovery"]["kind"] == "unchanged", "recovery: the same plug-in again is unchanged", json.dumps(r["recovery"]))
    r = tool("set_insert", {"track": A, "slot": 1, "plugin": "Compressor", "discard": True})
    report(r["recovery"]["kind"] == "lost" and "DJ-Eq" in r["recovery"]["lost"][0], "recovery: discard reports what is lost",
           json.dumps(r["recovery"]))
    tool("set_insert", {"track": A, "slot": 1, "plugin": None, "discard": True})
    expect_lufs("recovery: inserts cleaned up", -20)

    r = tool("set_channel_strip", {"track": A, "module": "compressor", "load": "Standard Compressor"})
    report(r["recovery"]["restore"][0]["arguments"].get("load", 1) is None, "recovery: a module into an empty slot can be unloaded")
    e = refused("set_channel_strip", {"track": A, "module": "compressor", "load": "Tube Compressor"})
    report("discard" in e, "recovery: replacing a strip module is refused without discard", e[:120])
    restore(r)

    r = tool("set_instrument", {"track": R, "plugin": SYNTH})
    report(r["recovery"]["kind"] == "restore", "recovery: an instrument on an empty track can be removed", json.dumps(r["recovery"]))
    e = refused("set_instrument", {"track": R, "plugin": SECOND_SYNTH})
    report("discard" in e, "recovery: replacing an instrument is refused without discard", e[:120])
    restore(r)
    report(tool("get_inserts", {"track": R}).get("instrument") is None, "recovery: instrument removed by the restore call")

    l0 = tool("locators")
    report("recovery" not in l0, "recovery: reading the locators reports none")
    restore(tool("locators", {"left": 2, "right": 3}))
    report(tool("locators")["left"] == l0["left"], "recovery: locators restore")
    u = tool("undo")
    report(u["recovery"]["restore"][0]["arguments"] == {"steps": 1, "redo": True}, "recovery: undo is restored by redo", json.dumps(u["recovery"]))
    restore(u)
    try:
        tool("write_notes", {"track": A, "start": 1, "notes": [{"pitch": 60}]})
        report(False, "recovery: invalid note target was accepted")
    except ToolError as exc:
        rec = getattr(exc, "recovery", None) or {}
        report(rec.get("kind") in ("unknown", "unchanged") and not rec.get("undo_steps"),
               "recovery: refused edit did not claim undo steps", str(exc)[:120])
    tool("update_track", {"track": R, "delete": True})
    created.remove(R)


def selection_range_checks(cmd):
    # The native range survives locator changes. A cleared range keeps stale coordinates in Cubase.
    before = tool("locators")
    try:
        expected = tool("locators", {"left": 2, "right": 3})
        cmd("Range Tool", "Tool")
        cmd("Select in Loop")
        moved = tool("locators", {"left": 6, "right": 8})
        current = tool("get_selection")
        span = current.get("selection_range") or {}
        report(span.get("start") == expected["left"] and span.get("end") == expected["right"]
               and abs(span.get("start_s", -1) - expected["left_s"]) < 0.001
               and abs(span.get("end_s", -1) - expected["right_s"]) < 0.001
               and not current["empty"] and "selection_range" not in current["unsupported"],
               "selection: project editor range survives a locator change", str(current)[:500])
        repeated = tool("get_selection")
        after = tool("locators")
        report(repeated == current and all(current["locators"][k] == after[k] == moved[k] for k in ("left", "right")),
               "selection: repeated reads preserve range, tracks and independent locators")
        cmd("Select None")
        cleared = tool("get_selection")
        report("selection_range" in cleared and cleared["selection_range"] is None
               and "selection_range" not in cleared["unsupported"],
               "selection: cleared range does not return cached endpoints", str(cleared)[:500])
    finally:
        try:
            cmd("Object Selection Tool: Normal Sizing", "Tool")
        finally:
            tool("locators", {k: before[k] for k in ("left", "right")})


def scenario_selection(selection_checks):
    def cmd(name, category="Edit", where="project"):
        # Commands act in the focused window; after a project is opened that is the Pool, so commands on parts go
        # to the project window (in: project), the ones meant for the key editor to the focused editor.
        # Cubase runs menu commands through its UI; right after an edit one can be dropped, so give it a moment.
        r = tool("run_command", {"category": category, "name": name, "in": where})
        time.sleep(0.3)
        return r

    S1, S2 = PREFIX + "Sel", PREFIX + "Sel"  # two tracks with the same name: addressed by id
    a = tool("add_track", {"type": "midi", "name": S1})["id"]
    b = tool("add_track", {"type": "midi", "name": S2})["id"]
    created.extend([a, b])
    tool("write_notes", {"track": a, "start": 1, "notes": [{"pitch": 60}, {"pitch": 64, "start": 1}, {"pitch": 67, "start": 2}]})
    tool("write_notes", {"track": b, "start": 3, "notes": [{"pitch": 48, "length": 2}]})
    # Edit commands act on the window that has the focus: an instrument editor opened by an earlier step would
    # take them, so plug-in windows are closed first
    tool("run_command", {"category": "Mixer", "name": "Windows: Close All Plug-Ins"})
    editor = []  # holds True while the key editor is open
    try:
        selection_checks(a, b, S1, cmd, editor)
    finally:
        if editor:  # first, while the key editor has the focus
            cmd("Select None", where="focused")
            cmd("Open/Close Editor", where="focused")  # closes the key editor again; its cursor would otherwise be the one Cubase uses
        cmd("Select None")
        for t in (a, b):
            tool("update_track", {"track": t, "delete": True})
            created.remove(t)


def scenario_summary():
    tool("run_command", {"category": "Edit", "name": "Select None"})
    s0 = tool("project_summary")
    report(s0["key"]["known"] is False and "why" in s0["key"], "summary: no key track is 'unknown', not guessed", json.dumps(s0["key"]))
    ids = []
    for i in range(12):
        t = tool("add_track", {"type": "midi", "name": f"{PREFIX}Sum{i}"})["id"]
        ids.append(t)
        created.append(t)
        tool("write_notes", {"track": t, "start": 1 + 4 * (i % 3), "notes": [{"pitch": 60, "start": b} for b in range(8)]})
    tool("write_markers", {"add": [{"name": PREFIX + "Verse", "pos": 1, "end": 5}, {"name": PREFIX + "Chorus", "pos": 5, "end": 9}]})
    types = {t["type"] for t in tool("project_overview")["tracks"]}
    report("marker" in types and not any(x.startswith("M") and x[1:2].isupper() for x in types),
           "project_overview: the marker track's type is 'marker' (no Cubase class names)", str(types))
    l0 = tool("locators")
    tool("locators", {"left": 6, "right": 8})
    s = tool("project_summary", {"max_tracks": 5})
    selection = tool("get_selection", {"max_notes": 0})
    report(s["selection"]["notes"] == selection["note_count"] and s["selection"]["empty"] == (not selection["parts"] and not selection["note_count"])
           and s["selection"]["parts"]["items"] == [p["id"] for p in selection["parts"][:20]],
           "summary selection agrees with an independent selection read")
    names = [m["name"] for m in s["sections"]["list"]["items"]] if s["sections"]["known"] else []
    act = s["active_section"] or {}
    # "here" is the first selected part if there is a selection (new parts come selected), else the left locator
    want = PREFIX + "Chorus" if act.get("by") == "left locator" else (PREFIX + "Verse" if int(act.get("at", "0").split(".")[0]) < 5 else PREFIX + "Chorus")
    report(PREFIX + "Chorus" in names and act.get("name") == want,
           "summary: sections from cycle markers, the active section is where the user is", json.dumps(act))
    bad, why = tool_error("analyze_audio", {"section": PREFIX + "Chorus", "from": 6, "to": 7})
    report(bad and "not both" in why, "a section with from/to is refused, not silently overridden", why)
    report(len(s["tracks"]["list"]["items"]) == 5 and s["tracks"]["list"]["count"] >= 12 and "more" in s["tracks"]["list"],
           "summary: the track list is bounded and says where the rest is", json.dumps(s["tracks"]["list"])[:120])
    # a late event, as the end of the selection test's selection, is no part of the summary
    again = tool("project_summary", {"max_tracks": 5})
    same = [{k: v for k, v in x.items() if k != "since_your_last_call"} for x in (s, again)]
    report(s["sections"]["list"]["items"][0]["pos"].endswith(".1.1.0") and same[0] == same[1],
           "summary: deterministic, positions on bar lines", s["sections"]["list"]["items"][0]["pos"])
    ov = len(json.dumps(tool("project_overview")))
    sm = len(json.dumps(tool("project_summary")))
    report(sm < ov, "summary: smaller than project_overview", f"{sm} vs {ov} bytes")
    tool("locators", {"left": l0["left"], "right": l0["right"]})
    # moving and resizing a cycle marker in one update: both take effect
    ch = next(m for m in tool("get_markers")["markers"] if m["name"] == PREFIX + "Chorus")
    tool("write_markers", {"update": [{"id": ch["id"], "pos": 3, "end": 9}]})
    ch2 = next(m for m in tool("get_markers")["markers"] if m["id"] == ch["id"])
    report(ch2["pos"].startswith("3.1.1") and str(ch2.get("end", "")).startswith("9.1.1"),
           "write_markers update: pos and end together move and resize the cycle marker", json.dumps(ch2))
    tool("write_markers", {"update": [{"id": ch["id"], "pos": 5, "end": 9}]})
    mk = [m["id"] for m in tool("get_markers")["markers"] if m["name"].startswith(PREFIX)]
    tool("write_markers", {"delete": mk})
    for t in ids:
        tool("update_track", {"track": t, "delete": True})
        created.remove(t)


def scenario_music():
    K, D, B = PREFIX + "Keys", PREFIX + "Drums", PREFIX + "Groove"
    for name, typ in ((K, "instrument"), (D, "midi"), (B, "midi")):
        created.append(tool("add_track", {"type": typ, "name": name})["id"])
    prog = [(48, 52, 55), (53, 57, 60), (55, 59, 62), (48, 52, 55), (45, 48, 52), (50, 53, 57), (52, 56, 59), (45, 48, 52)]
    tool("write_notes", {"track": K, "start": 1, "notes": [{"pitch": p, "start": 4 * i, "length": 4} for i, c in enumerate(prog) for p in c]})
    drums = []
    for s16 in range(32):  # two bars of 16ths: every second one 0.04 beats late, kick and snare on the beats
        drums.append({"pitch": 42, "start": s16 * 0.25 + (0.04 if s16 % 2 else 0), "length": 0.1, "velocity": 70 + (40 if s16 % 4 == 0 else 0)})
        if s16 % 4 == 0:
            drums.append({"pitch": 36 if s16 % 8 == 0 else 38, "start": s16 * 0.25, "length": 0.1, "velocity": 110})
    tool("write_notes", {"track": D, "start": 1, "notes": drums})
    tool("write_notes", {"track": B, "start": 1, "notes": [{"pitch": 40, "start": i * 0.5 + 0.25 * (i % 2), "length": 0.2} for i in range(16)]})

    h = tool("analyze_harmony", {"tracks": [K], "to": 9})
    names = [c["chord"] for c in h["chords"]]
    report(names == ["C", "F", "G", "C", "Am", "Dm", "E", "Am"], "harmony: C F G C Am Dm E Am bar by bar", json.dumps(names))
    al = tool("analyze_harmony", {"tracks": [K, D], "to": 9})  # the drums must not count
    report([x["name"] for x in al.get("excluded", [])] == [D] and [c["chord"] for c in al["chords"]] == names,
           "harmony: the drum track is left out as unpitched", json.dumps(al.get("excluded")))
    report(h["key"]["known"] and h["key"].get("modulates") and h["key"]["segments"][0]["key"] == "C major"
           and h["key"]["segments"][-1]["key"] == "A minor", "harmony: C major, then A minor (modulation)", json.dumps(h["key"])[:200])
    report(h["authored"]["chords"] == [], "harmony: estimates kept apart from the (empty) chord track")
    e = tool("analyze_harmony", {"tracks": [D]})
    report(e["status"] == "insufficient_evidence" and e["authored"] == {"chords": [], "keys": []},
           "harmony: drums alone have an empty inferred range", e.get("why", ""))

    t = tool("analyze_timing", {"track": D, "pitches": [42], "to": 3})
    sl = {x["slot"]: x for x in t["groove"]["slots"]}
    report(sl[2]["offset_ticks"] == round(0.04 * 480) and sl[1]["offset_ticks"] == 0 and t["groove"]["confidence"] > 0.8,
           "timing: hi-hat offsets per grid step, known 0.04-beat drag on the off 16ths", json.dumps([sl[1], sl[2]]))
    report(t["velocity"]["max"] == 110 and t["velocity"]["min"] == 70, "timing: velocity range", json.dumps(t["velocity"]))
    report(t.get("drift", {}).get("drifting") is False, "timing: a steady groove is no drift", json.dumps(t.get("drift")))
    # a phrase that rushes: each eighth earlier than the last; the trend shows it, a hit that reached the next line is named
    RU = PREFIX + "Rush"
    tool("add_track", {"type": "midi", "name": RU})
    created.append(RU)
    tool("write_notes", {"track": RU, "start": 61, "notes": [{"pitch": 60, "start": i * 0.5 - 0.012 * i * i, "length": 0.25} for i in range(8)]})
    tr = tool("analyze_timing", {"track": RU, "grid": "1/8"})
    report(tr.get("drift", {}).get("drifting") and tr["drift"]["across_range_ms"] < -20 and tr.get("far_from_grid"),
           "timing: a rushing phrase is reported as drift, the hit near the next grid line as far from the grid",
           json.dumps({k: tr.get(k) for k in ("drift", "far_from_grid", "timing")})[:400])
    before = {n["id"]: (n["pitch"], n["length"]) for p in tool("get_notes", {"track": B})["parts"] for n in p["notes"]}
    dry = tool("transfer_groove", {"track": B, "source": D, "source_pitches": [42], "dry_run": True})
    report(dry["changed"] == 8 and tool("get_notes", {"track": B})["note_count"] == 16 and
           {n["id"] for p in tool("get_notes", {"track": B})["parts"] for n in p["notes"]} == set(before),
           "groove: dry_run shows 8 moves and changes nothing", f"{dry['changed']}")
    zero = tool("transfer_groove", {"track": B, "source": D, "source_pitches": [42], "strength": 0})
    report(zero["changed"] == 0, "groove: strength 0 changes nothing")
    r = tool("transfer_groove", {"track": B, "source": D, "source_pitches": [42]})
    notes = [n for p in tool("get_notes", {"track": B})["parts"] for n in p["notes"]]
    offs = sorted(round(n["start"] % 0.5, 3) for n in notes)
    report(r["changed"] == 8 and offs.count(0.29) == 8 and all((n["pitch"], n["length"]) == (40, 0.2) for n in notes),
           "groove: the off 16ths of the bass follow the hi-hat, pitch and length stay", json.dumps(offs))
    report(r["recovery"]["kind"] == "undo" and r["recovery"]["undo_steps"] == 1, "groove: one counted undo step", json.dumps(r["recovery"]))
    tool("undo", {"steps": 1})
    offs = sorted(round(n["start"] % 0.5, 3) for p in tool("get_notes", {"track": B})["parts"] for n in p["notes"])
    report(offs.count(0.25) == 8, "groove: undo puts the bass back", json.dumps(offs))
    # issue #26: an explicit selection is exactly that selection, in the analysis, the dry run and the edit
    bnotes = sorted((n for p in tool("get_notes", {"track": B})["parts"] for n in p["notes"]), key=lambda n: n["start"])
    late = [n["id"] for n in bnotes if round(n["start"] % 0.5, 3) == 0.25]
    err, text = tool_error("analyze_timing", {"track": B, "notes": []})
    report(err and "selects no notes" in text, "timing: notes [] is refused, not the whole track", text[:120])
    err, text = tool_error("transfer_groove", {"track": B, "source": D, "source_pitches": [42], "notes": [], "dry_run": True})
    report(err and "selects no notes" in text, "groove: notes [] is refused, not the whole track", text[:120])
    t4 = tool("analyze_timing", {"track": B, "notes": late[:4]})
    report(t4.get("hits") == 4, "timing: four selected notes are four hits", json.dumps(t4)[:200])
    d4 = tool("transfer_groove", {"track": B, "source": D, "source_pitches": [42], "notes": late[:4], "dry_run": True})
    report(d4["changed"] == 4, "groove: dry run of four selected notes moves four", f"{d4['changed']}")
    before4 = {n["id"]: (n["start"], n["velocity"]) for n in bnotes}
    a4 = tool("transfer_groove", {"track": B, "source": D, "source_pitches": [42], "notes": late[:4]})
    after4 = {n["id"]: (n["start"], n["velocity"]) for p in tool("get_notes", {"track": B})["parts"] for n in p["notes"]}
    moved = {i for i in before4 if before4[i] != after4.get(i)}
    report(a4["changed"] == 4 and moved == set(late[:4]), "groove: exactly the four selected notes moved, all others identical",
           json.dumps(sorted(moved)))
    tool("undo", {"steps": 1})
    err, text = tool_error("transfer_groove", {"track": B, "source": D, "source_pitches": [42], "notes": late[:2] + ["note_stale"], "dry_run": True})
    report(err and "1 of the 3" in text, "groove: a stale id among valid ones refuses the call", text[:150])
    # issue #48: muted parts do not count by default; parts: all reads them; part mute is not mixer mute
    M = PREFIX + "Muted"
    m = tool("add_track", {"type": "midi", "name": M})["id"]
    created.append(m)
    m2 = tool("add_track", {"type": "midi", "name": M + "Alt"})["id"]
    created.append(m2)
    tool("write_notes", {"track": m, "start": 20, "notes": [{"pitch": p, "length": 4} for p in (60, 64, 67)]})
    tool("write_notes", {"track": m2, "start": 20, "notes": [{"pitch": p, "length": 4} for p in (61, 63, 66, 70)]})
    mp = tool("get_notes", {"track": m2})["parts"]
    h0 = tool("analyze_harmony", {"tracks": [m], "from": 20, "to": 21})
    if mp:
        tool("update_events", {"changes": [{"id": mp[0]["id"], "muted": True}]})
    hd = tool("analyze_harmony", {"tracks": [m, m2], "from": 20, "to": 21})
    ha = tool("analyze_harmony", {"tracks": [m, m2], "from": 20, "to": 21, "parts": "all"})
    report(mp and [c["chord"] for c in hd["chords"]] == [c["chord"] for c in h0["chords"]] == ["C"] and
           hd["scope"].get("muted_parts_left_out") == 1 and [c["chord"] for c in ha["chords"]] != ["C"] and ha["scope"]["parts"] == "all",
           "harmony: a muted chromatic alternative is left out by default (as if alone), read with parts: all",
           json.dumps({"alone": [c["chord"] for c in h0["chords"]], "default": [c["chord"] for c in hd["chords"]], "all": [c["chord"] for c in ha["chords"]], "scope": hd.get("scope")}))
    tool("update_track", {"track": m2, "delete": True})
    created.remove(m2)
    tool("write_notes", {"track": m, "start": 30, "notes": [{"pitch": 42, "start": i * 0.5, "length": 0.1} for i in range(8)]})
    tool("write_notes", {"track": m, "start": 34, "notes": [{"pitch": 42, "start": i * 0.5 + 0.1, "length": 0.1} for i in range(8)]})
    late = [p for p in tool("get_notes", {"track": m})["parts"] if p["notes"] and p["notes"][0]["pitch"] == 42 and round(p["notes"][0]["start"] % 0.5, 2) == 0.1]
    if late:
        tool("update_events", {"changes": [{"id": late[0]["id"], "muted": True}]})
    td = tool("analyze_timing", {"track": m, "pitches": [42]})
    ta = tool("analyze_timing", {"track": m, "pitches": [42], "parts": "all"})
    report(late and td["hits"] == 8 and abs(td["timing"]["mean_offset_ms"]) < 2 and ta["hits"] == 16 and ta["timing"]["mean_offset_ms"] > 5,
           "timing: a muted late take is left out by default, counted with parts: all",
           json.dumps({"default": [td["hits"], td["timing"]["mean_offset_ms"], td.get("scope")], "all": [ta["hits"], ta["timing"]["mean_offset_ms"]]}))
    allmuted = [p["id"] for p in tool("get_notes", {"track": m})["parts"]]
    tool("update_events", {"changes": [{"id": i, "muted": True} for i in allmuted]})
    hm = tool("analyze_harmony", {"tracks": [m], "from": 20, "to": 21})
    report(hm["status"] == "insufficient_evidence" and "muted" in hm.get("why", ""), "harmony: every part muted is insufficient evidence, saying why", hm.get("why", ""))
    tool("update_track", {"track": m, "delete": True})
    created.remove(m)
    for name in (K, D, B):
        tid = next(x["id"] for x in tool("project_overview")["tracks"] if x["name"] == name)
        tool("update_track", {"track": tid, "delete": True})
        created.remove(tid)


def scenario_change_sets(A):
    # issue #10: a change set by one client, then a manual-style edit on another track and a fader change by
    # someone else; reverting the set keeps both and takes back only what the set made
    acc = tool("cubase_status").get("access", {})
    report(acc.get("mode") in ("full", "assist") and acc.get("client"), "cubase_status names the client and its access mode", json.dumps({k: acc.get(k) for k in ("client", "mode", "set_in")}))
    X, Y = PREFIX + "CsNew", PREFIX + "CsOther"
    other = "cubase-mcp live test (someone else)"
    y = tool("add_track", {"type": "midi", "name": Y})["id"]
    created.append(y)
    vol0 = tool("get_mixer", {"track": A})["channels"][0]["volume_db"]
    cs = tool("begin_changes", {"name": "LiveTest bass idea"})["change_set"]
    x = tool("add_track", {"type": "midi", "name": X})["id"]
    created.append(x)
    tool("write_notes", {"track": X, "start": 1, "notes": [{"pitch": "E1", "start": i, "length": 0.5} for i in range(4)]})
    tool("set_mixer", {"track": A, "volume_db": vol0 - 6})
    done = tool("end_changes")
    report(done["changes"] == 3 and done["undo_steps"] >= 3 and done["client"].startswith("Python"), "change set: three changes under one name",
           json.dumps({k: done[k] for k in ("changes", "undo_steps", "client", "recovery_kinds")}))
    listed = tool("list_changes", {"limit": 5})["change_sets"]
    report(listed[0]["change_set"] == cs and listed[0]["name"] == "LiveTest bass idea", "list_changes: newest set first", listed[0]["name"])
    # someone else: notes on another track (undo steps on top of the set's) and the same fader again
    tool("write_notes", {"track": Y, "start": 1, "notes": [{"pitch": 60, "length": 1}]}, client=other)
    tool("set_mixer", {"track": A, "volume_db": vol0 - 3}, client=other)
    theirs = tool("list_changes", {"limit": 3})["change_sets"]
    report(theirs[0]["client"] == other and theirs[0]["change_set"] != cs, "a call outside a named set is its own set, with its client",
           theirs[0]["client"])
    plan = tool("revert_changes", {"change_set": cs})
    st = {p["change"].split(" ")[0] + "/" + p.get("action", ""): p["status"] for p in plan["plan"]}
    report(not plan["applied"] and tool("get_mixer", {"track": A})["channels"][0]["volume_db"] == vol0 - 3,
           "revert plan changes nothing", json.dumps(st))
    report(any(p["status"] == "conflict" for p in plan["plan"]), "revert: the fader moved since is a conflict, not overwritten", json.dumps(st))
    report(not any(p.get("action", "").startswith("undo") and p["status"] == "will do" for p in plan["plan"]),
           "revert: no undo while other undo steps lie on top", json.dumps(st))
    r = tool("revert_changes", {"change_set": cs, "confirm": True})
    names = [t["name"] for t in tool("project_overview")["tracks"]]
    theirs_notes = [n["pitch"] for p in tool("get_notes", {"track": Y})["parts"] for n in p["notes"]]
    report(X not in names and Y in names, "revert: the set's track is gone, the other track stays", json.dumps(r["plan"])[:300])
    report(theirs_notes == [60], "revert: the other client's notes survive", json.dumps(theirs_notes))
    report(tool("get_mixer", {"track": A})["channels"][0]["volume_db"] == vol0 - 3, "revert: the later fader value stays")
    if X not in names:
        created.remove(x)
    again = tool("revert_changes", {"change_set": cs})
    report(reverted(again) and tool("get_mixer", {"track": A})["channels"][0]["volume_db"] == vol0 - 3, "a reverted change set has nothing left to do",
           json.dumps(again["plan"])[:200])
    tool("set_mixer", {"track": A, "volume_db": vol0})
    # a clean set: nothing after it, so it is taken back with Cubase's own undo
    cs2 = tool("begin_changes", {"name": "LiveTest clean"})["change_set"]
    tool("write_notes", {"track": Y, "start": 3, "notes": [{"pitch": 62, "length": 1}]})
    tool("end_changes")
    r2 = tool("revert_changes", {"change_set": cs2, "confirm": True})
    pitches = [n["pitch"] for p in tool("get_notes", {"track": Y})["parts"] for n in p["notes"]]
    report(r2["complete"] and any(p.get("action", "").startswith("undo") for p in r2["plan"]) and pitches == [60],
           "revert of a clean set uses undo", json.dumps(r2["plan"]))
    # a fader nobody touched since is restored
    cs3 = tool("begin_changes", {"name": "LiveTest fader"})["change_set"]
    tool("set_mixer", {"track": A, "volume_db": vol0 - 4})
    tool("end_changes")
    r3 = tool("revert_changes", {"change_set": cs3, "confirm": True})
    report(r3["complete"] and abs(tool("get_mixer", {"track": A})["channels"][0]["volume_db"] - vol0) < 0.01,
           "revert restores a mixer value nobody changed since", json.dumps(r3["plan"]))
    # the project changed outside cubase-mcp's record (here: an undo of half the set): no undo by count
    cs4 = tool("begin_changes", {"name": "LiveTest outside"})["change_set"]
    tool("write_notes", {"track": Y, "start": 3, "notes": [{"pitch": 64, "length": 1}]})
    tool("end_changes")
    tool("undo", {"steps": 1})
    tool("undo", {"steps": 1, "redo": True})
    tool("write_notes", {"track": Y, "start": 5, "notes": [{"pitch": 65, "length": 1}]}, client=other)
    tool("undo", {"steps": 2})  # takes the other client's note back: the content is no longer what cs4 left
    p4 = tool("revert_changes", {"change_set": cs4})
    report(not any(p.get("action", "").startswith("undo") and p["status"] == "will do" for p in p4["plan"]),
           "revert: no undo after the project changed outside the record", json.dumps(p4["plan"])[:300])
    tool("revert_changes", {"change_set": cs4, "confirm": True})
    pitches = sorted(n["pitch"] for p in tool("get_notes", {"track": Y})["parts"] for n in p["notes"])
    report(64 not in pitches and 60 in pitches, "revert deletes just the set's notes", json.dumps(pitches))
    # two changes to the same channel in one set: both are taken back (the older used to count as a conflict)
    mix0 = tool("get_mixer", {"track": A})["channels"][0]
    cs5 = tool("begin_changes", {"name": "LiveTest twice"})["change_set"]
    tool("set_mixer", {"track": A, "volume_db": vol0 - 6})
    tool("set_mixer", {"track": A, "pan": 20})
    tool("end_changes")
    r5 = tool("revert_changes", {"change_set": cs5, "confirm": True})
    mix1 = tool("get_mixer", {"track": A})["channels"][0]
    report(r5["complete"] and abs(mix1["volume_db"] - mix0["volume_db"]) < 0.11 and abs(mix1["pan"] - mix0["pan"]) < 0.6,
           "revert of two changes to one channel restores both", json.dumps(r5["plan"])[:300])
    # issue #24: a revert preview of an open set changes nothing: the set stays open and the next call joins it
    cs7 = tool("begin_changes", {"name": "LiveTest preview"})["change_set"]
    tool("write_notes", {"track": Y, "start": 3, "notes": [{"pitch": 67, "length": 1}]})
    p7 = tool("revert_changes", {"change_set": cs7})
    tool("write_notes", {"track": Y, "start": 4, "notes": [{"pitch": 69, "length": 1}]})
    e7 = tool("end_changes")
    report(not p7["applied"] and p7.get("set_open") and e7["change_set"] == cs7 and e7["changes"] == 2,
           "revert preview of an open set: the set stays open, the next call joins it", json.dumps({k: e7.get(k) for k in ("change_set", "changes")}))
    c7 = tool("revert_changes", {"change_set": cs7, "confirm": True})
    pitches = sorted(n["pitch"] for p in tool("get_notes", {"track": Y})["parts"] for n in p["notes"])
    report(not c7["applied"] and c7.get("plan_changed") and len(c7["plan"]) == 2 and 67 in pitches and 69 in pitches,
           "a confirm after the set grew past its preview applies nothing and shows the new plan", json.dumps({k: c7.get(k) for k in ("applied", "plan_changed")}))
    stale = tool("revert_changes", {"change_set": cs7, "confirm": True, "plan_id": p7["plan_id"]})
    report(not stale["applied"] and stale.get("plan_changed"), "a confirm naming the old preview's plan_id is refused too")
    r7 = tool("revert_changes", {"change_set": cs7, "confirm": True, "plan_id": c7["plan_id"]})
    pitches = sorted(n["pitch"] for p in tool("get_notes", {"track": Y})["parts"] for n in p["notes"])
    report(r7["complete"] and 67 not in pitches and 69 not in pitches, "then the confirmed revert of the new plan takes back both", json.dumps(pitches))
    st7 = next((c for c in tool("list_changes", {"limit": 50}).get("change_sets", []) if c.get("change_set") == cs7), {})
    report(st7.get("status") == "reverted", "list_changes: the set is reverted once, after the confirm", json.dumps(st7)[:200])
    # issue #22: another client's undo step between two of the set's (A1, B, A2): no undo, which would take B back
    cs8 = tool("begin_changes", {"name": "LiveTest interleaved"})["change_set"]
    tool("write_notes", {"track": Y, "start": 3, "notes": [{"pitch": 71, "length": 1}]})
    tool("write_notes", {"track": Y, "start": 5, "notes": [{"pitch": 72, "length": 1}]}, client=other)
    tool("write_notes", {"track": Y, "start": 4, "notes": [{"pitch": 74, "length": 1}]})
    tool("end_changes")
    p8 = tool("revert_changes", {"change_set": cs8})
    report(not any(p.get("action", "").startswith("undo") and p["status"] == "will do" for p in p8["plan"]),
           "revert: no undo across another client's step between the set's changes", json.dumps(p8["plan"])[:300])
    r8 = tool("revert_changes", {"change_set": cs8, "confirm": True})
    pitches = sorted(n["pitch"] for p in tool("get_notes", {"track": Y})["parts"] for n in p["notes"])
    report(72 in pitches and 71 not in pitches and 74 not in pitches, "revert: the other client's note between them survives, the set's are gone",
           json.dumps(pitches))
    for q in tool("get_notes", {"track": Y})["parts"]:  # back to the one note the later checks expect
        ids = [n["id"] for n in q["notes"] if n["pitch"] == 72]
        if ids:
            tool("edit_notes", {"delete": ids})
    # issue #22: another client's undo (it records no undo steps of its own) between A1 and A2 took A1 back, so
    # Cubase's newest steps are A2 and what came before A1: undoing the set's two steps would take back the
    # other client's earlier note. No undo; A2 is deleted, the earlier note stays
    tool("write_notes", {"track": Y, "start": 6, "notes": [{"pitch": 76, "length": 1}]}, client=other)
    cs9 = tool("begin_changes", {"name": "LiveTest undo between"})["change_set"]
    tool("write_notes", {"track": Y, "start": 3, "notes": [{"pitch": 71, "length": 1}]})
    tool("undo", client=other)
    tool("write_notes", {"track": Y, "start": 4, "notes": [{"pitch": 74, "length": 1}]})
    tool("end_changes")
    p9 = tool("revert_changes", {"change_set": cs9})
    report(not any(p.get("action", "").startswith("undo") and p["status"] == "will do" for p in p9["plan"]),
           "revert: no undo across another client's undo between the set's changes", json.dumps(p9["plan"])[:300])
    tool("revert_changes", {"change_set": cs9, "confirm": True})
    pitches = sorted(n["pitch"] for p in tool("get_notes", {"track": Y})["parts"] for n in p["notes"])
    report(76 in pitches and 74 not in pitches and 71 not in pitches,
           "revert: the other client's earlier note survives, the set's note is gone", json.dumps(pitches))
    for q in tool("get_notes", {"track": Y})["parts"]:
        ids = [n["id"] for n in q["notes"] if n["pitch"] == 76]
        if ids:
            tool("edit_notes", {"delete": ids})
    # issue #23: a selective revert deletes only what is still exactly as the set wrote it, and a track it added
    # only when nothing is left on it; each case alone, all together, and the positive case
    def sel_case(label, velocity=False, extra_note=False, cc=False):
        name = PREFIX + "Sel" + label
        cs = tool("begin_changes", {"name": "LiveTest selective " + label})["change_set"]
        tr = tool("add_track", {"type": "midi", "name": name})["id"]
        created.append(tr)
        w = tool("write_notes", {"track": tr, "start": 1, "notes": [{"pitch": 60, "length": 1, "velocity": 90}]})
        tool("end_changes")
        nid = w["note_ids"][0]
        if velocity:
            tool("edit_notes", {"changes": [{"id": nid, "velocity": 75}]}, client=other)
        if extra_note:
            tool("write_notes", {"track": tr, "start": 1, "mode": "add", "notes": [{"pitch": 64, "start": 1, "length": 1}]}, client=other)
        if cc:
            tool("write_controllers", {"track": tr, "start": 1, "events": [{"type": "cc", "controller": 1, "start": 0.5, "value": 90}]}, client=other)
        if not (velocity or extra_note or cc):  # another client's undo step on top, so the revert is selective
            tool("write_notes", {"track": Y, "start": 6, "notes": [{"pitch": 73, "length": 1}]}, client=other)
        r = tool("revert_changes", {"change_set": cs, "confirm": True})
        left = [t for t in tool("project_overview")["tracks"] if t["id"] == tr]
        notes = [n for p in tool("get_notes", {"track": tr})["parts"] for n in p["notes"]] if left else []
        return r, left, notes, tr
    for label, kw in (("Vel", {"velocity": True}), ("Note", {"extra_note": True}), ("CC", {"cc": True}),
                      ("All", {"velocity": True, "extra_note": True, "cc": True})):
        r, left, notes, tr = sel_case(label, **kw)
        conflicts = [p for p in r["plan"] if p["status"] == "conflict"]
        ok = not r["complete"] and left and conflicts
        if kw.get("velocity"):
            ok = ok and any(n["pitch"] == 60 and n["velocity"] == 75 for n in notes)
        if kw.get("extra_note"):
            ok = ok and any(n["pitch"] == 64 for n in notes)
        if kw.get("cc"):
            evs = tool("get_controllers", {"track": tr}).get("events", [])
            ok = ok and any(e.get("controller") == 1 and e.get("value") == 90 for e in evs)  # the other client's CC1, exactly
        report(ok, f"selective revert ({label}): later edits survive with their track, reported as a conflict, not complete",
               json.dumps({"complete": r["complete"], "conflicts": [c.get("why", "")[:120] for c in conflicts], "notes": [(n["pitch"], n["velocity"]) for n in notes]})[:400])
        if left:
            tool("update_track", {"track": tr, "delete": True})
        created.remove(tr)
    r, left, notes, tr = sel_case("Clean")
    report(r["complete"] and not left, "selective revert of unchanged material removes the note, its part and the track",
           json.dumps({"complete": r["complete"], "plan": r["plan"]})[:300])
    if left:
        tool("update_track", {"track": tr, "delete": True})
    created.remove(tr)
    for q in tool("get_notes", {"track": Y})["parts"]:
        ids = [n["id"] for n in q["notes"] if n["pitch"] == 73]
        if ids:
            tool("edit_notes", {"delete": ids})
    # issue #23: a track the set added, empty of parts but with automation another client wrote on it since:
    # the track stays, with the reason
    csa = tool("begin_changes", {"name": "LiveTest track with later automation"})["change_set"]
    ta = tool("add_track", {"type": "audio", "name": PREFIX + "SelAuto"})["id"]
    created.append(ta)
    tool("end_changes")
    tool("write_automation", {"track": ta, "param": "pan", "points": [{"pos": 2, "value": -40}, {"pos": 3, "value": 40}]}, client=other)
    ra = tool("revert_changes", {"change_set": csa, "confirm": True})
    still = any(t["id"] == ta for t in tool("project_overview")["tracks"])
    report(still and not ra["complete"], "selective revert keeps an added track that has automation on it now",
           json.dumps({"complete": ra["complete"], "plan": ra["plan"], "kept": ra.get("kept")})[:400])
    if still:
        tool("update_track", {"track": ta, "delete": True})
    created.remove(ta)
    # a sound loaded on a track the same set added: the track's undo takes the sound with it, so the load is not
    # restored first (that would change the project and the undo would be refused)
    pr = instrument_presets(1)
    if pr:
        csi = tool("begin_changes", {"name": "LiveTest added instrument with sound"})["change_set"]
        ti = tool("add_track", {"type": "instrument", "name": PREFIX + "SelSound"})["id"]
        created.append(ti)
        tool("load_preset", {"track": ti, "preset": pr[0]["preset"]})
        tool("end_changes")
        ri = tool("revert_changes", {"change_set": csi, "confirm": True})
        gone = not any(t["id"] == ti for t in tool("project_overview")["tracks"])
        report(ri.get("complete") and gone, "revert_changes removes an added instrument track with the sound loaded on it",
               json.dumps(ri.get("plan"))[:300])
        if not gone:
            tool("update_track", {"track": ti, "delete": True})
        created.remove(ti)
    else:
        skip("revert", "no factory piano preset: the added-instrument case is skipped")
    # an automation lane a call creates has no undo step of its own: the revert removes it once it is empty,
    # as its own undo step (undo brings the lane back); remove_lane takes a lane with its points
    Z = PREFIX + "Lane"
    z = tool("add_track", {"type": "audio", "name": Z})["id"]
    created.append(z)
    cs6 = tool("begin_changes", {"name": "LiveTest lane"})["change_set"]
    # (pan: a new audio track already has its empty volume lane, which Cubase made and the revert keeps)
    w6 = tool("write_automation", {"track": z, "param": "pan", "points": [{"pos": 2, "value": -50}, {"pos": 3, "value": 50}]})
    tool("end_changes")
    r6 = tool("revert_changes", {"change_set": cs6, "confirm": True})
    gone = "lane" not in tool("get_automation", {"track": z, "param": "pan"})
    report(w6.get("lane_created") and r6["complete"] and gone, "revert removes the automation lane the call created",
           json.dumps(r6["plan"])[:300])
    if gone:
        tool("undo")
    back = tool("get_automation", {"track": z, "param": "pan"})
    report("lane" in back and not back["points"], "undo after the revert brings the empty lane back", json.dumps(back)[:200])
    tool("write_automation", {"track": z, "param": "pan", "points": [{"pos": 2, "value": -50}]})
    rl = tool("write_automation", {"track": z, "param": "pan", "remove_lane": True})
    after = tool("get_automation", {"track": z, "param": "pan"})
    tool("undo")
    undone = tool("get_automation", {"track": z, "param": "pan"})
    report(rl.get("lane_removed") and rl.get("points_removed", 0) >= 1 and "lane" not in after and len(undone.get("points", [])) == rl.get("points_removed"),
           "write_automation remove_lane: lane and points gone, undo brings both back", json.dumps(rl))
    tool("update_track", {"track": z, "delete": True})
    created.remove(z)
    # write_notes replace over two parts: both are cleared, the first does not grow over the second
    for q in tool("get_notes", {"track": Y})["parts"]:
        tool("edit_arrangement", {"op": "delete", "ids": [q["id"]]})
    tool("write_notes", {"track": Y, "start": 1, "length": 8, "notes": [{"pitch": 50, "length": 1}]})
    tool("write_notes", {"track": Y, "start": 5, "length": 8, "notes": [{"pitch": 51, "length": 1}]})
    before = [(q["start"], q["end"]) for q in tool("get_notes", {"track": Y})["parts"]]
    w = tool("write_notes", {"track": Y, "start": 1, "length": 24, "mode": "replace",
                             "notes": [{"pitch": 70, "start": 0, "length": 1}, {"pitch": 71, "start": 16, "length": 1}]})
    after = tool("get_notes", {"track": Y})["parts"]
    spans = [(q["start"], q["end"]) for q in after]
    report(w.get("removed") == 2 and len(before) == 2 and [x[0] for x in spans] == [x[0] for x in before] and
           spans[0][1] == spans[1][0] and
           [[n["pitch"] for n in q["notes"]] for q in after] == [[70], [71]],
           "write_notes replace over two parts: both cleared, each note in its own part, no part grown over the next",
           json.dumps({"before": before, "after": [(q["start"], q["end"], [n["pitch"] for n in q["notes"]]) for q in after], "removed": w.get("removed")}))
    err, text = tool_error("write_notes", {"track": Y, "start": 20, "notes": [{"pitch": 60, "start": -8, "length": 1}]})
    report(err and "would not play" in text, "write_notes: a note that would start in no part is refused", text[:150])
    tid = next(t["id"] for t in tool("project_overview")["tracks"] if t["name"] == Y)
    tool("update_track", {"track": tid, "delete": True})
    created.remove(y)


def scenario_structured_scope():
    name = PREFIX + " from=9.1.1.0 to=bad 🎹"
    tid = tool("add_track", {"type": "midi", "name": name})["id"]
    created.append(tid)
    change = tool("begin_changes", {"name": "structured scope"})["change_set"]
    opened = True
    try:
        # Enough arguments to trigger history abbreviation; the scope remains lossless.
        notes = [{"pitch": 60, "start": i * 0.25, "length": 0.1} for i in range(128)]
        tool("write_notes", {"track": name, "start": 9, "length": 32, "notes": notes})
        tool("end_changes")
        opened = False
        records = tool("list_changes", {"change_set": change})["records"]
        row = next(r for r in records if r.get("tool") == "write_notes")
        report(row.get("scope") == {"tracks": [name], "start": 9} and bool(row.get("title")),
               "change scope preserves Unicode and key-like names independently of abbreviated history", json.dumps(row.get("scope"), ensure_ascii=False))
    finally:
        if opened:
            tool("end_changes")
        tool("update_track", {"track": tid, "delete": True})
        created.remove(tid)


def scenario_events():
    # what one client did reaches another one in its next result; a render is announced; waiting times out
    watcher = "cubase-mcp live test (watching)"
    tool("cubase_status", client=watcher)  # starts at now
    E = PREFIX + "Events"
    e = tool("add_track", {"type": "midi", "name": E})["id"]
    created.append(e)
    tool("write_notes", {"track": E, "start": 1, "notes": [{"pitch": "C3", "length": 1}]})
    tool("set_tempo", {"bpm": 121})
    tool("set_tempo", {"bpm": 120})
    tool("export_mix", {"from": 1, "to": 2})
    time.sleep(2)  # Cubase's notifications for the last edits arrive after the calls
    since = tool("cubase_status", client=watcher).get("since_your_last_call", {}).get("events", [])
    kinds = [(x["type"], x["by"] == "user") for x in since]
    report(any(t == "project.edited" and not u for t, u in kinds) and not any(u for t, u in kinds if t == "project.edited"),
           "another client's edits reach the next result, none of them as the user's", json.dumps([x["summary"] for x in since])[:400])
    report(any(t == "render.finished" for t, _ in kinds), "a render by another client is announced", json.dumps(kinds))
    # issue #35: a compare_reference that renders the project is announced, one that reads an existing file is not
    mixfile = tool("export_mix", {"from": 1, "to": 2}, client=watcher)["file"]
    tool("cubase_status")
    tool("compare_reference", {"from": 1, "to": 2, "reference": mixfile})
    tool("compare_reference", {"file": mixfile, "reference": mixfile})
    time.sleep(1)
    seen = [x for x in tool("cubase_status", client=watcher).get("since_your_last_call", {}).get("events", []) if x["type"] == "render.finished"]
    report([x.get("tool") for x in seen] == ["compare_reference"] and seen[0].get("file") != mixfile,
           "compare_reference: a render is announced, reading an existing file is not", json.dumps(seen)[:300])
    mine = tool("cubase_status").get("since_your_last_call", {}).get("events", [])
    report(not any(x["type"] == "project.edited" and x["by"] != "user" and "Events" in x["summary"] for x in mine),
           "a client is not told about its own edits", json.dumps([x["summary"] for x in mine])[:200])
    t1 = time.time()
    w = tool("wait_for_event", {"timeout_s": 2, "types": ["project.closed"]})
    report(w.get("timed_out") is True and 1.5 < time.time() - t1 < 6, "wait_for_event times out when nothing happens", f"{time.time() - t1:.1f} s")
    tool("update_track", {"track": e, "delete": True})
    created.remove(e)


def scenario_plugins(A):
    fx = tool("list_plugins", {"track": A})
    report(any(x.split("/")[-1] == "DJ-Eq" for x in fx["effects"]), "list_plugins effects", f"{fx.get('count')} entries")


def scenario_sends(G, A):
    before = {t["id"] for t in tool("project_overview")["tracks"]}
    g = tool("add_track", {"type": "group", "name": G})
    created.append(G)
    if g.get("undo_steps") == 2:  # the suite created the group folder: delete it last (by id, names repeat)
        created.insert(0, next((t["id"] for t in tool("project_overview")["tracks"]
                                if t["id"] not in before and t.get("type") == "folder"), None))
    tool("set_mixer", {"track": A, "volume_db": "-inf"})
    expect_lufs("fader -inf: silent", None)
    tool("set_send", {"track": A, "slot": 1, "destination": G, "on": True, "pre_fader": True, "volume_db": 0})
    report(G in json.dumps(tool("get_sends", {"track": A})), "get_sends shows the group")
    expect_lufs("set_send pre-fader to a new group", -20)
    tool("set_send", {"track": A, "slot": 1, "volume_db": -10})
    expect_lufs("set_send level -10 dB", -30)
    tool("set_send", {"track": A, "slot": 1, "on": False})
    expect_lufs("set_send off: silent", None)
    tool("set_mixer", {"track": A, "volume_db": 0})
    expect_lufs("fader back to 0 dB", -20)


def scenario_fx_channel(A):
    X = PREFIX + "FX"
    before = {t["id"] for t in tool("project_overview")["tracks"]}
    r = tool("add_track", {"type": "fx", "name": X})
    created.append(X)
    new = [t for t in tool("project_overview")["tracks"] if t["id"] not in before]
    if any(t["type"] == "folder" for t in new):  # Cubase created its FX folder: delete it last
        created.insert(0, next(t["id"] for t in new if t["type"] == "folder"))
    report(r.get("type") == "fx" and r.get("name") == X and any(t["name"] == X and t["type"] == "fx" for t in new),
           "add_track fx: an FX channel in Cubase's FX folder", json.dumps(r))
    # undo_steps counts Cubase's own creation step too: undoing them takes the channel (and a new folder) away
    probe_before = {t["id"] for t in tool("project_overview")["tracks"]}
    rp = tool("add_track", {"type": "fx", "name": PREFIX + "FXprobe"})
    tool("undo", {"steps": rp.get("undo_steps", 0)})
    report(rp.get("undo_steps") == 2 and rp["recovery"]["kind"] == "undo" and
           {t["id"] for t in tool("project_overview")["tracks"]} == probe_before,
           "add_track fx: undo_steps take the new channel back completely", json.dumps(rp)[:200])
    tool("set_send", {"track": A, "slot": 2, "destination": X, "on": True, "volume_db": 0})
    expect_lufs("send to the new FX channel: dry + wet (+6 dB)", -14)
    tool("set_mixer", {"track": X, "mute": True})
    expect_lufs("FX channel muted", -20)
    tool("set_mixer", {"track": X, "mute": False})
    tool("set_send", {"track": A, "slot": 2, "destination": None})
    expect_lufs("send cleared", -20)


def scenario_automation(A):
    had = "lane" in tool("get_automation", {"track": A, "param": "pan"})
    refused = False
    try:  # a point without a value: refused before Cubase creates the pan lane
        tool("write_automation", {"track": A, "param": "pan", "points": [{"pos": 1}]})
    except ToolError:
        refused = True
    lane = tool("get_automation", {"track": A, "param": "pan"})
    report(refused and ("lane" in lane) == had, "write_automation with bad input: refused, no empty lane left behind",
           f"lane before {had}, after {'lane' in lane}")
    tool("write_automation", {"track": A, "param": "volume", "mode": "replace", "from": 1, "to": 4,
                              "points": [{"pos": 1, "value": 0}, {"pos": 1.999, "value": 0},
                                         {"pos": 2, "value": -12}, {"pos": 2.999, "value": -12},
                                         {"pos": 3, "value": 0}]})
    pts = tool("get_automation", {"track": A, "param": "volume"})
    report(len(pts.get("points", [])) >= 4, "get_automation reads the points", f"{len(pts.get('points', []))}")
    expect_lufs("write_automation -12 dB in bar 2", -32, 2, 3)
    expect_lufs("bar 1 untouched", -20, 1, 2)
    tool("undo")
    # the fader keeps the value automation last played (Cubase): put it at 0 dB; an empty lane no longer moves it
    tool("set_mixer", {"track": A, "volume_db": 0})
    report(tool("get_automation", {"track": A, "param": "volume"})["points"] == [], "undo: the points are gone", "")
    expect_lufs("undo: automation gone", -20, 2, 3)
    tool("undo", {"redo": True})
    expect_lufs("redo: automation back", -32, 2, 3)


def scenario_automation_targets(fx_with, A, curve_at):
    D = PREFIX + "Dly"
    fx_with(D, "StereoDelay")
    tool("set_send", {"track": A, "slot": 3, "destination": D, "on": True, "volume_db": "-inf"})
    tool("set_insert", {"track": A, "slot": 1, "plugin": "MorphFilter"})
    # A manual level edit can itself create an empty lane. The test
    # below exercises creation from a send with no previous lane.
    level = {"track": A, "target": {"kind": "send", "slot": 3, "destination": D}}
    initial = tool("get_automation", level)
    if "lane" in initial and not initial["points"]:
        tool("write_automation", dict(level, remove_lane=True))
        report("lane" not in tool("get_automation", level), "removed initial empty send lane")
    tg = tool("list_automation_targets", {"track": A, "filter": "freq"})  # MorphFilter's cutoff is "Frequency"
    send = next((s for s in tg["sends"] if s["target"]["slot"] == 3), None)
    cut = next((p for pl in tg["plugins"] for p in pl["params"] if any(w in p["name"].lower() for w in ("cut", "freq"))), None)
    report(send and D in json.dumps(send) and send["writable"] is True and cut and "param_id" in cut and
           any(l["target"]["kind"] == "volume" and l["writable"] for l in tg["lanes"]),
           "list_automation_targets: lanes, the delay send and the filter cutoff with its param_id", json.dumps(tg)[:400])
    had_pan = "lane" in tool("get_automation", {"track": A, "param": "pan"})
    rs = tool("get_automation", {"track": A, "target": {"kind": "send", "slot": 3, "destination": D}})
    rp = tool("get_automation", {"track": A, "target": {"kind": "plugin", "slot": 1, "param_id": cut["param_id"]}})
    ok2, m2 = tool_error("get_automation", {"track": A, "target": {"kind": "send", "slot": 3, "destination": "Nowhere"}})
    pv = tool("write_automation", {"track": A, "target": {"kind": "plugin", "slot": 1, "param_id": cut["param_id"]},
                                   "points": [{"pos": 2, "normalized": 0.5}], "dry_run": True})
    ok3, m3 = tool_error("write_automation", {"track": A, "target": {"kind": "send", "slot": 3, "destination": "Nowhere"},
                                              "points": [{"pos": 2, "value": -6}]})
    read_ok = all(r["param"] in ("send", "plugin") and r["writable"] is True and r["points"] == [] and "lane" not in r and
                  r["target"]["slot"] in (1, 3) for r in (rs, rp))
    report(read_ok and ok2 and "stale" in m2 and ok3 and "stale" in m3 and pv.get("dry_run") and "lane_created" in pv and
           "lane" not in tool("get_automation", {"track": A, "target": {"kind": "plugin", "slot": 1, "param_id": cut["param_id"]}}) and
           ("lane" in tool("get_automation", {"track": A, "param": "pan"})) == had_pan and
           "automated" not in json.dumps(tool("get_plugin_params", {"track": A, "slot": 1, "filter": "freq"})["params"]),
           "send and plug-in targets: read without a lane, stale refused, a dry run creates nothing",
           f"{json.dumps(rs)[:120]} | {m2[:80]} | {m3[:80]}")
    # an existing ramp across both edges of a replaced range: the curve outside stays exactly
    tool("write_automation", {"track": A, "param": "volume", "mode": "replace", "from": 4, "to": 9,
                              "ramps": [{"pos": 4, "length": 16, "from_value": -12, "to_value": 0, "resolution": 4}]})
    before = tool("get_automation", {"track": A, "param": "volume"})["points"]
    prev = tool("write_automation", {"track": A, "param": "volume", "mode": "replace", "dry_run": True,
                                     "points": [{"pos": 5, "value": -6}, {"pos": 6, "value": -6}]})
    same = tool("get_automation", {"track": A, "param": "volume"})["points"]
    report(prev.get("dry_run") and prev.get("guards") == 2 and same == before, "write_automation dry_run: guards previewed, nothing written",
           json.dumps(prev)[:300])
    lufs_after_before, _ = lufs(6.5, 7.5)
    w = tool("write_automation", {"track": A, "param": "volume", "mode": "replace",
                                  "points": [{"pos": 5, "value": -6}, {"pos": 6, "value": -6}]})
    after = tool("get_automation", {"track": A, "param": "volume"})["points"]
    outside = all(abs(curve_at(after, b) - curve_at(before, b)) < 0.003 for b in (4.25, 4.9, 6.1, 7.0, 8.5))
    report(w.get("verified") and w.get("guards") == 2 and outside, "write_automation replace keeps the moving curve outside the range",
           json.dumps(w)[:300])
    got, _ = lufs(6.5, 7.5)
    report(got is not None and lufs_after_before is not None and abs(got - lufs_after_before) < 0.3, "the render after the range is unchanged",
           f"{lufs_after_before} -> {got} LUFS")
    # revert when undo is unsafe (another change set's undo step on top): the lane is written back
    cs = tool("begin_changes", {"name": "LiveTest lane back"})["change_set"]
    tool("write_automation", {"track": A, "param": "volume", "mode": "replace", "points": [{"pos": 5.5, "value": -20}]})
    tool("end_changes")
    mk = tool("write_markers", {"add": [{"name": PREFIX + "Top", "pos": 2}]})
    plan = tool("revert_changes", {"change_set": cs})
    item = next((i for i in plan["plan"] if "automation lane back" in i.get("action", "")), {})
    r = tool("revert_changes", {"change_set": cs, "confirm": True})
    back = tool("get_automation", {"track": A, "param": "volume"})["points"]
    report(item.get("status") == "will do" and r.get("complete") and
           [(p["pos"], p["normalized"]) for p in back] == [(p["pos"], p["normalized"]) for p in after],
           "revert with undo unsafe: the lane is written back exactly", json.dumps(r["plan"])[:300])
    tool("write_markers", {"delete": [m["id"] for m in tool("get_markers")["markers"] if m["name"] == PREFIX + "Top"]})
    del mk


def scenario_send_plugin_lanes(A):  # write_automation creates and writes send and plug-in lanes (issue #57)
    D = PREFIX + "Dly"
    tg = tool("list_automation_targets", {"track": A, "filter": "freq"})
    cut = next(p for pl in tg["plugins"] if pl["slot"] == 1 for p in pl["params"] if "freq" in p["name"].lower())
    st = {"kind": "send", "slot": 3, "destination": D}
    pt = {"kind": "plugin", "slot": 1, "param_id": cut["param_id"]}
    # a target bound to the plug-in by name: another plug-in in the slot is refused, nothing written (#57)
    swapped, m_sw = tool_error("write_automation", {"track": A, "target": dict(pt, plugin="StereoDelay"),
                                                    "points": [{"pos": 2, "normalized": 0.5}]})
    report(swapped and "stale target" in m_sw and "lane" not in tool("get_automation", {"track": A, "target": pt}),
           "write_automation: a plug-in target naming another plug-in than the slot holds is refused", m_sw[:150])
    base2, base3 = shared_lufs((2, 2.75), (3, 3.75))
    cs = tool("begin_changes", {"name": "LiveTest send and plug-in lanes"})["change_set"]
    # the send's points after the measured bars 2-3, so only the filter is heard there
    ws = tool("write_automation", {"track": A, "target": st, "points": [{"pos": 4, "value": -12}, {"pos": 5, "value": -12},
                                                                        {"pos": 5.5, "value": "-inf"}]})
    # the cutoff at both ends (bar 2 lowest, bar 3 highest): whichever way the filter works, one end removes the sine
    wp = tool("write_automation", {"track": A, "target": pt, "points": [{"pos": 2, "normalized": 0.0}, {"pos": 2.99, "normalized": 0.0},
                                                                        {"pos": 3, "normalized": 1.0}, {"pos": 3.99, "normalized": 1.0}]})
    tool("end_changes")
    rs = tool("get_automation", {"track": A, "target": st})
    rp = tool("get_automation", {"track": A, "target": pt})
    report(ws.get("verified") and ws.get("lane_created") and wp.get("verified") and wp.get("lane_created") and
           [p["value"] for p in rs["points"]][-3:] == [-12.0, -12.0, "-inf"] and
           [round(p["normalized"], 3) for p in rp["points"]][-4:] == [0.0, 0.0, 1.0, 1.0],
           "write_automation creates and writes a send lane (dB) and a plug-in lane, read back",
           f"{json.dumps(rs['points'])[:200]} | {json.dumps(rp['points'])[:200]}")
    report(rs.get("read") and any(p.get("automated") for p in tool("get_plugin_params", {"track": A, "slot": 1, "filter": cut["name"]})["params"]),
           "automation read on, the parameter shows as automated", "")
    bad_s, m_s = tool_error("tune_to_target", {"track": A, "control": {"kind": "send", "slot": 3}, "change": -2, "from": 1, "to": 3})
    bad_p, m_p = tool_error("tune_to_target", {"track": A, "control": {"kind": "plugin", "slot": 1, "param_id": cut["param_id"]},
                                               "change": -2, "from": 1, "to": 3})
    report(bad_s and "follows its automation" in m_s and bad_p and "follows its automation" in m_p,
           "tune_to_target refuses an automated send and an automated plug-in parameter (#60)", f"{m_s[:100]} | {m_p[:100]}")
    got2, got3 = shared_lufs((2, 2.75), (3, 3.75))
    moved = [abs((g if g is not None else -99) - b) for g, b in ((got2, base2), (got3, base3)) if b is not None]
    report(moved and max(moved) > 6, "the plug-in lane is audible in the render (cutoff at its ends)",
           f"bar 2 {base2} -> {got2}, bar 3 {base3} -> {got3} LUFS")
    r = tool("revert_changes", {"change_set": cs, "confirm": True})
    gone = all("lane" not in tool("get_automation", {"track": A, "target": t}) for t in (st, pt))
    back, _ = lufs(3, 3.75)
    report(r.get("complete") and gone and back is not None and base3 is not None and abs(back - base3) < 0.3,
           "revert: points and both created lanes gone, the render as before",
           f"complete {r.get('complete')} gone {gone} {base3} -> {back} LUFS " + json.dumps(r.get("plan"))[-300:])


def scenario_automation_write_switch(A):  # W through set_mixer: Cubase records send and plug-in lanes itself (issue #57)
    D = PREFIX + "Dly"
    tg = tool("list_automation_targets", {"track": A, "filter": "freq"})
    cut = next(p for pl in tg["plugins"] if pl["slot"] == 1 for p in pl["params"] if "freq" in p["name"].lower())
    w = tool("set_mixer", {"track": A, "automation_write": True})
    undo_w = w["recovery"]["restore"][0]
    report(w.get("automation_write") is True and undo_w["arguments"].get("automation_write") is False,
           "set_mixer automation_write: W on, the recovery switches it back off", json.dumps(w)[:200])
    try:
        tool("transport", {"action": "locate", "at": 1})
        tool("transport", {"action": "play"})
        time.sleep(1.0)
        tool("set_send", {"track": A, "slot": 3, "volume_db": -12})
        tool("set_plugin_params", {"track": A, "slot": 1, "params": [{"index": cut["index"], "normalized": 0.3}]})
        time.sleep(1.0)
        tool("set_plugin_params", {"track": A, "slot": 1, "params": [{"index": cut["index"], "normalized": 0.6}]})
        time.sleep(0.5)
    finally:
        tool("transport", {"action": "stop"})
        restored = tool(undo_w["tool"], undo_w["arguments"])
        report(restored.get("automation_write") is False, "disarm response confirms W off", str(restored)[:200])
    off = tool("get_mixer", {"track": A})["channels"][0]
    report(off.get("automation_write") is False, "the recovery switched W off again", json.dumps(off)[:200])
    rs = tool("get_automation", {"track": A, "target": {"kind": "send", "slot": 3, "destination": D}})
    rp = tool("get_automation", {"track": A, "target": {"kind": "plugin", "slot": 1, "param_id": cut["param_id"]}})
    report(rs.get("lane") and len(rs["points"]) >= 2 and any(p["value"] == -12.0 for p in rs["points"]) and rs["writable"] is True,
           "send lane recorded by Cubase while W was on, read back in dB", json.dumps(rs)[:300])
    report(rp.get("lane") and len(rp["points"]) >= 2 and {0.3, 0.6} <= {round(p["normalized"], 2) for p in rp["points"]},
           "plug-in lane recorded while W was on, read back (normalized and the plug-in's text)", json.dumps(rp)[:300])
    tg2 = tool("list_automation_targets", {"track": A, "filter": "freq"})
    s3 = next(x for x in tg2["sends"] if x["target"]["slot"] == 3)
    c2 = next(p for pl in tg2["plugins"] if pl["slot"] == 1 for p in pl["params"] if p["param_id"] == cut["param_id"])
    pp = tool("get_plugin_params", {"track": A, "slot": 1, "filter": cut["name"]})
    report(s3["lane"] and s3["points"] == len(rs["points"]) and c2["lane"] and c2["points"] == len(rp["points"]) and
           any(p.get("automated") for p in pp["params"]) and pp.get("automation_read") is True,
           "list_automation_targets and get_plugin_params show the new lanes", json.dumps([s3, c2])[:300])
    tool("set_mixer", {"track": A, "automation_read": False})
    report(tool("get_mixer", {"track": A})["channels"][0].get("automation_read") is False,
           "set_mixer automation_read: R off", "")
    tool("set_mixer", {"track": A, "automation_read": True})


def scenario_gestures(A, fx_with, curve_at):
    D = PREFIX + "Dly"
    th = tool("automation_gesture", {"track": A, "gesture": "throw", "from": 6, "to": 6.25, "level": -6})
    report(th["target"]["kind"] == "send" and th["can_apply"] is True and "alternative" in th and th["points"],
           "gesture throw: finds the delay send, previews it, names the return channel", json.dumps(th)[:300])
    lane_s = tool("get_automation", {"track": A, "target": {"kind": "send", "slot": 3, "destination": D}})
    cs_t = tool("begin_changes", {"name": "LiveTest throw"})["change_set"]
    ta = tool("automation_gesture", {"track": A, "gesture": "throw", "from": 6, "to": 6.25, "level": -6, "apply": True})
    tool("end_changes")
    after_t = tool("get_automation", {"track": A, "target": {"kind": "send", "slot": 3, "destination": D}})
    report(ta.get("after_end", {}).get("verified") and ta["written"].get("verified") and any(p["value"] == -6.0 for p in after_t["points"]),
           "gesture throw applied on the send lane, the value after the end verified", json.dumps(ta.get("after_end"))[:200])
    rt = tool("revert_changes", {"change_set": cs_t, "confirm": True})
    now_t = tool("get_automation", {"track": A, "target": {"kind": "send", "slot": 3, "destination": D}})
    report(rt.get("complete") and now_t["points"] == lane_s["points"] and ("lane" in now_t) == ("lane" in lane_s),
           "throw reverted: the send lane as before", json.dumps(rt.get("plan"))[:200])
    ri = tool("automation_gesture", {"track": A, "gesture": "rise", "from": 6, "to": 8, "level": 1.0})
    report(ri["target"]["kind"] == "plugin" and any(w in ri["target"]["name"].lower() for w in ("cut", "freq")),
           "gesture rise: finds the filter cutoff", json.dumps(ri["target"]))
    refused, msg = tool_error("automation_gesture", {"track": D, "gesture": "throw", "from": 6, "to": 7, "level": -6})
    report(refused and "missing effect" in msg, "gesture on a track without a delay send: missing effect", msg[:120])
    # two delay sends: the gesture asks which one instead of guessing; a named target is taken (#58)
    D2 = PREFIX + "Echo"  # no delay word in the name: found by the StereoDelay on it
    fx_with(D2, "StereoDelay")
    tool("set_send", {"track": A, "slot": 4, "destination": D2, "on": True, "volume_db": "-inf"})
    amb, m_amb = tool_error("automation_gesture", {"track": A, "gesture": "throw", "from": 6, "to": 6.25, "level": -6})
    pick = tool("automation_gesture", {"track": A, "gesture": "throw", "from": 6, "to": 6.25, "level": -6,
                                       "target": {"kind": "send", "slot": 4, "destination": D2}})
    report(amb and "several targets" in m_amb and D in m_amb and D2 in m_amb and pick["target"].get("slot") == 4 and pick["points"],
           "gesture throw with two delay sends: both named, nothing guessed; the named one is previewed", f"{m_amb[:200]} | {json.dumps(pick['target'])}")
    tool("set_send", {"track": A, "slot": 4, "destination": None})
    # swell: a reverb send, found by the plug-in on the FX channel; the preview rises and falls back
    RV = PREFIX + "Wash"
    fx_with(RV, "RoomWorks")
    tool("set_send", {"track": A, "slot": 4, "destination": RV, "on": True, "volume_db": "-inf"})
    sw = tool("automation_gesture", {"track": A, "gesture": "swell", "from": 6, "to": 7, "level": -6})
    vals = [p.get("value") for p in sw.get("points", [])]
    report(sw["target"]["kind"] == "send" and sw["target"].get("slot") == 4 and sw.get("can_apply") is True and -6.0 in vals and
           vals and vals[-1] != -6.0,
           "gesture swell: finds the reverb send by its plug-in, rises to the level and drops back", json.dumps(sw)[:300])
    tool("set_send", {"track": A, "slot": 4, "destination": None})
    lane0 = tool("get_automation", {"track": A, "param": "volume"})["points"]
    base, _ = lufs(5.25, 5.75)
    cs = tool("begin_changes", {"name": "LiveTest dip"})["change_set"]
    d1 = tool("automation_gesture", {"track": A, "gesture": "dip", "from": 5, "to": 5.5, "amount": -6, "apply": True})
    d2 = tool("automation_gesture", {"track": A, "gesture": "dip", "from": 5.5, "to": 6, "amount": -6, "apply": True})
    tool("end_changes")
    dipped, _ = lufs(5.15, 5.35)
    lane1 = tool("get_automation", {"track": A, "param": "volume"})["points"]
    report(d1["after_end"].get("verified") and d2["after_end"].get("verified") and
           all(abs(curve_at(lane1, b) - curve_at(lane0, b)) < 0.003 for b in (4.5, 6.2, 7.5)),
           "two consecutive dips: written, values after the end verified, the curve after them as before", json.dumps(d2)[:300])
    report(dipped is not None and base is not None and dipped < base - 3, "dip audible in the render", f"{base} -> {dipped} LUFS")
    r = tool("revert_changes", {"change_set": cs, "confirm": True})
    lane2 = tool("get_automation", {"track": A, "param": "volume"})["points"]
    report(r.get("complete") and lane2 == lane0, "dips reverted: the lane as before", json.dumps(r["plan"])[:200])


def scenario_reset_automation(A):
    # The delay and filter belong to automation_targets. A partial run
    # can skip gestures and still measure the dry signal in audio events.
    tool("set_send", {"track": A, "slot": 3, "destination": None})
    tool("set_insert", {"track": A, "slot": 1, "plugin": None, "discard": True})
    tool("write_automation", {"track": A, "param": "volume", "mode": "replace", "from": 1, "to": 10, "points": [{"pos": 1, "value": 0}]})
    expect_lufs("after automation: back to -20 LUFS", -20)


def scenario_tune(A, wav):
    refused, msg = tool_error("tune_to_target", {"track": A, "change": -2, "from": 1, "to": 3})
    report(refused and "automation" in msg, "tune_to_target: a fader driven by automation is refused", msg[:120])
    T = PREFIX + "Tune"
    tool("import_audio", {"track_name": T, "files": [{"path": wav, "pos": 1}]})
    created.append(T)
    tool("set_mixer", {"track": A, "mute": True})
    sets0 = tool("list_changes", {"limit": 1})["total"]
    v0 = tool("get_mixer", {"track": T})["channels"][0]["volume_db"]
    dr = tool("tune_to_target", {"track": T, "change": -2, "from": 1, "to": 3, "max_renders": 4, "dry_run": True})
    report(dr.get("dry_run") and dr["renders"]["at_most"] == 4 and dr["renders"]["seconds_each"] > 0 and
           tool("get_mixer", {"track": T})["channels"][0]["volume_db"] == v0 and tool("list_changes", {"limit": 1})["total"] == sets0,
           "tune_to_target dry_run: the plan and its render cost, nothing rendered or changed", json.dumps(dr)[:300])
    cs = tool("begin_changes", {"name": "LiveTest tune"})["change_set"]
    r = tool("tune_to_target", {"track": T, "change": -2, "tolerance": 0.3, "from": 1, "to": 3, "max_renders": 4,
                                "repeat_baseline": True})
    tool("end_changes")
    fin = r["final"]
    report(r["stop"]["reason"] == "converged" and fin["verified"] and abs(fin["value"] + 2) < 0.4 and r["renders"]["used"] <= 4,
           "tune_to_target: linear gain, -2 LU in two or three renders", json.dumps({k: r[k] for k in ("stop", "final", "renders", "trace")})[:400])
    report(isinstance(r.get("render_spread"), dict) and r["render_spread"]["value"] < 0.1, "tune_to_target: the render spread of a sine is ~0",
           json.dumps(r.get("render_spread")))
    expect_lufs("the tuned level measures in the render", r["target"], tol=0.4)
    far = tool("tune_to_target", {"track": T, "change": 20, "from": 1, "to": 3, "max_renders": 4})
    now = tool("get_mixer", {"track": T})["channels"][0]["volume_db"]
    report(far["stop"]["reason"] == "unreachable" and far["final"]["changed"] is False and abs(now - fin["value"]) < 0.05,
           "tune_to_target: an out-of-range target stops at the limit and puts the fader back", json.dumps(far["stop"]))
    # issue #54 in #60: the repeat of the first run was stored as a baseline; the second run reuses it without a render
    first = r.get("render_spread", {})
    sp = far.get("render_spread", {})
    report(first.get("baseline") and sp.get("baseline") == first["baseline"] and "stored" in sp.get("source", "") and
           far["renders"]["planned"]["render_spread"] == 0 and not any(t.get("repeat") for t in far["trace"]),
           "tune_to_target reuses the baseline its first run stored (no extra render)", json.dumps(sp)[:300])
    mine = next((e for e in tool("measure_render_variation", {"list": True})["stored"] if e["baseline"] == first.get("baseline")), {})
    report(mine.get("applies") is True and mine.get("source") == "tune_to_target" and mine.get("tracks") == [T],
           "the stored baseline is listed and applies to the open project", json.dumps(mine)[:200])
    tool("set_insert", {"track": T, "slot": 1, "plugin": "DJ-Eq"})
    try:
        cs2 = tool("begin_changes", {"name": "LiveTest tune stored"})["change_set"]
        st = tool("tune_to_target", {"track": T, "change": -1, "from": 1, "to": 3, "max_renders": 3, "render_spread": "stored"})
        tool("end_changes")
        sp = st.get("render_spread", {})
        report(sp.get("value") is None and any("plug-ins" in i["why"] for i in sp.get("ignored", [])) and st["renders"]["used"] <= 3 and
               st["renders"]["planned"]["render_spread"] == 0,
               "after an insert change the stored baseline is ignored, with why, and nothing extra is rendered", json.dumps(sp)[:300])
        tool("revert_changes", {"change_set": cs2, "confirm": True})
    finally:
        tool("set_insert", {"track": T, "slot": 1, "plugin": None, "discard": True})
    rv = tool("revert_changes", {"change_set": cs, "confirm": True})
    now = tool("get_mixer", {"track": T})["channels"][0]["volume_db"]
    report(rv.get("complete") and abs(now) < 0.05, "tune_to_target rejected: revert puts the fader back to 0 dB", json.dumps(rv["plan"])[:200])
    tool("set_mixer", {"track": A, "mute": False})
    tool("update_track", {"track": T, "delete": True})
    created.remove(T)


def scenario_mix_setup(fx_with, wav, prepare_mix_tracks):
    V, V2, V3, R = PREFIX + "Vox", PREFIX + "Vox2", PREFIX + "Vox3", PREFIX + "Verb"
    fx_with(R, "RoomWorks")
    tool("import_audio", {"track_name": V, "files": [{"path": wav, "pos": 1}]})
    created.append(V)
    for t in (V2, V3):
        created.append(tool("add_track", {"type": "audio", "name": t})["id"])
    prepare_mix_tracks(V, V2, V3)
    tool("set_insert", {"track": V, "slot": 1, "plugin": "Compressor"})
    tool("set_insert", {"track": V, "slot": 2, "plugin": "DeEsser"})
    tool("set_plugin_params", {"track": V, "slot": 1, "params": [{"name": "Threshold", "value": "-24"}]})
    tool("set_send", {"track": V, "slot": 1, "destination": R, "on": True, "volume_db": -12})
    tool("set_mixer", {"track": V, "volume_db": -3, "pan": -20})
    cap = tool("capture_mix_setup", {"tracks": [V], "name": "LiveTest vocal chain", "overwrite": True, "inline": True})
    rec = cap["recipe"]
    text = json.dumps(rec)
    report(cap.get("saved") and rec["channels"][0]["inserts"][0]["plugin"].lower().startswith("compressor") and
           not any(k in text for k in ('"parts"', '"notes"', '"file"')),
           "capture_mix_setup: chain, sends and levels saved, no audio or MIDI", json.dumps(cap)[:300])
    ov50 = {t["name"]: t for t in tool("project_overview")["tracks"]}
    report(V2 in ov50 and "versions" not in ov50[V2],
           "project_overview: a track without Track Versions of its own lists none (#50)", json.dumps(ov50.get(V2))[:200])
    bad50, err50 = tool_error("update_track", {"track": V2, "version": 2})
    report(bad50 and "no Track Versions" in err50, "update_track: a version switch on a track without versions is refused with how to make them (#50)", err50[:160])
    ids = [i.get("class_id", "") for i in rec["channels"][0]["inserts"]]
    live_ids = [i.get("class_id", "") for i in tool("get_inserts", {"track": V})["inserts"]]
    report(len(ids) == 2 and all(re.fullmatch(r"[0-9A-F]{32}", x) for x in ids) and ids[0] != ids[1] and ids == live_ids,
           "plug-ins carry their VST3 class ID, in get_inserts and in the setup (#61)", json.dumps([ids, live_ids]))
    # Exercise a mixer-only restore and a two-step retry on a separate channel.
    probe = tool("add_track", {"type": "audio", "name": PREFIX + "Partial"})["id"]
    created.append(probe)
    prepare_mix_tracks(probe)
    def apply_probe():
        cs = tool("begin_changes", {"name": "retry individual mixer steps"})["change_set"]
        try:
            applied = tool("apply_mix_setup", {"recipe": rec, "mapping": [{"from": V, "to": probe}],
                                               "include": ["mixer", "sends"], "apply": True})
            report(applied["applied"] == 2 and applied["verified"] == 2,
                   "partial setup starts with two verified changes", applied)
        finally:
            tool("end_changes")
        return cs
    def mixer():
        return tool("get_mixer", {"track": probe})["channels"][0]
    tool("set_mixer", {"track": probe, "pan": -20})
    base = mixer()
    cs = apply_probe()
    tool("set_mixer", {"track": probe, "pan": 33})
    first = tool("revert_changes", {"change_set": cs, "confirm": True})
    report(first["complete"] and mixer()["pan"] == 33 and mixer()["volume_db"] == base["volume_db"],
           "setup rollback ignores untouched pan")
    cs = apply_probe()
    tool("set_mixer", {"track": probe, "volume_db": -10})
    partial = tool("revert_changes", {"change_set": cs, "confirm": True})
    tool("set_mixer", {"track": probe, "volume_db": -3})
    retry = tool("revert_changes", {"change_set": cs})
    report(not partial["complete"] and partial["done"] == 1 and len(retry["plan"]) == 1,
           "partial setup rollback retains exactly the pending step", {"partial": partial, "retry": retry})
    done = tool("revert_changes", {"change_set": cs, "plan_id": retry["plan_id"], "confirm": True})
    report(done["complete"] and done["done"] == 1 and mixer()["pan"] == 33
           and mixer()["volume_db"] == base["volume_db"], "retry restores remaining mixer fields")
    plan = tool("apply_mix_setup", {"recipe": "LiveTest vocal chain", "mapping": [{"from": V, "to": V2}]})
    steps = plan["channels"][0]["steps"]
    report(plan["channels"][0]["summary"]["apply"] >= 4 and tool("get_inserts", {"track": V2})["inserts"] == [],
           "apply_mix_setup plan: steps listed, nothing changed", json.dumps(plan["channels"][0]["summary"]))
    cs = tool("begin_changes", {"name": "LiveTest setup"})["change_set"]
    done = tool("apply_mix_setup", {"recipe": "LiveTest vocal chain", "mapping": [{"from": V, "to": V2}], "apply": True})
    tool("end_changes")
    again = tool("apply_mix_setup", {"recipe": "LiveTest vocal chain", "mapping": [{"from": V, "to": V2}]})
    sends2 = tool("get_sends", {"track": V2})["sends"]
    report(done["applied"] >= 4 and done["verified"] == done["applied"] and again["channels"][0]["summary"]["apply"] == 0 and
           any(R in json.dumps(s) and abs(s["volume_db"] + 12) < 0.1 for s in sends2),
           "apply_mix_setup: applied, verified by fresh reads, a second plan has nothing left to apply",
           json.dumps({"done": done.get("applied"), "verified": done.get("verified"), "again": again["channels"][0]["summary"]}))
    v2 = next((t for t in tool("project_overview")["tracks"] if t["name"] == V2), {})
    report(not v2.get("parts"), "apply_mix_setup copies no material (no parts on the destination)", json.dumps(v2)[:200])
    rv = tool("revert_changes", {"change_set": cs, "confirm": True})
    report(rv.get("complete") and tool("get_inserts", {"track": V2})["inserts"] == [] and not tool("get_sends", {"track": V2})["sends"],
           "apply_mix_setup reverted: inserts and send gone again", json.dumps(rv["plan"])[:300])
    # an occupied insert is never replaced silently; a missing plug-in is skipped
    tool("set_insert", {"track": V3, "slot": 1, "plugin": "Chorus"})
    p3 = tool("apply_mix_setup", {"recipe": "LiveTest vocal chain", "mapping": [{"from": V, "to": V3}], "apply": True})
    ins3 = tool("get_inserts", {"track": V3})["inserts"]
    report(any(s["status"] == "conflict" for s in p3["channels"][0]["steps"]) and ins3[0]["plugin"].lower().startswith("chorus"),
           "apply_mix_setup: an occupied insert stays (conflict)", json.dumps(ins3))
    # automation on the destination is flagged in the plan; an output the project does not offer is skipped
    tool("write_automation", {"track": V3, "param": "pan", "points": [{"pos": 2, "value": -30}, {"pos": 3, "value": 30}]})
    auto_out = json.loads(json.dumps(rec))
    auto_out["channels"][0]["mixer"]["output"] = "No Such Bus"
    pa = tool("apply_mix_setup", {"recipe": auto_out, "mapping": [{"from": V, "to": V3}]})
    ch3 = pa["channels"][0]
    report("pan" in ch3.get("automation", {}).get("lanes", []) and
           any(s["status"] == "skip" and "No Such Bus" in s.get("what", "") for s in ch3["steps"]),
           "apply_mix_setup plan: the destination's automation is flagged, an unknown output is skipped",
           json.dumps({"automation": ch3.get("automation"), "steps": [s for s in ch3["steps"] if s["area"] == "mixer"]})[:300])
    bad = json.loads(json.dumps(rec))
    bad["channels"][0]["inserts"][1]["plugin"] = "NoSuchPlugin"
    pb = tool("apply_mix_setup", {"recipe": bad, "mapping": [{"from": V, "to": V2}]})
    report(any(s["status"] == "skip" and "missing plug-in" in s.get("why", "") for s in pb["channels"][0]["steps"]),
           "apply_mix_setup: a missing plug-in is skipped with the reason")
    dup = tool("add_track", {"type": "audio", "name": V2})["id"]
    created.append(dup)
    refused, msg = tool_error("apply_mix_setup", {"recipe": "LiveTest vocal chain", "mapping": [{"from": V, "to": V2}]})
    report(refused and "ambiguous" in msg, "apply_mix_setup: a duplicate track name is refused", msg[:120])
    # the vocal track plays the sine in bars 1-9: gone, so later level checks hear only their own track
    for t in [x for x in tool("project_overview")["tracks"] if x["name"] in (V, V2, V3)]:
        tool("update_track", {"track": t["id"], "delete": True})
        for k in (t["id"], t["name"]):
            if k in created:
                created.remove(k)


def scenario_review_mix(A, wav):
    X, Y = PREFIX + "RevX", PREFIX + "RevY"
    for t in (X, Y):  # the same sine twice: they compete in one band for the whole range
        tool("import_audio", {"track_name": t, "files": [{"path": wav, "pos": 1}]})
        created.append(t)
    tool("set_mixer", {"track": A, "mute": True})
    tool("set_mixer", {"track": Y, "volume_db": -2})
    rv = tool("review_mix", {"tracks": [X, Y], "from": 1, "to": 5, "focus": X})
    comp = [f for f in rv["findings"] if f["kind"] == "band_competition"]
    report(comp and comp[0]["experiment"]["arguments"]["track"] == Y and comp[0]["listen"]["left"] and
           "possible masking" in comp[0]["uncertainty"] and not any(f["kind"] == "clipping" for f in rv["findings"]),
           "review_mix: competition found with a loop and an experiment on the non-focus track, no clipping on a -20 dB sine",
           json.dumps(rv["findings"])[:400])
    report(not tool("get_automation", {"track": Y, "param": "volume"}).get("points"), "review_mix changed nothing")
    loop = comp[0]["listen"]["call"]
    tool(loop["tool"], loop["arguments"])
    loc = tool("locators")
    report(loc["left"] == comp[0]["listen"]["left"], "review_mix: listen.call sets the locators around the finding", json.dumps(loc))
    args = dict(comp[0]["experiment"]["arguments"], **{"from": 2, "to": 3})
    ex = tool("try_mix_experiment", args)
    m = ex["measured"]
    report(m["loudness_change_lu"] is not None and m["loudness_change_lu"] < -0.3 and ex.get("verified") is not False,
           "try_mix_experiment: the dip is written and measured in the mix", json.dumps(m)[:300])
    lufs_in, lufs_out = shared_lufs((2.2, 2.8), (3.5, 4.5))
    report(lufs_in is not None and lufs_out is not None and lufs_in < lufs_out - 0.3, "try_mix_experiment: only inside the passage",
           f"{lufs_in} vs {lufs_out}")
    rb = tool("revert_changes", {"change_set": ex["change_set"], "confirm": True})
    report(rb.get("complete") and not tool("get_automation", {"track": Y, "param": "volume"}).get("points"),
           "try_mix_experiment discarded: the lane is as before", json.dumps(rb["plan"])[:200])
    # every finding: evidence, honesty, what to listen for, an experiment with a preview or why there is none
    full = tool("review_mix", {"tracks": [X, Y], "from": 1, "to": 9, "max_findings": 20})
    ok = all("listen_for" in f and "uncertainty" in f and isinstance(f.get("measured"), dict) and
             ((f.get("experiment") and f["experiment"].get("preview", {}).get("scope")) or f.get("why_no_experiment"))
             for f in full["findings"])
    report(ok and len(full["checked"]) >= 6, "review_mix: each finding has evidence, uncertainty, listen_for and an experiment preview or why not",
           json.dumps([f["kind"] for f in full["findings"]]) + " more=" + str(full.get("more")))
    alt = (comp[0].get("alternatives") or [{}])[0]
    report(alt.get("arguments", {}).get("kind") == "eq_cut" and alt.get("preview", {}).get("whole_track") is True,
           "review_mix: the EQ alternative is a try_mix_experiment call that says it changes the whole track", json.dumps(alt)[:300])
    # eq_cut: a preview changes nothing and records no change
    eq0 = tool("get_channel_strip", {"track": Y, "params": False})["eq"]
    n0 = tool("list_changes", {"limit": 1}).get("total")
    pv = tool("try_mix_experiment", {"track": Y, "from": 2, "to": 3, "kind": "eq_cut", "freq_hz": 1000, "amount": -6, "band": "mid"})
    report(pv.get("applied") is False and "WHOLE TRACK" in pv["preview"]["scope"] and
           tool("get_channel_strip", {"track": Y, "params": False})["eq"] == eq0 and tool("list_changes", {"limit": 1}).get("total") == n0,
           "try_mix_experiment eq_cut without confirm: a preview, nothing changed, no change set", json.dumps(pv)[:300])
    # confirmed: a free band is used, the passage is remeasured, revert puts the band back
    ex = tool("try_mix_experiment", {"track": Y, "from": 2, "to": 3, "kind": "eq_cut", "freq_hz": 1000, "amount": -6, "band": "mid",
                                     "confirm_whole_track": True})
    b = ex["measured"]["band"]
    used = ex["written"]["eq_band"]
    report(b["after_db"] is not None and b["before_db"] is not None and b["after_db"] < b["before_db"] - 1 and
           not [x for x in eq0["bands"] if x["band"] == used][0]["on"],
           "try_mix_experiment eq_cut: a band that was off, the mid band measured lower in the mix", json.dumps(ex["measured"])[:300])
    rb = tool("revert_changes", {"change_set": ex["change_set"], "confirm": True})
    report(rb.get("complete") and tool("get_channel_strip", {"track": Y, "params": False})["eq"] == eq0,
           "try_mix_experiment eq_cut reverted: the channel EQ is as before", json.dumps(rb["plan"])[:200])
    for op in ("set_channel_eq", "try_mix_experiment"):
        cs = tool("begin_changes", {"name": "Independent EQ bands"})["change_set"]
        if op == "set_channel_eq":
            tool(op, {"track": Y, "bands": [{"band": 2, "on": True, "gain_db": -4}]})
        else:
            tool(op, {"track": Y, "kind": "eq_cut", "from": 2, "to": 3, "amount": -4, "eq_band": 2,
                      "band": "low_mid", "confirm_whole_track": True})
        tool("end_changes")
        later = tool("set_channel_eq", {"track": Y, "bands": [{"band": 3, "on": True, "gain_db": 2}]})
        plan = tool("revert_changes", {"change_set": cs})
        rb = tool("revert_changes", {"change_set": cs, "confirm": True, "plan_id": plan["plan_id"]})
        eq = tool("get_channel_strip", {"track": Y, "params": False})["eq"]
        report(rb["complete"] and eq["bands"][1] == eq0["bands"][1] and abs(eq["bands"][2]["gain_db"] - 2) < .1,
               op + " restores band 2 without disturbing band 3")
        for call in later["recovery"]["restore"]:
            tool(call["tool"], call["arguments"])
    # a manual edit after the experiment survives the revert, and the conflict is reported
    ex = tool("try_mix_experiment", {"track": Y, "from": 2, "to": 3, "kind": "eq_cut", "freq_hz": 1000, "amount": -6,
                                     "confirm_whole_track": True})
    used = ex["written"]["eq_band"]
    tool("set_channel_eq", {"track": Y, "bands": [{"band": used, "gain_db": -2}]}, client="live-test-by-hand")
    rb = tool("revert_changes", {"change_set": ex["change_set"], "confirm": True})
    kept = [x for x in tool("get_channel_strip", {"track": Y, "params": False})["eq"]["bands"] if x["band"] == used][0]
    report(any(i.get("status") == "conflict" for i in rb["plan"]) and kept["gain_db"] == -2,
           "try_mix_experiment: a later edit of the band is a conflict, the edit is kept", json.dumps(rb["plan"])[:300])
    tool("set_channel_eq", {"track": Y, "bands": [{k: v for k, v in x.items() if k in ("band", "on", "type", "freq_hz", "gain_db", "q")}
                                                   for x in eq0["bands"] if x["band"] == used]})
    # all four bands in use: the one doing least is taken over, disclosed, and put back exactly by the revert
    busy = [{"band": 1, "on": True, "gain_db": 2}, {"band": 2, "on": True, "type": "Parametric II", "freq_hz": 300, "gain_db": 1.5, "q": 1},
            {"band": 3, "on": True, "type": "Parametric II", "freq_hz": 2500, "gain_db": 0.5, "q": 1}, {"band": 4, "on": True, "gain_db": -3}]
    tool("set_channel_eq", {"track": Y, "bands": busy})
    eqb = tool("get_channel_strip", {"track": Y, "params": False})["eq"]
    pv = tool("try_mix_experiment", {"track": Y, "from": 2, "to": 3, "kind": "eq_cut", "freq_hz": 1000, "amount": -6})
    report(pv.get("applied") is False and pv["preview"].get("replaces_band_in_use") is True and pv["preview"]["would_set"]["band"] == 3
           and "band_note" in pv["preview"], "eq_cut with every band on: the preview takes over the band doing least (3) and says so",
           json.dumps(pv["preview"])[:300])
    ex = tool("try_mix_experiment", {"track": Y, "from": 2, "to": 3, "kind": "eq_cut", "freq_hz": 1000, "amount": -6, "confirm_whole_track": True})
    report(ex["written"]["eq_band"] == 3, "eq_cut confirmed on the occupied band 3", json.dumps(ex.get("written"))[:200])
    rb = tool("revert_changes", {"change_set": ex["change_set"], "confirm": True})
    report(rb.get("complete") and tool("get_channel_strip", {"track": Y, "params": False})["eq"] == eqb,
           "eq_cut on a band in use reverted: the user's band is back exactly", json.dumps(rb["plan"])[:200])
    pv = tool("try_mix_experiment", {"track": Y, "from": 2, "to": 3, "kind": "eq_cut", "freq_hz": 1000, "eq_band": 2})
    report(pv["preview"]["would_set"]["band"] == 2 and pv["preview"]["replaces_band_in_use"] is True, "eq_band picks the band", json.dumps(pv["preview"])[:200])
    tool("set_channel_eq", {"track": Y, "bands": [{k: v for k, v in x.items() if k in ("band", "on", "type", "freq_hz", "gain_db", "q")}
                                                   for x in eq0["bands"]]})
    # dismissing: a review and an unused suggestion leave the project as it was
    n1 = tool("list_changes", {"limit": 1}).get("total")
    tool("review_mix", {"tracks": [X, Y], "from": 1, "to": 5})
    report(tool("list_changes", {"limit": 1}).get("total") == n1 and not tool("get_automation", {"track": Y, "param": "volume"}).get("points"),
           "review_mix: dismissing every suggestion changes nothing (no change set, no automation)")
    tool("set_mixer", {"track": A, "mute": False})
    for t in (X, Y):
        tool("update_track", {"track": t, "delete": True})
        created.remove(t)


def scenario_midi(M):
    tool("add_track", {"type": "midi", "name": M})
    created.append(M)
    w = tool("write_notes", {"track": M, "start": 1,
                             "notes": [{"pitch": "C3", "start": 0}, {"pitch": 64, "start": 1, "velocity": 80, "channel": 2}]})
    report(w.get("added") == 2, "write_notes", f"added {w.get('added')}")
    notes = [n for p in tool("get_notes", {"track": M})["parts"] for n in p["notes"]]
    report([(n["pitch"], n["velocity"], n["channel"]) for n in notes] == [(60, 100, 1), (64, 80, 2)],
           "get_notes pitch / velocity / channel")
    for field in ({"pitch": "C3x"}, {"velocity": "loud"}, {"start": "5.3.1.0"}, {"channel": 17}, {"velocity": 1.5}):
        refused, reason = tool_error("write_notes", {"track": M, "start": 1, "notes": [{"pitch": 61}, {"pitch": 62, **field}]})
        report(refused and next(iter(field)) in reason, "invalid note batch " + str(field), reason)
    report(tool_error("get_notes", {"track": M, "from": "5x"})[0], "invalid position suffix")
    refused, reason = tool_error("edit_notes", {"delete": [notes[0]["id"]],
                                 "changes": [{"id": notes[1]["id"], "transpose": 64}]})
    report(refused and "transpose" in reason, "transpose outside MIDI range refused", reason)
    report(notes == [n for p in tool("get_notes", {"track": M})["parts"] for n in p["notes"]],
           "bad MIDI batches never insert, delete, clip or replace notes")
    tool("edit_notes", {"changes": [{"id": notes[0]["id"], "transpose": 2, "velocity": 90},
                                    {"id": notes[1]["id"], "move": 0.5}]})
    notes = [n for p in tool("get_notes", {"track": M})["parts"] for n in p["notes"]]
    report([(n["pitch"], n["velocity"], n["start"]) for n in notes] == [(62, 90, 0.0), (64, 80, 1.5)],
           "edit_notes transpose / velocity / move", str([(n["pitch"], n["velocity"], n["start"]) for n in notes]))
    # issue #27: a replace without notes needs an explicit positive length; nothing is cleared by a guess
    parts0 = [(p["id"], p["start"], p["end"]) for p in tool("get_notes", {"track": M})["parts"]]
    before = [n["id"] for p in tool("get_notes", {"track": M})["parts"] for n in p["notes"]]
    errs = [tool_error("write_notes", {"track": M, "start": 1, "mode": "replace", "notes": [], **extra})[1]
            for extra in ({}, {"length": 0}, {"length": -4})]
    errs += [tool_error("write_notes", {"track": M, "start": 1, "mode": "replace", "length": -1, "notes": [{"pitch": 70, "start": 0}]})[1]]
    after = [n["id"] for p in tool("get_notes", {"track": M})["parts"] for n in p["notes"]]
    parts1 = [(p["id"], p["start"], p["end"]) for p in tool("get_notes", {"track": M})["parts"]]
    report(all("length" in e for e in errs) and after == before and parts1 == parts0,
           "write_notes replace with no, zero or negative length: refused, notes and part bounds kept", json.dumps([e[:60] for e in errs]))
    # the end of an explicit clear is exclusive, also across adjacent parts: a note at the end stays (#27)
    wn = tool("write_notes", {"track": M, "start": 5, "notes": [{"pitch": 72, "start": 0, "length": 0.5}, {"pitch": 74, "start": 1, "length": 0.5}]})
    tool("write_notes", {"track": M, "start": 5, "mode": "replace", "length": 1, "notes": []})
    kept = sorted(n["pitch"] for p in tool("get_notes", {"track": M, "from": 5, "to": 6})["parts"] for n in p["notes"])
    report(wn.get("added") == 2 and kept == [74], "write_notes clear of one beat: the note on the beat after it stays (the end is exclusive)",
           str(kept))
    tool("write_notes", {"track": M, "start": 5, "mode": "replace", "length": 4, "notes": []})
    r = tool("update_track", {"track": M, "name": M + "2"})
    created[created.index(M)] = M + "2"
    report(r.get("name") == M + "2", "update_track rename")


def scenario_midi_file():
    import tempfile

    def track(*events):  # (delta ticks, bytes), 96 ticks per beat
        b = b"".join((bytes([0x80 | (d >> 7), d & 0x7F]) if d > 127 else bytes([d])) + e for d, e in events) + b"\x00\xFF\x2F\x00"
        return b"MTrk" + len(b).to_bytes(4, "big") + b

    def name(n):
        return 0, b"\xFF\x03" + bytes([len(n)]) + n.encode()

    L, D = PREFIX + "ImpLead", PREFIX + "ImpDrums"
    data = (b"MThd\x00\x00\x00\x06\x00\x01\x00\x03\x00\x60"
            + track((0, b"\xFF\x58\x04\x03\x02\x18\x08"), (0, b"\xFF\x51\x03\x09\x27\xC0"), (288, b"\xFF\x51\x03\x07\xA1\x20"))  # 3/4, 100 bpm, 120 from beat 3
            + track(name(L), (0, b"\xB1\x01\x40"), (0, b"\x91\x3C\x64"), (96, b"\x81\x3C\x00"), (0, b"\x91\x40\x50"), (192, b"\x81\x40\x00"), (0, b"\xE1\x00\x60"))
            + track(name(D), (0, b"\x99\x24\x64"), (48, b"\x89\x24\x00")))

    def notes(t):
        return [(n["pitch"], n["velocity"], n["channel"], n["pos"], n["length"]) for p in tool("get_notes", {"track": t})["parts"] for n in p["notes"]]

    def timeline():
        o = tool("project_overview")
        return o["tempo"], o["time_signature"]

    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "lt.mid")
        with open(path, "wb") as f:
            f.write(data)
        fp = [t["id"] for t in tool("project_overview")["tracks"]]
        time0 = timeline()
        tool("import_midi", {"path": path, "dry_run": True})
        report([t["id"] for t in tool("project_overview")["tracks"]] == fp, "import_midi dry_run changes nothing")

        r = tool("import_midi", {"path": path, "pos": 3})
        created.extend([L, D])
        report([t["track"] for t in r["tracks"]] == [L, D] and [t["notes"] for t in r["tracks"]] == [2, 1], "import_midi: a track per file track", json.dumps(r["tracks"]))
        report(notes(L) == [(60, 100, 2, "3.1.1.0", 1.0), (64, 80, 2, "3.2.1.0", 2.0)] and notes(D) == [(36, 100, 10, "3.1.1.0", 0.5)],
               "import_midi: pitch, velocity, channel, position and length", json.dumps([notes(L), notes(D)]))
        ctl = [(e["type"], e.get("controller"), e["value"]) for e in tool("get_controllers", {"track": L})["events"]]
        report(("cc", 1, 64) in ctl and ("pitchbend", None, 4096) in ctl and len(ctl) == 2, "import_midi: controllers and pitch bend", str(ctl))
        report(timeline() == time0, "import_midi without tempo keeps the project's tempo and signature")
        err, text = tool_error("import_midi", {"path": path, "pos": 3, "track": L})
        report("already covers" in text and len(notes(L)) == 2, "import_midi refuses to write over a part", text[:120])

        steps = tool("import_midi", {"path": path, "pos": 9, "track": L, "file_tracks": [2], "controllers": False})["recovery"]["undo_steps"]
        report(notes(L)[-1][0] == 36 and notes(L)[-1][3] == "9.1.1.0", "import_midi into a new part on an existing track", str(notes(L)))
        tool("undo", {"steps": steps})
        report(len(notes(L)) == 2, "import_midi: its undo steps take it back", f"{steps} steps")
        report([t["track"] for t in r["tracks"]] == [L, D] and r["recovery"].get("undo_steps") == 3, "import_midi: three undo steps for new tracks", json.dumps(r["recovery"]))

        before = [t["id"] for t in tool("project_overview")["tracks"]]
        r = tool("import_midi", {"path": path, "pos": 41, "tempo": True, "type": "midi"})
        tempo, sig = timeline()
        report([(t["at"], round(t["bpm"], 2)) for t in tempo[-2:]] == [("41.1.1.0", 100.0), ("42.1.1.0", 120.0)] and sig[-1] == {"bar": 41, "signature": "3/4"},
               "import_midi tempo: the file's tempo map and signature", json.dumps([tempo, sig]))
        new = [t["track_id"] for t in r["tracks"]]
        report([n[3] for n in notes(new[0])] == ["41.1.1.0", "41.2.1.0"], "import_midi tempo: the notes sit on the new bars", str(notes(new[0])))
        tool("undo", {"steps": r["recovery"]["undo_steps"]})
        report(timeline() == time0 and [t["id"] for t in tool("project_overview")["tracks"]] == before,
               "import_midi tempo: its undo steps restore tempo, signature and tracks", json.dumps([timeline(), time0]))

        # revert_changes takes a whole import back; an instrument track plays notes of every MIDI channel
        tool("import_midi", {"path": path, "pos": 41, "tempo": True})
        cs = tool("list_changes", {"limit": 1})["change_sets"][0]["change_set"]
        rv = tool("revert_changes", {"change_set": cs, "confirm": True})
        report(rv.get("complete") is True and timeline() == time0 and [t["id"] for t in tool("project_overview")["tracks"]] == before,
               "import_midi tempo: revert_changes takes it back", json.dumps(rv)[:200])
        tool("load_preset", {"track": D, "preset": instrument_presets(1)[0]["preset"]})
        level = None
        for _ in range(10):  # the samples load in the background
            time.sleep(2)
            level = tool("analyze_audio", {"from": 3, "to": 4, "tracks": [D]})["loudness"]["momentary_max_lufs"]
            if level is not None and level > -60:
                break
        report(level is not None and level > -60, "import_midi: notes on channel 10 sound on a new instrument track", f"{level} LUFS")
        for t in (L, D):  # they sound at bar 3, where later steps measure silence
            tool("update_track", {"track": t, "delete": True})
            if t in created:
                created.remove(t)


def scenario_export_midi(A):
    """what export_midi writes comes back through import_midi as it was"""
    import tempfile
    X, Y = PREFIX + "ExpLead", PREFIX + "ExpBack"
    tool("add_track", {"type": "midi", "name": X})
    created.append(X)
    tool("write_notes", {"track": X, "start": 3, "notes": [{"pitch": 60, "start": 0, "length": 1, "velocity": 90}, {"pitch": 60, "start": 1, "length": 0.5, "velocity": 70},
                                                          {"pitch": 67, "start": 2.25, "length": 1.5, "velocity": 110}]})
    tool("write_controllers", {"track": X, "start": 3, "events": [{"type": "cc", "controller": 1, "value": 64, "start": 0}, {"type": "pitchbend", "value": 4096, "start": 1}]})

    def content(t):
        return ([(n["pitch"], n["velocity"], n["pos"], n["length"]) for p in tool("get_notes", {"track": t})["parts"] for n in p["notes"]],
                [(e["type"], e.get("controller"), e["value"], e["start"]) for e in tool("get_controllers", {"track": t})["events"]])

    changes = tool("list_changes", {"limit": 1}).get("total")
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "MIDI Grüße.mid")
        r = tool("export_midi", {"path": path, "tracks": [X], "dry_run": True})
        report(not os.path.exists(path) and r["tracks"][0]["notes"] == 3 and r["tracks"][0]["range"] == ["C3", "G3"], "export_midi dry_run writes nothing", json.dumps(r)[:250])
        r = tool("export_midi", {"path": os.path.splitext(path)[0], "tracks": [X]})
        report(r["path"] == path and os.path.getsize(path) == r["bytes"] and open(path, "rb").read(4) == b"MThd", "export_midi writes the file", json.dumps(r)[:250])
        first = open(path, "rb").read()
        err, text = tool_error("export_midi", {"path": path, "tracks": [X]})
        report(err and "exists already" in text and open(path, "rb").read() == first, "export_midi never replaces a file", text[:120])
        report(tool("list_changes", {"limit": 1}).get("total") == changes, "export_midi changes nothing in the project")
        o = tool("project_overview")
        f = tool("import_midi", {"path": path, "dry_run": True})["file"]
        num, den = o["time_signature"][0]["signature"].split("/")
        report(abs(f["tempo"][0]["bpm"] - o["tempo"][0]["bpm"]) < 0.01 and f"{num}/{den}" in json.dumps(f), "export_midi: the project's tempo and time signature", json.dumps(f)[:300])
        want = content(X)
        expected = [(60, 90, "3.1.1.0", 1), (60, 70, "3.2.1.0", .5), (67, 110, "3.3.2.0", 1.5)]
        report(want[0] == expected and [e[:3] for e in want[1]] == [("cc", 1, 64), ("pitchbend", None, 4096)],
               "export_midi: independent note and controller fixture", str(want))
        back = tool("import_midi", {"path": path, "pos": 1, "type": "midi"})["tracks"][0]["track_id"]
        tool("update_track", {"track": back, "name": Y})
        created.append(Y)
        report(content(Y) == want and len(want[0]) == 3 and len(want[1]) == 2, "export_midi and import_midi: notes and controllers as they were", json.dumps([content(Y), want]))
        # a passage starts the file; a note that sounds across its end is cut, muted parts stay out
        r = tool("export_midi", {"path": os.path.join(d, "passage.mid"), "tracks": [X], "from": "3.2.1.0", "to": "3.4.1.0", "controllers": False})
        report(r["tracks"][0]["notes"] == 2 and r["tracks"][0]["controllers"] == 0 and r["length_beats"] == 2, "export_midi: a passage", json.dumps(r)[:250])
        # a tempo ramp becomes steps that take exactly as long
        steps = tool("set_tempo", {"bpm": 60, "at": 4, "ramp": True})["recovery"].get("undo_steps", 1)
        o = tool("project_overview")
        tool("export_midi", {"path": os.path.join(d, "ramp.mid"), "tracks": [X]})
        steps_in_file = tool("import_midi", {"path": os.path.join(d, "ramp.mid"), "dry_run": True})["file"]["tempo"]
        ends = [t["beat"] for t in steps_in_file[1:]] + [11.75]
        seconds = sum((b - t["beat"]) * 60 / t["bpm"] for t, b in zip(steps_in_file, ends))
        exact = -12 * math.log(1 - 11.75 / 24)  # 120 to 60 bpm over 12 beats, linear in beats
        report(any(t.get("ramp") for t in o["tempo"]) and len(steps_in_file) == 47 and abs(seconds - exact) < 0.005, "export_midi: a tempo ramp in steps that take as long",
               f"{len(steps_in_file)} steps, {seconds:.4f} s, exact {exact:.4f} s")
        tool("undo", {"steps": steps})
        part = tool("get_notes", {"track": X})["parts"][0]["id"]
        tool("update_events", {"changes": [{"id": part, "muted": True}]})
        err, text = tool_error("export_midi", {"path": os.path.join(d, "muted.mid"), "tracks": [X]})
        report(err and "not muted" in text and not os.path.exists(os.path.join(d, "muted.mid")), "export_midi: muted parts are left out", text[:120])
        err, text = tool_error("export_midi", {"path": os.path.join(d, "audio.mid"), "tracks": [A]})
        report(err and "not a MIDI" in text, "export_midi refuses an audio track", text[:120])


def scenario_duplicate_track(A):
    T, G = PREFIX + "DupTrack", PREFIX + "DupFx"
    tool("add_track", {"type": "instrument", "name": T})
    created.append(T)
    before_fx = {t["id"] for t in tool("project_overview")["tracks"]}
    tool("add_track", {"type": "fx", "name": G})
    for track in tool("project_overview")["tracks"]:
        if track["type"] == "folder" and track["id"] not in before_fx:
            created.insert(0, track["id"])
    created.append(G)
    tool("load_preset", {"track": T, "preset": instrument_presets(1)[0]["preset"]})
    tool("write_notes", {"track": T, "start": 3, "notes": [{"pitch": 60, "start": 0, "length": 2}, {"pitch": 64, "start": 2, "length": 1}]})
    tool("set_insert", {"track": T, "slot": 2, "plugin": "DJ-Eq"})
    tool("set_channel_eq", {"track": T, "bands": [{"band": 2, "on": True, "type": "Parametric II", "freq_hz": 700, "gain_db": -5, "q": 2}]})
    tool("set_send", {"track": T, "slot": 1, "destination": G, "on": True, "volume_db": -10})
    tool("set_mixer", {"track": T, "volume_db": -6, "pan": 30})
    tool("write_automation", {"track": T, "param": "volume", "points": [{"pos": 3, "value": -6}, {"pos": 5, "value": -12}]})

    def without_ids(x):
        if isinstance(x, dict):
            return {k: without_ids(v) for k, v in x.items() if k not in ("id", "track", "track_id", "name", "lane", "lane_id", "channel", "revision", "part", "debug_plugin_object")}
        return [without_ids(v) for v in x] if isinstance(x, list) else x

    def state(t):
        return {"notes": [(n["pitch"], n["velocity"], n["pos"], n["length"]) for p in tool("get_notes", {"track": t})["parts"] for n in p["notes"]],
                "mixer": without_ids(tool("get_mixer", {"track": t})), "inserts": without_ids(tool("get_inserts", {"track": t})),
                "sends": without_ids(tool("get_sends", {"track": t})), "strip": without_ids(tool("get_channel_strip", {"track": t})),
                "automation": without_ids(tool("get_automation", {"track": t, "param": "volume"}))}

    def loudness(t):
        level = None
        for _ in range(10):  # the samples load in the background
            level = tool("analyze_audio", {"from": 3, "to": 4, "tracks": [t]})["loudness"]["momentary_max_lufs"]
            if level is not None and level > -60:
                break
            time.sleep(2)
        return level

    order = [t["name"] for t in tool("project_overview")["tracks"]]
    before, heard = state(T), loudness(T)
    r = tool("duplicate_track", {"track": T})
    C = r["name"]
    created.append(C)
    now = [t["name"] for t in tool("project_overview")["tracks"]]
    report(C == T + " (D)" and now == order[:order.index(T) + 1] + [C] + order[order.index(T) + 1:] and now[r["index"] - 1] == C and r["undo_steps"] == 1,
           "duplicate_track: the copy sits right below", json.dumps(r))
    after = state(C)
    for k in before:
        report(after[k] == before[k], f"duplicate_track: {k} as on the original", "" if after[k] == before[k] else json.dumps([before[k], after[k]])[:600])
    report(state(T) == before, "duplicate_track: the original is unchanged")
    copy = loudness(C)
    report(heard is not None and copy is not None and heard > -60 and abs(heard - copy) < 1.5, "duplicate_track: the copy sounds like the original", f"{heard} / {copy} LUFS")
    # independent of each other
    note = tool("get_notes", {"track": C})["parts"][0]["notes"][0]["id"]
    tool("edit_notes", {"changes": [{"id": note, "pitch": 48}]})
    tool("set_mixer", {"track": C, "pan": -50})
    report(state(T) == before and state(C)["notes"][0][0] == 48, "duplicate_track: changes on the copy do not reach the original")
    tool("update_track", {"track": C, "delete": True})
    created.remove(C)
    r = tool("duplicate_track", {"track": T, "name": T + "Sound", "parts": False})
    created.append(T + "Sound")
    s2 = state(T + "Sound")
    report(not s2["notes"] and s2["inserts"] == before["inserts"] and r["undo_steps"] == 2, "duplicate_track parts: false copies the track and its sound only", json.dumps(r))
    tool("undo", {"steps": r["undo_steps"]})
    created.remove(T + "Sound")
    report([t["name"] for t in tool("project_overview")["tracks"]] == order and state(T) == before, "duplicate_track: undo takes it back")
    # in a folder the copy stays in the folder, below the original
    H = PREFIX + "DupFolder"
    tool("add_track", {"type": "folder", "name": H})
    created.append(H)
    tool("update_track", {"track": T, "folder": H})
    r = tool("duplicate_track", {"track": T})
    inside = [t["name"] for t in tool("project_overview")["tracks"] if t.get("folder") == H]
    report(inside == [T, r["name"]], "duplicate_track: in a folder", str(inside))
    tool("undo", {"steps": r["undo_steps"]})
    tool("update_track", {"track": T, "folder": None})
    # MIDI tracks have a different clone implementation from instrument tracks.
    midi = PREFIX + "DupMidi"
    tool("add_track", {"type": "midi", "name": midi})
    created.append(midi)
    tool("write_notes", {"track": midi, "start": 3, "notes": [{"pitch": 62, "start": 0, "length": 1, "velocity": 84}]})
    r = tool("duplicate_track", {"track": midi})
    created.append(r["name"])
    notes = [n for p in tool("get_notes", {"track": r["name"]})["parts"] for n in p["notes"]]
    report([(n["pitch"], n["velocity"]) for n in notes] == [(62, 84)], "duplicate_track: MIDI track with notes")
    tool("undo", {"steps": r["undo_steps"]})
    created.remove(r["name"])
    # an audio track; folders and effect channels are refused
    events = len(next(t for t in tool("project_overview")["tracks"] if t["name"] == A).get("parts", []))
    r = tool("duplicate_track", {"track": A})
    copy = next(t for t in tool("project_overview")["tracks"] if t["id"] == r["id"])
    report(events > 0 and len(copy.get("parts", [])) == events, "duplicate_track: an audio track with its events", json.dumps(r))
    tool("undo", {"steps": r["undo_steps"]})
    err, text = tool_error("duplicate_track", {"track": G})
    report(err and "only audio, MIDI and instrument" in text, "duplicate_track refuses an FX channel", text[:120])
    # A later instrument can pick up the MIDI track's notes in bar 3.
    for t in (T, G, H, midi):
        tool("update_track", {"track": t, "delete": True})
        created.remove(t)


def scenario_recording_setup(strip_notes, A):
    M, I = PREFIX + "RecMidi", PREFIX + "RecInst"
    for kind, name in (("midi", M), ("instrument", I)):
        tool("add_track", {"type": kind, "name": name})
        created.append(name)
    before = strip_notes(tool("get_recording_setup"))
    sends_before = tool("get_sends", {"track": A})["sends"]
    destinations = tool("project_overview")["tracks"]
    rows = {t["track"]: t for t in before["tracks"]}
    report({A, M, I} <= set(rows) and all({"armed", "monitor", "input"} <= set(rows[t]) for t in (A, M, I)),
           "get_recording_setup: audio, MIDI and instrument tracks", json.dumps({t: rows.get(t) for t in (A, M, I)}))
    report(set(before["metronome"]) == {"on", "while_recording", "while_playing", "count_in", "count_in_bars"}, "get_recording_setup: metronome", json.dumps(before["metronome"]))
    try:
        # A previous scenario can leave an inactive FX send. Cubase can list that
        # FX input yet refuse the routing cycle; exercise input selection without
        # a return path and restore the sends after restoring the input.
        for send in sends_before:
            tool("set_send", {"track": A, "slot": send["slot"], "destination": None})
        for t in (A, M, I):
            r = tool("set_recording_setup", {"tracks": [{"track": t, "armed": True, "monitor": True}], "disarm_others": True})
            now = {x["track"]: x for x in tool("get_recording_setup")["tracks"]}
            report(now[t]["armed"] and now[t]["monitor"] and [x for x in now if now[x]["armed"]] == [t], f"set_recording_setup: only {t} armed, with monitoring", json.dumps(now[t]))
            r = tool("set_recording_setup", {"tracks": [{"track": t, "armed": False, "monitor": False}]})
            report(not any(x["armed"] for x in r["tracks"]) and any("no track is armed" in n for n in r["notes"]), f"set_recording_setup: {t} disarmed", json.dumps(r["notes"]))
            # Sample the input menu, disconnect, then restore the initial selection.
            one = tool("get_recording_setup", {"track": t})["tracks"][0]
            for want in one["input_choices"][:3] + [None, one["input"]]:
                print(f"CHECK set_recording_setup: input of {t}: {want}", flush=True)
                got = {x["track"]: x for x in tool("set_recording_setup", {"tracks": [{"track": t, "input": want}]})["tracks"]}[t]["input"]
                actual = tool("get_recording_setup", {"track": t})["tracks"][0]
                report(actual["input"] == got and input_matches(want, got, one["input_choices"], destinations),
                       f"set_recording_setup: input of {t}: {want}", str(got))
        # the metronome: every switch, and the length of the count-in, read back by a fresh controller
        m0 = before["metronome"]
        other = 3 if m0["count_in_bars"] != 3 else 2
        r = tool("set_recording_setup", {"metronome": not m0["on"], "click_while_recording": not m0["while_recording"], "click_while_playing": not m0["while_playing"],
                                         "count_in": not m0["count_in"], "count_in_bars": other})
        want = {"on": not m0["on"], "while_recording": not m0["while_recording"], "while_playing": not m0["while_playing"], "count_in": not m0["count_in"], "count_in_bars": other}
        report(tool("get_recording_setup")["metronome"] == want, "set_recording_setup: metronome and count-in", json.dumps(want))
        call = r["recovery"]["restore"][0]
        tool(call["tool"], call["arguments"])
        report(strip_notes(tool("get_recording_setup")) == before, "set_recording_setup: its recovery puts everything back")
        err, text = tool_error("set_recording_setup", {"metronome": not m0["on"], "tracks": [{"track": A, "armed": True}, {"track": M, "input": "no such input"}]})
        report(err and "offered" in text and strip_notes(tool("get_recording_setup")) == before, "set_recording_setup: a wrong input changes nothing", text[:160])
    finally:
        now = strip_notes(tool("get_recording_setup"))
        if now != before:
            m = before["metronome"]
            tool("set_recording_setup", {"tracks": [{"track": t["id"], "armed": t["armed"], "monitor": t["monitor"], "input": t["input"]} for t in before["tracks"]],
                                         "metronome": m["on"], "click_while_recording": m["while_recording"], "click_while_playing": m["while_playing"],
                                         "count_in": m["count_in"], "count_in_bars": m["count_in_bars"]})
        for send in sends_before:
            tool("set_send", {"track": A, **send})
        report(tool("get_sends", {"track": A})["sends"] == sends_before,
               "set_recording_setup: input checks restore the existing sends")


def scenario_record_take():
    """arming decides what is recorded, and the count-in delays it: a take of a second on one of two tracks"""
    X, Y = PREFIX + "Take", PREFIX + "NoTake"
    for name in (X, Y):
        tool("add_track", {"type": "audio", "name": name})
        created.append(name)
    before = tool("get_recording_setup")["metronome"]
    choices = tool("get_recording_setup", {"track": X})["tracks"][0]["input_choices"]
    if not choices:
        skip("record_take", "no audio input here")
        return

    def events(t):
        return next(x for x in tool("project_overview")["tracks"] if x["name"] == t).get("parts", [])

    def take(**clicks):
        tool("set_recording_setup", {"tracks": [{"track": X, "armed": True, "monitor": False, "input": choices[0]}, {"track": Y, "armed": False}], "disarm_others": True, **clicks})
        tool("transport", {"action": "locate", "at": 9})
        tool("transport", {"action": "record"})
        time.sleep(3)  # at 120 bpm one bar is 2 s
        tool("transport", {"action": "stop"})
        time.sleep(1)
        got = events(X)
        return sum(p["end_s"] - p["start_s"] if "end_s" in p else p.get("length_s", 0) for p in got), got

    try:
        plain, got = take(count_in=False, metronome=False)
        report(len(got) >= 1 and not events(Y), "record_take: only the armed track records", json.dumps(got)[:200])
        tool("undo", {"steps": 1})
        counted, got2 = take(count_in_bars=1, metronome=False)
        report(len(got2) >= 1 and 1.5 < plain - counted < 2.5, "record_take: a bar of count-in comes first", f"{plain:.2f} s without, {counted:.2f} s with")
        tool("undo", {"steps": 1})
    finally:
        tool("set_recording_setup", {"tracks": [{"track": X, "armed": False}], "metronome": before["on"], "count_in": before["count_in"], "count_in_bars": before["count_in_bars"]})


def scenario_save_project():
    """writes three files into the scratch project's folder and removes exactly those"""
    s0 = tool("save_project", {"dry_run": True})
    folder = s0.get("project_folder", "")
    if not report(s0["file"] is None and "cubase-mcp-scratch" in os.path.realpath(folder).split(os.sep)[-2:],
                  "save_project: a scratch project that was never saved", json.dumps(s0)[:200]):
        return
    report(s0["modified"] is True and "never saved" in s0["cannot"], "save_project dry_run: unsaved, needs a name", s0.get("cannot", ""))
    stem = PREFIX + "Save ä"
    mine = [os.path.join(folder, stem + x + ".cpr") for x in ("", " copy", " two")]
    if not report(not any(os.path.lexists(p) for p in mine), "save_project: the test's file names are free", folder):
        return

    def digest(p):
        with open(p, "rb") as f:
            return hashlib.sha256(f.read()).hexdigest()

    def files():
        return {n for n in os.listdir(folder) if n.endswith((".cpr", ".bak"))}

    before = files()
    try:
        report(tool_error("save_project", {"copy": True})[0] and files() == before, "save_project: no copy before the first save")
        r = tool("save_project", {"path": stem})
        report(r["saved"] and r["did"] == "first_save" and r["path"] == mine[0] == r["file"] and r["modified"] is False and os.path.getsize(mine[0]) == r["bytes"],
               "save_project: first save, the project has that file and nothing unsaved", json.dumps(r)[:250])
        r = tool("save_project")
        report(r["saved"] is False, "save_project: nothing to save", r.get("why", ""))
        first = digest(mine[0])
        if os.name == "nt":
            import stat
            os.chmod(mine[0], stat.S_IREAD)
            try:
                check = tool("save_project", {"dry_run": True})
                report("write-protected" in check.get("cannot", "") and digest(mine[0]) == first,
                       "save_project: read-only project is refused before a save", str(check)[:200])
            finally:
                os.chmod(mine[0], stat.S_IWRITE)
        T = tool("add_track", {"type": "midi", "name": PREFIX + "Saved"})
        report(tool("save_project", {"dry_run": True})["modified"] is True, "save_project dry_run: an edit makes unsaved changes")
        r = tool("save_project", {"copy": True})
        report(r["path"] == mine[1] and r["did"] == "copy" and r["file"] == mine[0] and r["modified"] is True and digest(mine[0]) == first,
               "save_project: a copy leaves the project's file and its unsaved changes alone", json.dumps(r)[:250])
        needle = (PREFIX + "Saved").encode()
        with open(mine[0], "rb") as a, open(mine[1], "rb") as b:
            report(needle not in a.read() and needle in b.read(), "save_project: the copy holds the new track, the saved file does not")
        report(tool_error("save_project", {"copy": True, "path": stem})[0] and tool_error("save_project", {"path": stem + " other"})[0]
               and digest(mine[0]) == first, "save_project: no existing file is replaced, no silent Save As")
        r = tool("save_project")
        with open(mine[0], "rb") as a:
            report(r["saved"] and r["did"] == "save" and r.get("replaced_earlier_save") and r["modified"] is False and needle in a.read() and "does not bring that back" in r["recovery"].get("note", ""),
                   "save_project: a plain save writes the changes into the project's file", json.dumps(r)[:250])
        r = tool("save_project", {"copy": True, "path": os.path.join(folder, stem + " two.cpr")})
        report(r["path"] == mine[2] and r["modified"] is False, "save_project: a copy of a saved project leaves it saved", json.dumps(r)[:200])
        report(files() - before == {os.path.basename(p) for p in mine}, "save_project: exactly these files were written", str(files() - before))
        tool("update_track", {"track": T.get("id") or PREFIX + "Saved", "delete": True})
    finally:
        for p in mine:
            if os.path.isfile(p):
                os.remove(p)


def scenario_arrangement(R, A):
    tool("add_track", {"type": "midi", "name": R})
    created.append(R)
    tool("write_notes", {"track": R, "start": 1, "notes": [{"pitch": 60, "start": 0, "length": 3}, {"pitch": 62, "start": 2}]})
    tool("write_controllers", {"track": R, "start": 1, "events": [{"type": "cc", "controller": 1, "start": 3, "value": 90}]})

    def parts():
        return tool("get_notes", {"track": R})["parts"]

    # a ramp up to the part's end stays inside [start, start+length): the part does not grow, no doubled point
    p0 = parts()[0]
    tool("write_controllers", {"track": R, "start": 1, "ramps": [
        {"controller": 11, "start": 0, "length": 2, "from_value": 0, "to_value": 100, "resolution": 1},
        {"controller": 11, "start": 2, "length": 2, "from_value": 100, "to_value": 50, "resolution": 1}]})
    p1 = parts()[0]
    cc11 = [e for e in tool("get_controllers", {"track": R})["events"] if e.get("controller") == 11]
    starts = [e.get("pos") or e.get("start") for e in cc11]
    report(abs(p1["end_s"] - p0["end_s"]) < 1e-6 and len(starts) == len(set(map(str, starts))),
           "write_controllers ramps: the part keeps its end, two ramps that meet write no doubled point",
           f"{p0.get('end_s')} -> {p1.get('end_s')} {starts}")
    tool("write_controllers", {"track": R, "start": 1, "length": 4, "mode": "replace", "clear": [{"type": "cc", "controller": 11}]})

    bps = tool("project_overview")["tempo"][0]["bpm"] / 60.0

    def shape(p):  # notes relative to their part, so copies compare equal
        return [(n["pitch"], round(n["start"] - p["start_s"] * bps, 3), n["length"]) for n in p["notes"]]

    pid = parts()[0]["id"]
    m = tool("edit_arrangement", {"op": "move", "ids": [pid], "to": 3})
    p = parts()[0]
    # right after the move the notes must read at their new place (Cubase updates part contexts lazily)
    report(m.get("moved", [{}])[0].get("start") == "3.1.1.0" and [n["pos"] for n in p["notes"]] == ["3.1.1.0", "3.3.1.0"],
           "edit_arrangement move: part and its notes", str([n["pos"] for n in p["notes"]]))
    original = shape(p)
    d = tool("edit_arrangement", {"op": "duplicate", "ids": [pid], "times": 2})
    c = tool("edit_arrangement", {"op": "copy", "ids": [pid], "to": 9})
    ps = parts()
    report([q["start"] for q in ps] == ["3.1.1.0", "4.1.1.0", "5.1.1.0", "9.1.1.0"] and all(shape(q) == original for q in ps),
           "edit_arrangement duplicate x2 / copy: same content at new places",
           str([(q["start"], shape(q)) for q in ps]))
    report(len(d["copies"]) == 2 and len(c["copies"]) == 1 and all(x.get("events") == 3 for x in d["copies"] + c["copies"]), "copies carry notes and controllers")
    report(d.get("undo_steps") == 1 and c.get("undo_steps") == 1, "copies of MIDI parts take one undo step", f"{d.get('undo_steps')}, {c.get('undo_steps')}")
    # onto another track: everything in and on the part comes along, the source stays (copy) or goes (move)
    O = PREFIX + "Other"
    tool("add_track", {"type": "midi", "name": O})

    def on(t):
        return tool("get_notes", {"track": t})["parts"]

    last = ps[-1]["id"]
    tool("update_events", {"changes": [{"id": last, "name": "Riff", "muted": True}]})
    x = tool("edit_arrangement", {"op": "copy", "ids": [last], "track": O})
    q = on(O)
    report([(p["start"], shape(p)) for p in q] == [("9.1.1.0", original)] and q[0]["id"] == x["copies"][0]["id"] and len(parts()) == 4
           and "overlaps" not in x, "edit_arrangement copy onto another track, same time", json.dumps(x)[:250])
    ov = [t for t in tool("project_overview")["tracks"] if t["name"] == O][0]["parts"][0]
    report(ov["name"] == "Riff" and ov["muted"] is True, "... with its name and mute", json.dumps(ov)[:200])
    cc = tool("get_controllers", {"track": O})
    report("cc" in json.dumps(cc), "... with its controllers", json.dumps(cc)[:200])
    x = tool("edit_arrangement", {"op": "move", "ids": [last], "track": O, "to": "9.3"})
    q = on(O)
    report([p["start"] for p in q] == ["9.1.1.0", "9.3.1.0"] and all(shape(p) == original for p in q) and len(parts()) == 3
           and x["undo_steps"] == 1 and [v["start"] for v in x["overlaps"]] == ["9.1.1.0"],
           "edit_arrangement move onto another track and place, names the overlap", json.dumps(x)[:300])
    tool("undo")
    report(len(on(O)) == 1 and [q["start"] for q in parts()] == ["3.1.1.0", "4.1.1.0", "5.1.1.0", "9.1.1.0"], "undo of the move: back on its track")
    e1 = tool_error("edit_arrangement", {"op": "move", "ids": [last], "track": A})
    e2 = tool_error("edit_arrangement", {"op": "duplicate", "ids": [last], "track": O})
    report(e1[0] and "not a MIDI" in e1[1] and e2[0] and "move or copy" in e2[1] and len(parts()) == 4,
           "a MIDI part does not go onto an audio track, 'track' only with move and copy", f"{e1[1][:90]} | {e2[1][:60]}")
    tool("update_track", {"track": O, "delete": True})
    # Split the named, muted part without normalizing its properties first.
    ps = parts()
    s = tool("edit_arrangement", {"op": "split", "ids": [ps[-1]["id"]], "at": "9.2.1.0"})
    ps = parts()
    report([(q["start"], [n["pitch"] for n in q["notes"]]) for q in ps[-2:]] == [("9.1.1.0", [60]), ("9.2.1.0", [62])]
           and s.get("notes_across_split") == 1, "edit_arrangement split", str([(q["start"], q["end"]) for q in ps[-2:]]))
    report(all(p.get("name") == "Riff" and p.get("muted") is True for p in ps[-2:]),
           "split preserves mute and name on both halves")
    report(ps[-1]["notes"][0]["pos"] == "9.3.1.0", "split preserves absolute note placement")
    tool("undo", {"steps": s.get("undo_steps", 2)})
    report([(q["start"], q["end"]) for q in parts()][-1] == ("9.1.1.0", "10.1.1.0"), "undo of split restores the part")
    x = tool("edit_arrangement", {"op": "delete", "ids": [q["id"] for q in parts()[1:]]})
    report(len(x.get("deleted", [])) == 3 and len(parts()) == 1, "edit_arrangement delete")
    # empty part with a name, rename, overlap refused
    cp = tool("create_part", {"track": R, "start": 12, "end": 14, "name": "Intro"})
    report(cp.get("name") == "Intro" and cp.get("start") == "12.1.1.0" and cp.get("end") == "14.1.1.0" and cp.get("notes") == 0,
           "create_part: empty, named", str(cp))
    try:
        tool("create_part", {"track": R, "start": 13})
        report(False, "create_part refuses an overlap")
    except ToolError as e:
        report("already covers" in str(e), "create_part refuses an overlap", str(e)[:80])
    u = tool("update_events", {"changes": [{"id": cp["id"], "name": "Verse"}]})["events"][0]
    report(u.get("name") == "Verse", "update_events renames a part", str(u.get("name")))
    tool("undo", {"steps": 2})
    report(len(parts()) == 1, "undo removes the created part")
    # Keep bar 3 free for the audio event and delivery checks.
    tool("update_track", {"track": R, "delete": True})
    created.remove(R)


def scenario_chords():
    def now():
        return [(c["pos"], c["name"]) for c in tool("get_chords_and_keys", {"from": 20, "to": 30})["chords"]]
    before_all = tool("get_chords_and_keys")["chords"]
    def chord_tracks():
        return [t for t in tool("project_overview").get("tracks", []) if t.get("type") == "chord"]
    had_track = bool(chord_tracks())
    if now():
        report(False, "write_chords: bars 20-30 of the scratch project are free of chords", str(now()))
        return
    prog = [{"pos": 20, "chord": "Am7"}, {"pos": 21, "chord": "C/E"}, {"pos": 22, "root": "G", "intervals": [4, 7, 10, 13]},
            {"pos": 23, "chord": "F#m7b5"}]
    d = tool("write_chords", {"chords": prog, "dry_run": True})
    report(d.get("dry_run") and [x["chord"] for x in d["add"]] == ["Am7", "C/E", "G [4,7,10,13]", "F#m7b5"] and d["add"][1]["bass"] == "E"
           and now() == [], "write_chords dry run: plan with the slash bass, nothing written", json.dumps(d)[:200])
    w = tool("write_chords", {"chords": prog})
    report(bool(w.get("chord_track_created")) == (not had_track) and len(chord_tracks()) == 1,
           "write_chords: " + ("uses the chord track" if had_track else "creates the missing chord track"), str(w.get("undo_steps")))
    names = [x.get("cubase") for x in w.get("written", [])]
    report(w.get("verified") is True and names == ["Amin7", "C/E", "G7/b9", "F#min7/b5"],
           "write_chords: native chord events, inversion and slash bass read back", str(names))
    steps_ = w.get("undo_steps", 1)
    got = tool("get_chords_and_keys", {"from": 20, "to": 30})["chords"]
    report([c["pos"] for c in got] == ["20.1.1.0", "21.1.1.0", "22.1.1.0", "23.1.1.0"] and got[1]["bassNote"] == "28"
           and all(c.get("id", "").startswith("chd_") for c in got), "get_chords_and_keys: positions, bass and ids", str(got[:2]))
    bad, msg = tool_error("write_chords", {"chords": [{"pos": 21, "chord": "Em"}]})
    report(bad and "conflicting chord" in msg and "C/E" in msg and now()[1] == ("21.1.1.0", "C/E"),
           "write_chords refuses a position with an authored chord, nothing changed", msg[:90])
    bad, msg = tool_error("write_chords", {"chords": [{"pos": 24, "chord": "Hxyz"}]})
    report(bad and "cannot read the chord" in msg and len(now()) == 4, "write_chords refuses an unreadable chord name", msg[:80])
    r = tool("write_chords", {"mode": "replace", "from": 21, "to": 23, "chords": [{"pos": 21, "chord": "Em"}, {"pos": "21.3.1", "chord": "E7"}]})
    report(r.get("verified") and [x["chord"] for x in r["removed"]] == ["C/E", "G7/b9"]
           and now() == [("20.1.1.0", "Amin7"), ("21.1.1.0", "Emin"), ("21.3.1.0", "E7"), ("23.1.1.0", "F#min7/b5")],
           "write_chords replace: only the range changes", str(now()))
    tool("undo", {"steps": 1})
    report([n for _, n in now()] == ["Amin7", "C/E", "G7/b9", "F#min7/b5"], "undo restores the replaced chords", str(now()))
    tool("undo", {"steps": steps_})
    after = tool("get_chords_and_keys")["chords"]
    report(now() == [] and len(after) == len(before_all) and bool(chord_tracks()) == had_track,
           "undo removes the written chords" + ("" if had_track else " and the new chord track"), str(after[:2]))


def scenario_chord_follow():
    def notes(t):
        return [(n["name"], n["pos"]) for p in tool("get_notes", {"track": t}).get("parts", []) for n in p["notes"]]
    def bar(ns, b):
        return sorted(n for n, pos in ns if pos.startswith(str(b) + "."))
    def followers():
        return [(f["track"], f["mode"], f.get("voice")) for f in tool("get_chords_and_keys").get("followers", [])]
    if tool("get_chords_and_keys", {"from": 40, "to": 43})["chords"] or followers():
        report(False, "follow_chord_track: bars 40-43 free of chords, no track follows (scratch project)", str(followers()))
        return
    bass, keys = PREFIX + "FBass", PREFIX + "FKeys"
    steps = 0
    for name in (bass, keys):
        steps += tool("add_track", {"type": "midi", "name": name})["recovery"]["undo_steps"]
    if not tool("get_chords_and_keys")["chords"]:
        bad, msg = tool_error("follow_chord_track", {"tracks": [{"track": bass, "mode": "root_notes"}]})
        report(bad and "no chords" in msg, "follow_chord_track refuses when there are no chords", msg[:120])
    steps += tool("write_chords", {"chords": [{"pos": 40, "chord": "C"}, {"pos": 41, "chord": "Am"}, {"pos": 42, "chord": "F"}]})["undo_steps"]
    steps += tool("write_notes", {"track": bass, "start": 40, "notes": [{"pitch": "C2", "start": s, "length": 1} for s in range(12)]})["recovery"]["undo_steps"]
    steps += tool("write_notes", {"track": keys, "start": 40, "notes": [{"pitch": p, "start": s, "length": 4} for s in (0, 4, 8)
                                                                        for p in ("C3", "E3", "G3")]})["recovery"]["undo_steps"]
    b0, k0 = notes(bass), notes(keys)
    want = [{"track": bass, "mode": "root_notes"}, {"track": keys, "mode": "chords"}]
    d = tool("follow_chord_track", {"tracks": want, "dry_run": True})
    report(d.get("dry_run") and [t["now"]["mode"] for t in d["tracks"]] == ["off", "off"] and notes(bass) == b0 and not followers(),
           "follow_chord_track dry run: each track's setting and what would happen, nothing changed", json.dumps(d)[:200])
    a = tool("follow_chord_track", {"tracks": want})
    bn, kn = notes(bass), notes(keys)
    report(a.get("verified") and a["undo_steps"] == 2 and [bar(bn, b)[0] for b in (40, 41, 42)] == ["C2", "A2", "F2"]
           and bar(kn, 41) == ["A2", "C3", "E3"] and bar(kn, 42) == ["A3", "C4", "F3"],
           "follow_chord_track: the bass follows the roots, the keys the chords (Cubase transposed the notes)",
           json.dumps(a)[:300])
    report(followers() == [(bass, "root_notes", None), (keys, "chords", None)], "get_chords_and_keys lists the tracks that follow",
           str(followers()))
    c = tool("write_chords", {"mode": "replace", "from": 41, "to": 42, "chords": [{"pos": 41, "chord": "D"}]})
    report(bar(notes(bass), 41)[0].startswith("D"), "a chord change moves a following track's notes", str(bar(notes(bass), 41)))
    tool("undo", {"steps": c["undo_steps"]})
    report(notes(bass) == bn, "undo of the chord change moves the notes back", str(bar(notes(bass), 41)))
    s_ = tool("follow_chord_track", {"tracks": [{"track": bass, "mode": "chords"}]})
    report(s_.get("verified") and s_["undo_steps"] == 0 and bar(notes(bass), 41) != bar(bn, 41),
           "follow_chord_track switches between modes without an undo step", str(bar(notes(bass), 41)))
    for r in s_["recovery"]["restore"]:
        tool(r["tool"], r["arguments"])
    report(notes(bass) == bn, "switching back (the recovery) gives exactly the notes of before", str(bar(notes(bass), 41)))
    v = tool("follow_chord_track", {"tracks": [{"track": keys, "mode": "single_voice", "voice": "bass"}]})
    report(v.get("verified") and v["tracks"][0].get("restarted") and v["undo_steps"] == 1 and set(bar(notes(keys), 41)) == {"A1"},
           "single voice (bass) gives the roots; to a voicing mode the track starts again (an undo step)", str(bar(notes(keys), 41)))
    for r in v["recovery"].get("before_undo", []):
        tool(r["tool"], r["arguments"])
    tool("undo", {"steps": v["recovery"]["undo_steps"]})
    for r in v["recovery"]["after_undo"]:
        tool(r["tool"], r["arguments"])
    report(notes(keys) == kn and (keys, "chords", None) in followers(), "undo and the recovery give exactly the notes and the mode of before",
           str(bar(notes(keys), 41)))
    part = tool("get_notes", {"track": keys})["parts"][0]["id"]
    bad, msg = tool_error("create_variations", {"track": keys, "part": part, "variations": [{"kind": "revoice"}]})
    report(bad and "follows the chord track" in msg, "revoice refuses a track that follows the chord track", msg[:140])
    for bad_args, wantmsg in (({"tracks": [{"track": keys, "mode": "chords", "voice": "alto"}]}, "only for mode single_voice"),
                              ({"tracks": [{"track": keys, "mode": "single_voice"}]}, "needs a voice"),
                              ({"tracks": [{"track": keys, "mode": "drums"}]}, "arguments.tracks[0].mode must be one of"),
                              ({"tracks": [{"track": keys, "mode": "off"}, {"track": keys, "mode": "chords"}]}, "given twice")):
        bad, msg = tool_error("follow_chord_track", bad_args)
        report(bad and wantmsg in msg, "follow_chord_track refuses: " + wantmsg, msg[:100])
    for r in a["recovery"].get("before_undo", []):
        tool(r["tool"], r["arguments"])
    tool("undo", {"steps": a["recovery"]["undo_steps"]})
    for r in a["recovery"]["after_undo"]:
        tool(r["tool"], r["arguments"])
    report(notes(bass) == b0 and notes(keys) == k0 and not followers(),
           "undo and the recovery take it all back: the notes as written, no track follows", str(followers()))
    cs = tool("begin_changes", {"name": "LiveTest follow"})["change_set"]
    tool("follow_chord_track", {"tracks": [{"track": keys, "mode": "chords"}]})
    tool("follow_chord_track", {"tracks": [{"track": keys, "mode": "single_voice", "voice": "bass"}]})
    tool("end_changes")
    rv = tool("revert_changes", {"change_set": cs, "confirm": True})
    report(rv.get("complete") and notes(keys) == k0 and not followers(),
           "revert_changes takes back following and a restart: the notes as written, no track follows",
           str(bar(notes(keys), 41)) + " " + str(followers()))
    # a track that starts following and is switched off again in the same set (the bass of a rhythm section):
    # reverting the switch-off must not set the mode back before the start's undo, or that undo is refused
    cs = tool("begin_changes", {"name": "LiveTest follow and off"})["change_set"]
    tool("follow_chord_track", {"tracks": [{"track": bass, "mode": "root_notes"}]})
    tool("follow_chord_track", {"tracks": [{"track": bass, "mode": "off"}]})
    tool("end_changes")
    rv = tool("revert_changes", {"change_set": cs, "confirm": True})
    report(rv.get("complete") and notes(bass) == b0 and not followers(),
           "revert_changes takes back following and switching off: the notes as written, no track follows",
           json.dumps(rv.get("plan"))[:300] + " " + str(followers()))
    # A note added after enabling follow invalidates its scale reference.
    guard = tool("begin_changes", {"name": "Follow all-track preflight"})["change_set"]
    tool("follow_chord_track", {"tracks": [{"track": keys, "mode": "chords"}]})
    tool("write_notes", {"track": keys, "start": 40, "notes": [{"pitch": 76, "start": 0.25, "length": 0.5}]})
    tool("end_changes")
    state = (followers(), notes(bass), notes(keys))
    bad, reason = tool_error("follow_chord_track", {"tracks": [{"track": bass, "mode": "root_notes"},
                                                               {"track": keys, "mode": "scales"}]})
    report(bad and "reference" in reason and state == (followers(), notes(bass), notes(keys)),
           "invalid second follow reference leaves first track unchanged", reason)
    preview = tool("revert_changes", {"change_set": guard})
    reverted_guard = tool("revert_changes", {"change_set": guard, "plan_id": preview["plan_id"], "confirm": True})
    report(reverted_guard.get("complete") and not followers() and notes(keys) == k0, "follow preflight fixture restored")
    scale_results = []
    for modes in (["scales"], ["chords", "scales"]):
        cs = tool("begin_changes", {"name": "Scale path"})["change_set"]
        for mode in modes:
            change = tool("follow_chord_track", {"tracks": [{"track": keys, "mode": mode}]})
            report(change["tracks"][0]["notes_changed"] <= len(k0), "count a replaced note only once")
        scale_results.append(notes(keys))
        tool("end_changes")
        plan = tool("revert_changes", {"change_set": cs})
        restored = tool("revert_changes", {"change_set": cs, "plan_id": plan["plan_id"], "confirm": True})
        report(restored["complete"] and notes(keys) == k0 and not followers(), "restore original pitches after scale switch")
    report(scale_results[0] == scale_results[1], "scales must be independent of preceding chords mode")
    tool("undo", {"steps": steps})


def scenario_articulations(A, test_key_map, XS):
    edition = tool("cubase_status").get("cubase", {}).get("edition")
    if edition in ("artist", "elements", "ai", "le"):  # Expression Maps are Pro only: the tools refuse, naming why
        name = {"artist": "Artist", "elements": "Elements", "ai": "AI", "le": "LE"}[edition]
        for t, args in (("get_expression_maps", {}), ("set_expression_map", {"track": A, "from_instrument": True}),
                        ("delete_expression_map", {"map": "x"}), ("get_articulations", {"track": A}),
                        ("set_articulations", {"track": A, "directions": []})):
            bad, msg = tool_error(t, args)
            report(bad and f"Cubase {name}" in msg and "nothing was changed" in msg.lower(),
                   f"{t} refused in Cubase {name}, the edition named", msg[:160])
        f = next((x for x in tool("diagnostics").get("features", []) if x.get("id") == "articulations"), {})
        report(tool("cubase_status")["features"].get("articulations") == "unavailable" and
               f.get("status") == "unavailable" and f"Cubase {name}" in f.get("reason", ""),
               f"cubase_status: Expression Maps unavailable in Cubase {name}", json.dumps(f)[:200])
        return
    if TEST_INSTRUMENT:
        return test_key_map()
    lst = tool("list_presets", {"kind": "instrument", "query": "Large Strings VX", "limit": 5})
    vx = [p for p in lst.get("presets", []) if p.get("name") == "Large Strings VX"]
    if not vx:
        skip("articulations", "HALion Sonic's Large Strings VX is not installed: skipped")
        return
    tool("add_track", {"type": "instrument", "name": XS})
    created.append(XS)
    tool("load_preset", {"track": XS, "preset": vx[0]["preset"]})
    w = tool("write_notes", {"track": XS, "start": 50, "notes": [{"pitch": 60 + i, "start": i, "length": 1} for i in range(4)]})
    ids = w["note_ids"]
    maps0 = [m["name"] for m in tool("get_expression_maps")["maps"]]
    bad, msg = tool_error("get_articulations", {"track": XS})
    report(bad and "no expression map" in msg, "get_articulations refuses a track without a map", msg[:80])
    m = tool("set_expression_map", {"track": XS, "from_instrument": True, "map": XS + " Map"})
    kinds = {a["name"]: a["kind"] for a in m.get("articulations", [])}
    report(m.get("verified") and m.get("created") == XS + " Map" and kinds.get("Tremolo") == "attribute" and kinds.get("Legato") == "direction",
           "set_expression_map from_instrument: a map with the instrument's articulations, assigned", json.dumps(m)[:200])
    name = m["created"]
    bad, msg = tool_error("delete_expression_map", {"map": name})
    report(bad and "in use" in msg, "delete_expression_map refuses a map in use", msg[:80])
    for args, want in (({"notes": [{"note": ids[0], "articulations": ["Legato"]}]}, "is a direction"),
                       ({"directions": [{"pos": 50, "articulation": "Tremolo"}]}, "is an attribute"),
                       ({"notes": [{"note": ids[0], "articulations": ["Pizzicato-nope"]}]}, "has no articulation"),
                       ({"directions": [{"pos": 90, "articulation": "Legato"}]}, "in no part")):
        bad, msg = tool_error("set_articulations", dict(args, track=XS))
        report(bad and want in msg, "set_articulations refuses: " + want, msg[:90])
    report(tool("get_articulations", {"track": XS}) .get("notes") == [], "nothing changed by the refused calls")
    r = tool("set_articulations", {"track": XS, "notes": [{"note": ids[1], "articulations": ["tremolo"]}],
                                   "directions": [{"pos": "50.1.1.0", "articulation": "nat."}, {"pos": "50.3.1.0", "articulation": "Legato"}]})
    g = tool("get_articulations", {"track": XS})
    report(r.get("undo_steps") == 1 and [(n["note"], n["articulations"]) for n in g["notes"]] == [(ids[1], ["Tremolo"])]
           and [(d["pos"], d["articulation"]) for d in g["directions"]] == [("50.1.1.0", "Naturale (nat.)"), ("50.3.1.0", "Legato")],
           "set_articulations: an attribute on a note, two directions, one undo step", json.dumps(g)[:220])
    request = {"track": XS, "part": w["part_id"], "lock": {"downbeats": False},
               "variations": [{"kind": "dynamics", "amount": 0.8, "seed": 4}]}
    proposal = tool("create_variations", request)
    applied = tool("create_variations", dict(request, revision=proposal["revision"], apply=proposal["candidates"][0]["id"]))
    report(applied.get("verified") and not applied.get("note_ids_changed") and
           tool("get_articulations", {"track": XS}) == g, "variation preserves note attributes and directions")
    if applied.get("undo_steps"):
        tool("undo", {"steps": applied["undo_steps"]})
    legato = [d["id"] for d in g["directions"] if d["articulation"] == "Legato"]
    r2 = tool("set_articulations", {"track": XS, "notes": [{"note": ids[1], "articulations": []}, {"note": ids[3], "articulations": ["Tremolo"]}],
                                    "remove_directions": legato})
    g2 = tool("get_articulations", {"track": XS})
    report(r2.get("removed") == 2 and [n["note"] for n in g2["notes"]] == [ids[3]] and len(g2["directions"]) == 1,
           "set_articulations moves an attribute and removes a direction", json.dumps(g2)[:200])
    tool("undo", {"steps": 1})
    report(tool("get_articulations", {"track": XS}) == g, "undo brings the articulations back")
    tool("undo", {"steps": 1})
    g0 = tool("get_articulations", {"track": XS})
    report(g0["notes"] == [] and g0["directions"] == [], "undo takes the articulations away", json.dumps(g0)[:120])
    cs = tool("begin_changes", {"name": "LiveTest articulations"})["change_set"]
    tool("set_expression_map", {"track": XS, "map": None})
    tool("set_expression_map", {"track": XS, "from_instrument": True})
    tool("set_articulations", {"track": XS, "notes": [{"note": ids[2], "articulations": ["Tremolo"]}]})
    tool("end_changes")
    rv = tool("revert_changes", {"change_set": cs, "confirm": True})
    now = tool("get_expression_maps")
    mine = [t["map"] for t in now["tracks"] if t["track"] == XS]
    report(rv.get("complete") and mine == [name] and sorted(x["name"] for x in now["maps"]) == sorted(maps0 + [name])
           and tool("get_articulations", {"track": XS})["notes"] == [],
           "revert_changes: the track's map again, the new map deleted, no articulations", json.dumps(now["tracks"])[:160])
    # Verify the binding across edits, independent of the instrument sound.
    tool("set_expression_map", {"track": XS, "map": name})
    long_ = tool("write_notes", {"track": XS, "start": 60, "notes": [{"pitch": 60, "start": 0, "length": 8, "velocity": 100}]})
    tool("set_articulations", {"track": XS, "notes": [{"note": long_["note_ids"][0], "articulations": ["Tremolo"]}]})
    changed = tool("humanize_notes", {"track": XS, "from": 60, "to": 62, "length_pct": 12,
                                      "timing_ms": 0, "velocity": 0, "seed": 42})
    arts = tool("get_articulations", {"track": XS, "from": 60, "to": 62})
    report(changed["changed"] == 1 and [n["articulations"] for n in arts["notes"]] == [["Tremolo"]],
           "length-only humanization keeps Tremolo")
    tool("undo")
    tool("undo", {"steps": 1 + long_.get("undo_steps", 1)})
    rec = m["recovery"]["restore"]
    for c in rec:
        tool(c["tool"], c["arguments"])
    now = tool("get_expression_maps")
    report([t["map"] for t in now["tracks"] if t["track"] == XS] == [None] and sorted(x["name"] for x in now["maps"]) == sorted(maps0),
           "the recovery of from_instrument: no map on the track, the map deleted", json.dumps(now)[:160])


def scenario_edition_limits(A):
    cub = tool("cubase_status").get("cubase", {})
    edition, lim = cub.get("edition"), cub.get("limits", {})
    want = {"elements": (8, 8, 48, 16), "ai": (4, 4, 32, 8), "le": (4, 4, 16, 8), "artist": (16, 8, None, 32)}.get(
        edition, (16, 8, None, None))
    got = (lim.get("insert_slots"), lim.get("sends"), lim.get("tracks", {}).get("audio"), lim.get("tracks", {}).get("group"))
    report(got == want, f"cubase_status gives the limits of Cubase {edition}", json.dumps(lim))
    name = {"artist": "Artist", "elements": "Elements", "ai": "AI", "le": "LE"}.get(edition)
    if name and want[0] < 16:
        bad, msg = tool_error("set_insert", {"track": A, "slot": want[0] + 1, "plugin": "StereoDelay"})
        report(bad and f"Cubase {name} has {want[0]} insert slots" in msg, f"insert slot {want[0] + 1} refused in Cubase {name}", msg[:160])
        report(len(tool("get_inserts", {"track": A}).get("inserts", [])) <= want[0], f"get_inserts lists at most {want[0]} slots")
    if name and want[1] < 8:
        bad, msg = tool_error("set_send", {"track": A, "slot": want[1] + 1, "on": False})
        report(bad and f"Cubase {name} has {want[1]} sends" in msg, f"send {want[1] + 1} refused in Cubase {name}", msg[:160])


def scenario_arranger():
    def arr_tracks():
        return [t for t in tool("project_overview").get("tracks", []) if t.get("type") == "arranger"]
    def names():
        return [(x["name"], x["from"], x["to"]) for x in tool("get_arranger")["sections"]]
    had = bool(arr_tracks())
    before = names()
    if any(n.startswith(PREFIX) for n, _, _ in before):
        report(False, "arranger: no sections of an earlier run", str(before))
        return
    secs = [{"name": PREFIX + "Verse", "from": 30, "to": 34}, {"name": PREFIX + "Chorus", "from": 34, "to": 38},
            {"name": PREFIX + "Bridge", "from": 38, "to": 40}]
    d = tool("write_arranger", {"add": secs, "dry_run": True})
    report(d.get("dry_run") and len(d["add"]) == 3 and names() == before, "write_arranger dry run: plan, nothing written", json.dumps(d)[:160])
    w = tool("write_arranger", {"add": secs})
    report(w.get("verified") is True and bool(w.get("arranger_track_created")) == (not had) and len(arr_tracks()) == 1,
           "write_arranger: native arranger events" + ("" if had else ", arranger track created"), json.dumps(w)[:200])
    got = [x for x in names() if x[0].startswith(PREFIX)]
    report(got == [(PREFIX + "Verse", "30.1.1.0", "34.1.1.0"), (PREFIX + "Chorus", "34.1.1.0", "38.1.1.0"), (PREFIX + "Bridge", "38.1.1.0", "40.1.1.0")],
           "get_arranger reads the sections back", str(got))
    bad, msg = tool_error("write_arranger", {"add": [{"name": "X", "from": 33, "to": 35}]})
    report(bad and "overlaps" in msg and len(names()) == len(before) + 3, "write_arranger refuses an overlapping section", msg[:90])
    chorus = [x["id"] for x in tool("get_arranger")["sections"] if x["name"] == PREFIX + "Chorus"]
    x = tool("write_arranger", {"delete": chorus})
    report([r["name"] for r in x["deleted"]] == [PREFIX + "Chorus"] and PREFIX + "Chorus" not in [n for n, _, _ in names()],
           "write_arranger deletes a section")
    tool("undo", {"steps": 1})
    report(PREFIX + "Chorus" in [n for n, _, _ in names()], "undo brings the section back")
    tool("undo", {"steps": w["undo_steps"]})
    report(names() == before and bool(arr_tracks()) == had, "undo removes the sections" + ("" if had else " and the arranger track"))
    # cycle markers as sections
    tool("write_markers", {"add": [{"name": PREFIX + "Intro", "pos": 30, "end": 32}, {"name": PREFIX + "Hook", "pos": 32, "end": 36}]})
    m = tool("write_arranger", {"from_markers": True})
    report([(a["name"], a["from"], a["to"]) for a in m["added"]] == [(PREFIX + "Intro", "30.1.1.0", "32.1.1.0"), (PREFIX + "Hook", "32.1.1.0", "36.1.1.0")]
           and m.get("verified"), "write_arranger from_markers: cycle markers become native sections", str(m.get("added")))
    tool("undo", {"steps": m["undo_steps"]})
    report(names() == before, "undo removes the sections made from markers")
    tool("write_markers", {"delete": [x["id"] for x in tool("get_markers")["markers"] if x["name"] in (PREFIX + "Intro", PREFIX + "Hook")]})


def scenario_arranger_chains():
    def state():
        g = tool("get_arranger")
        return ([(c["name"], c["active"], [(e["name"], e["repeats"]) for e in c["entries"]]) for c in g.get("chains", [])],
                g.get("arranger_mode"), g.get("active_chain"))
    w = tool("write_arranger", {"add": [{"name": PREFIX + "V", "from": 30, "to": 32}, {"name": PREFIX + "C", "from": 32, "to": 34}]})
    before = state()
    g0 = tool("get_arranger")
    if "chains_error" in g0:
        report(False, "get_arranger reads the chains", g0["chains_error"])
        tool("undo", {"steps": w["undo_steps"]})
        return
    ch, V, C = PREFIX + "Chain", PREFIX + "V", PREFIX + "C"
    d = tool("write_arranger_chain", {"chain": ch, "entries": [C, {"section": V, "repeats": 2}], "dry_run": True})
    report(d.get("dry_run") and d.get("would_create") and state() == before, "write_arranger_chain dry run: plan, nothing written", json.dumps(d)[:160])
    steps = 0
    a = tool("write_arranger_chain", {"chain": ch, "entries": [C, {"section": V, "repeats": 2}]})
    steps += a["undo_steps"]
    got = [(e["name"], e["repeats"]) for e in a["chain"]["entries"]]
    report(a.get("verified") and a.get("created") and got == [(C, 1), (V, 2)] and state()[2] == before[2],
           "write_arranger_chain builds a chain (sections, repeats); the active chain stays", json.dumps(a)[:220])
    b = tool("write_arranger_chain", {"chain": ch, "entries": [V, C, C]})
    steps += b["undo_steps"]
    report(b.get("verified") and [(e["name"], e["repeats"]) for e in b["chain"]["entries"]] == [(V, 1), (C, 2)] and b.get("merged") == [C],
           "write_arranger_chain replaces the entries; a section twice in a row is one entry with repeats", json.dumps(b)[:220])
    c = tool("write_arranger_chain", {"chain": ch, "activate": True, "arranger_mode": True})
    steps += c["undo_steps"]
    report(c.get("verified") and c["active_chain"] == ch and c["arranger_mode"] is True and
           c.get("recovery", {}).get("after_undo", [{}])[0].get("arguments") == {"arranger_mode": before[1]},
           "write_arranger_chain switches the active chain and arranger mode (recovery restores the mode)", json.dumps(c)[:260])
    cur74 = tool("get_events", {"types": ["render.finished"]}, client="cubase-mcp live test (watching)").get("cursor")
    r = tool("export_mix", {"arranger_chain": ""})
    ev74 = tool("get_events", {"cursor": cur74, "types": ["render.finished"]}, client="cubase-mcp live test (watching)").get("events", [])
    report(len(ev74) == 1 and ev74[0].get("file") == r.get("file") and os.path.exists(ev74[0].get("file", "")),
           "render.finished names the chain file that stays, not the deleted linear render (#74)", json.dumps(ev74)[:200])
    tl = [(x["name"], x["pass"]) for x in r.get("timeline", [])]
    report(tl == [(V, 1), (C, 1), (C, 2)] and abs(r["length_s"] - r["timeline"][-1]["to_s"]) < 0.01 and os.path.exists(r["file"]),
           "export_mix arranger_chain renders the chain in play order with repeats", json.dumps(r)[:240])
    # issue #74: the chain file has its own revision and record, so it previews in the open project; the second C
    # (pass 2) is addressable on its own and maps to C's project seconds again
    tlx = r.get("timeline", [])
    report(r.get("revision", "").startswith("rv_") and [x.get("occurrence") for x in tlx] == [1, 1, 2] and
           [x.get("segment") for x in tlx] == [1, 2, 3] and tlx[1]["source_from_s"] == tlx[2]["source_from_s"] and
           os.path.exists(r["file"] + ".json"), "export_mix arranger_chain: revision, record and segments with occurrences (#74)", json.dumps(tlx)[:240])
    pv = tool("preview_audio", {"file": r["file"], "revision": r.get("revision"), "kind": "audio", "segment": 3, "length_s": 1, "media": True})
    segs = pv.get("excerpt", {}).get("segments", [])
    report(pv.get("media", {}).get("sent") is True and pv.get("media", {}).get("type") == "audio" and segs and segs[0]["segment"] == 3 and
           segs[0]["occurrence"] == 2 and abs(segs[0]["project_from_s"] - tlx[2]["source_from_s"]) < 0.01,
           "preview_audio plays the second occurrence of a chain render in the open project (#74)", json.dumps(pv)[:300])
    e = tool("write_arranger_chain", {"chain": ch + "2", "copy_from": ch})
    steps += e["undo_steps"]
    f = tool("write_arranger_chain", {"chain": ch + "2", "rename": ch + "3"})
    steps += f["undo_steps"]
    report(e.get("verified") and f.get("verified") and [(x["name"], x["repeats"]) for x in f["chain"]["entries"]] == [(V, 1), (C, 2)],
           "write_arranger_chain copies and renames a chain", json.dumps(f)[:200])
    g = tool("write_arranger_chain", {"chain": ch + "3", "delete": True})
    steps += g["undo_steps"]
    report(g.get("verified") and ch + "3" not in [n for n, _, _ in state()[0]], "write_arranger_chain deletes a chain")
    for bad_args, want in (({"chain": ch, "entries": ["nope"]}, "no arranger section"),
                           ({"chain": ch, "entries": [{"section": V, "repeats": 0}]}, "repeats"),
                           ({"chain": ch, "rename": before[0][0][0]}, "exists already")):
        bad, msg = tool_error("write_arranger_chain", bad_args)
        report(bad and want in msg, "write_arranger_chain refuses: " + want, msg[:100])
    tool("undo", {"steps": steps})
    tool("write_arranger_chain", {"arranger_mode": before[1]})
    report(state() == before, "undo restores the chains and the active chain; the mode is restored", str(state())[:200])
    tool("undo", {"steps": w["undo_steps"]})
    # one change set that creates the arranger track and switches a chain with arranger mode on: its revert is
    # complete (the mode's restore runs after the undo has removed the track)
    if not tool("get_arranger").get("track", True):
        cs = tool("begin_changes", {"name": PREFIX + "chain set"})["change_set"]
        tool("write_arranger", {"add": [{"name": PREFIX + "V", "from": 30, "to": 32}, {"name": PREFIX + "C", "from": 32, "to": 34}]})
        tool("write_arranger_chain", {"chain": ch + "R", "entries": [PREFIX + "V", PREFIX + "C"], "activate": True, "arranger_mode": True})
        tool("end_changes")
        tool("revert_changes", {"change_set": cs})
        r = tool("revert_changes", {"change_set": cs, "confirm": True})
        report(r.get("complete") is True and not tool("get_arranger").get("track", False),
               "revert of a set that created the arranger track and a chain in arranger mode is complete", json.dumps(r)[:300])


def scenario_variations(VR):
    tool("add_track", {"type": "midi", "name": VR})
    created.append(VR)
    # the demo chorus keys (Am F C G, whole-bar chords at 85) over 4 bars from bar 21, and a modulation CC
    chords = [[57, 60, 64], [53, 57, 60], [60, 64, 67], [55, 59, 62]]
    tool("write_notes", {"track": VR, "start": 21, "notes": [{"pitch": p, "start": b * 4, "length": 4, "velocity": 85}
                                                            for b in range(4) for p in chords[b]]})
    tool("write_controllers", {"track": VR, "start": 21, "events": [{"type": "cc", "controller": 1, "start": 6, "value": 77}]})
    notes_before = tool("get_notes", {"track": VR})
    ctl_before = tool("get_controllers", {"track": VR})["events"]
    ask = {"track": VR, "from": 21, "to": 25, "lock": {"downbeats": False},
           "variations": [{"kind": "original"}, {"kind": "anticipate", "amount": 1, "seed": 4},
                          {"kind": "sparse", "amount": 0.5, "seed": 4}, {"kind": "dynamics", "amount": 0.6, "seed": 4}]}
    v1 = tool("create_variations", ask)
    v2 = tool("create_variations", ask)
    ids = [c["id"] for c in v1["candidates"]]
    report(v1.get("edits") == 0 and tool("get_notes", {"track": VR}) == notes_before, "create_variations: a proposal changes nothing",
           str(v1.get("edits")))
    report(ids == [c["id"] for c in v2["candidates"]] and v1["revision"] == v2["revision"], "create_variations: repeatable ids", str(ids))
    ant = v1["candidates"][1]
    report(ant["diff"]["notes"]["moved"] == 9 and ant["diff"]["onsets"]["added_count"] == 3,
           "create_variations: anticipate moves the three chord changes", json.dumps(ant["diff"])[:300])
    dyn = v1["candidates"][3]
    report(ids[0] in dyn.get("rhythm_identical_to", []) and dyn.get("intent", "").startswith("dynamics"),
           "create_variations: dynamics is rhythmically identical to the original, as asked", json.dumps(dyn.get("rhythm_identical_to")))
    locked = tool("create_variations", dict(ask, lock={"downbeats": True}))
    report(locked["candidates"][1]["diff"]["notes"]["moved"] == 0 and len(locked["source"]["locked_notes"]) == 12,
           "create_variations: downbeats locked, nothing anticipated", json.dumps(locked["candidates"][1].get("remarks")))
    bad, why = tool_error("create_variations", dict(ask, register={"low": "C4", "high": "C2"}))
    report(bad and "cannot be met" in why, "create_variations: impossible constraints refused", why[:120])
    bad, why = tool_error("create_variations", {"track": VR, "part": "prt_stale0000", "variations": [{"kind": "original"}]})
    report(bad and "prt_stale0000" in why, "create_variations: a stale part id is refused, by name", why[:120])
    bad, why = tool_error("create_variations", dict(ask, variations=[{"kind": "notes", "notes": [{"pitch": 60, "start": 40}]}],
                                                   apply="var_000000000000", revision=v1["revision"]))
    report(bad and "does not produce" in why, "create_variations: an unknown candidate is refused", why[:120])
    a = tool("create_variations", dict(ask, apply=ant["id"], revision=v1["revision"]))
    after = tool("get_notes", {"track": VR})["parts"][0]["notes"]
    report(a.get("applied") == ant["id"] and sorted(n["pos"] for n in after)[3:6] == ["21.4.3.0"] * 3,
           "create_variations apply: the chord changes start an eighth earlier", str(sorted({n["pos"] for n in after})))
    report(tool("get_controllers", {"track": VR})["events"] == ctl_before, "create_variations apply: controllers unchanged")
    bad, why = tool_error("create_variations", dict(ask, apply=ant["id"], revision=v1["revision"]))
    report(bad and "changed since" in why, "create_variations: a stale revision is refused", why[:120])
    tool("undo", {"steps": a.get("undo_steps", 1)})
    report(tool("get_notes", {"track": VR}) ["parts"][0]["notes"] == notes_before["parts"][0]["notes"], "create_variations apply: one undo step takes it back")
    tool("write_notes", {"track": VR, "start": 30, "notes": [{"pitch": 60}]})
    bad, why = tool_error("create_variations", {"track": VR})
    report(bad and "2 MIDI parts" in why, "create_variations: two parts without a part id are ambiguous", why[:120])


def scenario_takes(RV):
    tool("add_track", {"type": "instrument", "name": RV})
    created.append(RV)
    tool("set_instrument", {"track": RV, "plugin": SYNTH})
    # bars 41-44: C and Am voiced low and muddy, C E G A over C (C6 or Am7/C), G; the top line and bass as played
    chords = [[36, 40, 43, 48, 76], [33, 36, 40, 45, 76], [48, 64, 67, 69, 72], [31, 35, 38, 43, 74]]
    tool("write_notes", {"track": RV, "start": 41, "notes": [{"pitch": p, "start": b * 4, "length": 4, "velocity": 80 + k}
                                                            for b in range(4) for k, p in enumerate(chords[b])]})
    tool("write_controllers", {"track": RV, "start": 41, "events": [{"type": "cc", "controller": 64, "start": 7, "value": 127},
                                                                   {"type": "cc", "controller": 64, "start": 8.5, "value": 0}]})
    before = tool("get_notes", {"track": RV})["parts"][0]["notes"]
    ctl_before = tool("get_controllers", {"track": RV})["events"]
    base = [{"kind": "original", "label": "A"}, {"kind": "revoice", "label": "R", "harmony": "part"},
            {"kind": "revoice", "label": "R7", "harmony": "part", "voicing": "open", "chords": [{"chord": "Am7/C", "from": 43, "to": 44}]}]
    ask = {"track": RV, "from": 41, "to": 45, "variations": base}
    v = tool("create_variations", ask)
    c = {x["label"]: x for x in v["candidates"]}
    bpm = tool("project_summary")["tempo"]
    report(v["source"].get("tempo_bpm") and (bpm["count"] > 1 or abs(v["source"]["tempo_bpm"] - bpm["items"][0]["bpm"]) < 0.5),
           "create_variations: the source says the tempo it was read at", str(v["source"].get("tempo_bpm")))
    report(v.get("edits") == 0 and tool("get_notes", {"track": RV})["parts"][0]["notes"] == before and "harmony" in v,
           "revoice: a proposal changes nothing and says where its harmony came from", json.dumps(v.get("harmony"))[:300])
    r = c["R"]
    tops = {}
    for n in r["notes"]:
        tops.setdefault(n["start"], []).append(n["pitch"])
    outer = all(max(tops[b * 4]) == max(chords[b]) and min(tops[b * 4]) == min(chords[b]) for b in range(4))
    report(r["usable"] and outer and r["detail"]["voices_moved"] > 0, "revoice: inner voices moved, top line and bass exactly as played",
           json.dumps(r["detail"])[:400])
    amb = r["detail"]["bars"][2]["chords"][0]
    report("readings" in amb and "unchanged" in amb, "revoice: C E G A over C is ambiguous and stays as played until a reading is chosen",
           json.dumps(amb))
    chosen = c["R7"]["detail"]["bars"][2]["chords"][0]
    report(chosen.get("source") == "chosen" and chosen.get("chord") == "Am7/C", "revoice: a chosen reading revoices that bar", json.dumps(chosen))
    if v["harmony"].get("chord_track"):  # only when the project has a chord track here: shows how its events decode
        print("INFO revoice: chord track events", json.dumps(v["harmony"])[:400])
    bad, why = tool_error("create_variations", dict(ask, variations=[{"kind": "revoice", "chords": [{"chord": "Hmaj", "from": 41}]}]))
    report(bad and "not a chord name" in why, "revoice: an unreadable chord name is refused", why[:120])
    narrow = tool("create_variations", dict(ask, variations=[{"kind": "revoice", "harmony": "part", "range": {"low": "C5", "high": "D5"}}]))
    report(narrow["candidates"][0]["detail"]["unsatisfied"] >= 1, "revoice: an impossible range leaves chords as played and says so",
           json.dumps(narrow["candidates"][0]["detail"]["bars"][0])[:200])

    # previews: each candidate written, rendered through the track's instrument, undone
    p = tool("create_variations", dict(ask, preview=[r["id"], c["A"]["id"]], revision=v["revision"]), timeout=600)
    pv = p["previews"]
    report(len(pv) == 2 and pv[0].get("restored") == "undo" and pv[0].get("sounding_as_proposed") is True and os.path.exists(pv[0].get("file", "")),
           "preview: the revoiced take was written, rendered and undone", json.dumps(pv[0])[:300])
    report(pv[0].get("peak_db") is not None, "preview: the take sounds through the track's instrument", str(pv[0].get("peak_db")))
    pa = tool("preview_audio", {"file": pv[0]["file"], "revision": pv[0].get("revision", ""), "length_s": 1})
    report(pa.get("revision") == pv[0].get("revision") and pv[0].get("revision"), "preview: the render carries a revision preview_audio pins",
           str(pv[0].get("revision")))
    report(pv[1].get("written") is False and pv[1].get("file"), "preview: the original is rendered without writing", json.dumps(pv[1])[:200])
    report(p.get("recovery", {}).get("kind") == "unchanged" and p.get("all_restored") and p.get("history_steps_left") == 0 and
           "change_set" in p and p["change_set"] is None and p.get("project") and p.get("revision") == v["revision"],
           "preview: recorded as no change (change_set null), nothing left in Cubase's history; project and revision named",
           json.dumps({k: p.get(k) for k in ("recovery", "change_set", "project", "revision")}))
    after = tool("get_notes", {"track": RV})["parts"][0]["notes"]
    report([(n["pitch"], n["pos"], n["length"], n["velocity"]) for n in after] == [(n["pitch"], n["pos"], n["length"], n["velocity"]) for n in before]
           and tool("get_controllers", {"track": RV})["events"] == ctl_before, "preview: the part and its controllers are as before")
    v2 = tool("create_variations", ask)
    report(v2["revision"] == v["revision"], "preview: the revision is the same after the previews (the part is unchanged)")
    bad, why = tool_error("create_variations", dict(ask, preview=[r["id"]], apply=r["id"], revision=v["revision"]))
    report(bad and "not both" in why, "preview and apply together are refused", why[:100])

    # combine: A with every second bar from R (the chords start on beat 1 and last the bar, so a part of a bar would
    # hold no note start of R), and refusals before anything is made
    comb = base + [{"kind": "combine", "label": "K", "base": "A", "ranges": [{"take": "R", "every_bars": 2, "bar": 2, "beat": 1, "beats": 4}]},
                   {"kind": "combine", "label": "X", "base": "A", "ranges": [{"take": "R", "from": 41, "to": 43}, {"take": "R7", "from": 42, "to": 44}]}]
    k = tool("create_variations", dict(ask, variations=comb))
    kc = {x["label"]: x for x in k["candidates"]}
    kd = kc["K"]["detail"]
    report(kc["K"]["usable"] and [b["bar"] for b in kd["bars_from_other_takes"]] == ["42.1.1.0", "44.1.1.0"] and len(kd["joins"]) >= 2,
           "combine: bars 42 and 44 come from R, the joins are listed", json.dumps(kd)[:500])
    report(any("pedal" in f for j in kd["joins"] for f in j.get("check", [])), "combine: the sustain pedal held across a join is flagged",
           json.dumps(kd["joins"])[:300])
    report(not kc["X"]["usable"] and "overlap" in " ".join(kc["X"]["refused"]), "combine: overlapping ranges are refused before anything is made",
           json.dumps(kc["X"].get("refused")))
    a = tool("create_variations", dict(ask, variations=comb, apply=kc["K"]["id"], revision=k["revision"]))
    report(a.get("verified") is True and tool("get_controllers", {"track": RV})["events"] == ctl_before,
           "combine apply: the part holds exactly the combined take, controllers unchanged", json.dumps(a)[:200])
    bad, why = tool_error("create_variations", dict(ask, preview=[r["id"]], revision=v["revision"]))
    report(bad and "changed since" in why, "preview: refused for a part that changed since the proposal", why[:120])
    tool("undo", {"steps": a.get("undo_steps", 1)})
    report(tool("create_variations", ask)["revision"] == v["revision"], "combine apply: one undo step takes it back")


def scenario_audio_events(A):  # bar 2 carries the automation step's -12 dB: levels are measured in bar 1
    def ev():
        return [t for t in tool("project_overview")["tracks"] if t["name"] == A][0]["parts"]
    e = ev()[0]["id"]
    u = tool("update_events", {"changes": [{"id": e, "volume_db": -6}]})
    report(u["events"][0].get("volume_db") == -6.0, "update_events volume_db reads back", str(u["events"][0].get("volume_db")))
    expect_lufs("update_events volume -6 dB audible", -26, 1, 2)
    tool("undo")
    expect_lufs("undo of event volume", -20, 1, 2)
    baseline = ev()
    for bad in ("1.5bars", "-1s", -2):
        refused, reason = tool_error("update_events", {"changes": [{"id": e, "volume_db": -11, "fade_in": bad}]})
        report(refused and "fade_in" in reason and ev() == baseline, "invalid fade preserves event " + str(bad), reason)
    tool("update_events", {"changes": [{"id": e, "fade_in": "2s"}]})
    intact = ev()
    refused, _ = tool_error("edit_arrangement", {"op": "split", "ids": [e], "at": "1s"})
    report(refused and ev() == intact, "a split inside the fade cannot truncate it")
    got, _ = lufs("0s", "0.5s")
    report(got is not None and got < -30, "update_events fade_in audible (first 0.5 s quiet)", f"{got} LUFS")
    tool("undo")
    tool("update_events", {"changes": [{"id": e, "muted": True}]})
    expect_lufs("update_events muted: silent", None, 1, 2)
    tool("undo")
    expect_lufs("undo of event mute", -20, 1, 2)
    start = ev()[0]["start_s"]
    s = tool("edit_arrangement", {"op": "split", "ids": [e], "at": 2})
    right = s["split"][0]["right"]["id"]
    es = ev()
    at = [x for x in es if x["id"] == right][0]
    report(len(es) == 2 and abs(at["clip_offset_s"] - (at["start_s"] - start)) < 1e-3,
           "edit_arrangement split audio event: right part plays on from the split", str(at))
    tool("edit_arrangement", {"op": "move", "ids": [right], "to": 20})
    expect_lufs("split audio event moved: audible at its new place", -20, 20, 21)
    expect_lufs("... and gone from bar 2", None, 2, 3)
    tool("undo", {"steps": 2})
    c = tool("edit_arrangement", {"op": "copy", "ids": [e], "to": 20})
    expect_lufs("edit_arrangement copy audio event: audible at the copy", -20, 20, 21)
    tool("undo", {"steps": c.get("undo_steps", 1)})
    report(len(ev()) == 1, "undo restores the audio event")
    O = PREFIX + "OtherAudio"
    tool("add_track", {"type": "audio", "name": O})
    m = tool("edit_arrangement", {"op": "move", "ids": [e], "track": O})
    there = [t for t in tool("project_overview")["tracks"] if t["name"] == O][0]["parts"]
    report(not ev() and [p["id"] for p in there] == [m["moved"][0]["id"]] and m["undo_steps"] == 1, "edit_arrangement move audio event onto another track", json.dumps(m)[:200])
    r = tool("analyze_audio", {"from": 1, "to": 2, "timeline": "none", "tracks": [O]})
    got = None if r.get("silent") else r["loudness"]["integrated_lufs"]
    report(got is not None and abs(got + 20) < 0.7, "... audible on that track", f"{got} LUFS")
    tool("undo")
    report(len(ev()) == 1, "undo of the move: the audio event is back on its track")
    e = ev()[0]["id"]
    x = tool_error("edit_arrangement", {"op": "copy", "ids": [e], "track": 1})
    report(x[0] and "audio track" in x[1], "an audio event goes only onto an audio track", x[1][:100])
    tool("update_track", {"track": O, "delete": True})
    # trim: the sine runs bars 1-9 (16 s at 120 bpm); a later start cuts bar 1 off, the audio stays in place
    end0 = ev()[0]["end_s"]
    t = tool("update_events", {"changes": [{"id": e, "start": 2}]})["events"][0]
    report(t["start"] == "2.1.1.0" and abs(t["clip_offset_s"] - 2.0) < 1e-3 and abs(t["end_s"] - end0) < 1e-3,
           "update_events start trims the event (end stays)",
           f"{t['start']} offset {t['clip_offset_s']}")
    left, right = shared_lufs((1, 2), (3, 4))
    check_lufs("trimmed start: bar 1 silent", None, left)
    check_lufs("... the rest still in place", -20, right)
    t = tool("update_events", {"changes": [{"id": e, "start": 1}]})["events"][0]
    report(t["start"] == "1.1.1.0" and abs(t["clip_offset_s"]) < 1e-3, "update_events start back: the cut audio returns", str(t["clip_offset_s"]))
    expect_lufs("bar 1 audible again", -20, 1, 2)
    try:
        tool("update_events", {"changes": [{"id": e, "start": "-1s"}]})
        report(False, "update_events refuses a start before the audio")
    except ToolError as x:
        report("cannot start before 1.1.1.0" in str(x), "update_events refuses a start before the audio", str(x)[:100])
    t = tool("update_events", {"changes": [{"id": e, "end": 2}]})["events"][0]
    report(t["end"] == "2.1.1.0", "update_events end trims the event", t["end"])
    expect_lufs("trimmed end: bar 3 silent", None, 3, 4)
    tool("undo", {"steps": 3})
    t = ev()[0]
    report(t["start"] == "1.1.1.0" and t["end"] == "9.1.1.0" and abs(t["clip_offset_s"]) < 1e-3, "undo of the trims", f"{t['start']}-{t['end']}")
    # pitch: transpose / fine-tune as in the info line (real-time, the length stays)
    hz = tone_hz(tool("export_mix", {"from": 1, "to": 2})["file"])
    t = tool("update_events", {"changes": [{"id": e, "transpose": 12}]})["events"][0]
    hz12 = tone_hz(tool("export_mix", {"from": 1, "to": 2})["file"])
    report(t.get("transpose") == 12 and abs(hz12 - 2 * hz) < 5 and t["end"] == "9.1.1.0",
           "update_events transpose +12: an octave up, same length", f"{hz:.1f} -> {hz12:.1f} Hz, {t.get('end')}")
    t = tool("update_events", {"changes": [{"id": e, "fine_tune": -50}]})["events"][0]
    hzf = tone_hz(tool("export_mix", {"from": 1, "to": 2})["file"])
    want = hz * 2 ** ((1200 - 50) / 1200)
    report(t.get("transpose") == 12 and t.get("fine_tune") == -50 and abs(hzf - want) < 5,
           "update_events fine_tune -50 keeps the transpose", f"{hzf:.1f} Hz (want {want:.1f})")
    tool("undo", {"steps": 2})
    t = ev()[0]
    report(t.get("transpose") == 0 and t.get("fine_tune") == 0, "undo of the pitch changes", f"{t.get('transpose')} {t.get('fine_tune')}")
    # time stretch: twice as long, same pitch; the trimmed start (clip offset) scales with it
    tool("update_events", {"changes": [{"id": e, "start": 2}]})
    t = tool("update_events", {"changes": [{"id": e, "stretch": 2}]})["events"][0]
    hzs = tone_hz(tool("export_mix", {"from": 12, "to": 13})["file"])
    report(t.get("stretch") == 2.0 and t["start"] == "2.1.1.0" and t["end"] == "16.1.1.0" and abs(t["clip_offset_s"] - 4.0) < 1e-3
           and abs(hzs - hz) < 5, "update_events stretch 2: twice as long, same pitch",
           f"{t['start']}-{t['end']} offset {t['clip_offset_s']}, {hzs:.1f} Hz (want {hz:.1f})")
    expect_lufs("stretched: audible near its new end", -20, 15, 16)
    t = tool("update_events", {"changes": [{"id": e, "stretch": 0.5}]})["events"][0]
    report(t["end"] == "5.3.1.0" and abs(t["clip_offset_s"] - 1.0) < 1e-3, "update_events stretch 0.5 (relative to the original audio)",
           f"{t['end']} offset {t['clip_offset_s']}")
    tool("undo", {"steps": 3})
    t = ev()[0]
    report(t.get("stretch") == 1.0 and t["start"] == "1.1.1.0" and t["end"] == "9.1.1.0", "undo of the stretch", f"{t.get('stretch')} {t['start']}-{t['end']}")


def scenario_tempo(T):
    tool("set_time_signature", {"at": 5, "numerator": 7, "denominator": 8})
    tool("set_time_signature", {"at": 9, "numerator": 3, "denominator": 4})
    tool("set_tempo", {"at": 9, "bpm": 165, "ramp": True})
    tool("set_tempo", {"at": 5, "until": 7, "bpm": 100})
    try:
        def convert(unit, items):
            request = {"unit": unit, "items": items}
            if unit == "samples":
                request["sample_rate"] = 48000
            return tool("map_project_time", request)["items"]
        bad, reason = tool_error("map_project_time", {"unit": "position", "items": [6], "sample_rate": 48000})
        report(bad and "sample_rate" in reason, "map_project_time refuses sample_rate for a position", reason[:120])
        bars7 = convert("position", [6, 7, 8])
        for unit in ("beats", "seconds", "samples", "position"):
            items = [round(x["seconds"] * 48000) if unit == "samples" else x["pos" if unit == "position" else unit] for x in bars7]
            report([v.get("pos") for v in convert(unit, items)] == ["6.1.1.0", "7.1.1.0", "8.1.1.0"],
                   "7/8 bar boundaries on a broken tempo ramp round-trip via " + unit)
    finally:
        tool("undo", {"steps": 4})
    tempo_track = tool("add_track", {"type": "midi", "name": T})["id"]
    created.append(tempo_track)
    tool("write_notes", {"track": T, "start": 5, "notes": [{"pitch": 60, "start": 0}, {"pitch": 62, "start": 4}]})

    def bars():  # where Cubase puts the part and its notes (musical positions follow the tempo map)
        ps = tool("get_notes", {"track": T})["parts"]
        return [(p["start"], p["end"], [n["pos"] for n in p["notes"]]) for p in ps]

    before = bars()
    bpm = tool("project_overview")["tempo"][0]["bpm"]
    tool("set_tempo", {"at": 9, "bpm": 180, "ramp": True})
    def times():
        return [x["seconds"] for x in tool("map_project_time", {"unit": "position", "items": [3, 5, 7, 9]})["items"]]
    old = times()
    section = tool("set_tempo", {"at": 5, "until": 7, "bpm": 100})
    now = times()
    resume = next(x["bpm"] for x in section["tempo"] if x["at"] == "7.1.1.0")
    report(abs(resume - (bpm + .75 * (180 - bpm))) < .01 and abs(old[0] - now[0]) < .0001
           and abs(old[1] - now[1]) < .001 and abs((old[3]-old[2]) - (now[3]-now[2])) < .001,
           "tempo step preserves incoming and outgoing ramp segments", str(section))
    tool("undo", {"steps": 2})
    r = tool("set_tempo", {"bpm": bpm / 2, "at": 5, "until": 9})
    report([x["at"] for x in r.get("tempo", [])] == ["1.1.1.0", "5.1.1.0", "9.1.1.0"]
           and [x["bpm"] for x in r["tempo"]] == [bpm, bpm / 2, bpm], "set_tempo section: tempo list", str(r.get("tempo")))
    report(bars() == before, "set_tempo: part and notes keep their bars", f"{bars()} (before {before})")
    a = tool("analyze_audio", {"from": 5, "to": 6, "timeline": "none"})
    report(abs(a.get("length_s", 0) - 2 * 240 / bpm) < 0.01, "set_tempo: bar 5 lasts twice as long", str(a.get("length_s")))
    tool("undo")
    report(len(tool("project_overview")["tempo"]) == 1 and bars() == before, "undo of set_tempo")
    g = tool("set_time_signature", {"at": 3, "numerator": 3, "denominator": 4})
    report(g.get("time_signature", [])[-1:] == [{"bar": 3, "signature": "3/4"}], "set_time_signature 3/4 at bar 3",
           str(g.get("time_signature")))
    a = tool("analyze_audio", {"from": 3, "to": 4, "timeline": "none"})
    report(abs(a.get("length_s", 0) - 3 * 60 / bpm) < 0.01, "3/4 bar lasts three beats", str(a.get("length_s")))
    mp = tool("map_project_time", {"items": [3, 4, "4.3.1.0"], "unit": "position"})["items"]
    report(abs(mp[1]["seconds"] - mp[0]["seconds"] - 3 * 60 / bpm) < 1e-4 and mp[2]["beats"] == 8 + 3 + 2 and mp[2]["pos"] == "4.3.1.0",
           "map_project_time: the 3/4 bar is three beats long, positions round-trip", json.dumps(mp))
    tool("undo")
    report(len(tool("project_overview")["time_signature"]) == 1, "undo of set_time_signature")
    # a ramp: Cubase moves the parts (kept in PPQ) by its own conversion; ours must find them at their bars, and
    # Cubase's seconds must be those of a tempo linear over the beats (bpm to bpm/2 over 16 beats)
    tool("write_notes", {"track": T, "start": 3, "length": 4, "notes": [{"pitch": 64}]})
    before = bars()
    r = tool("set_tempo", {"bpm": bpm / 2, "at": 5, "ramp": True})
    report([x.get("ramp", False) for x in r.get("tempo", [])] == [False, True], "set_tempo ramp: the tempo list shows the ramp", str(r.get("tempo")))
    report(bars() == before, "ramp: parts and notes keep their bars in our conversion", f"{bars()} (before {before})")
    secs = sorted(q["start_s"] for t in tool("project_overview")["tracks"] if t["name"] == T for q in t["parts"])
    import math
    want = [-1920 / bpm * math.log(0.75), -1920 / bpm * math.log(0.5)]  # bar 3 (beat 8) and bar 5 (beat 16)
    report(len(secs) == 2 and all(abs(x - w) < 0.002 for x, w in zip(secs, want)),
           "ramp: Cubase's own seconds are a tempo linear over the beats", f"{secs} (want {[round(w, 3) for w in want]}, a jump would give {[480 / bpm, 960 / bpm]})")
    # issue #78: one batch against the same map Cubase plays: its own seconds of bars 3 and 5, a round trip at the
    # boundaries and inside the ramp, a note inside the ramp, and nothing changed by it
    sets78 = tool("list_changes", {"limit": 1})["total"]
    mp = tool("map_project_time", {"items": [{"start": 3, "end": 5}], "unit": "position", "relative_to": 3})
    pair = mp["items"][0]
    report(len(secs) == 2 and abs(pair["start"]["seconds"] - secs[0]) < 0.002 and abs(pair["end"]["seconds"] - secs[1]) < 0.002
           and pair["length_beats"] == 8 and pair["start"]["beats_after"] == 0 and mp["time_map"]["ramps"] == 1,
           "map_project_time: bars 3 and 5 at Cubase's own seconds across the ramp", json.dumps(pair))
    back = tool("map_project_time", {"items": secs})["items"]
    report([x["pos"] for x in back] == ["3.1.1.0", "5.1.1.0"], "map_project_time: Cubase's seconds map back to bars 3 and 5", json.dumps(back))
    inside = tool("map_project_time", {"items": [2, 9.25, 13.5], "unit": "beats"})["items"]
    again = tool("map_project_time", {"items": [x["seconds"] for x in inside]})["items"]
    report(roundtrip(inside, again, [2, 9.25, 13.5]),
           "map_project_time: beats inside the ramp round-trip within a tick", json.dumps([x["beats"] for x in again]))
    clip = tool("map_project_time", {"items": [0, 44100], "unit": "samples", "sample_rate": 44100, "origin": 3})["items"]
    report(abs(clip[0]["seconds"] - secs[0]) < 0.002 and clip[0]["pos"] == "3.1.1.0" and clip[1]["seconds"] > clip[0]["seconds"],
           "map_project_time: samples of a clip that starts at bar 3", json.dumps(clip))
    report(tool("list_changes", {"limit": 1})["total"] == sets78, "map_project_time: no change set, no edit")
    tool("undo")
    report(len(tool("project_overview")["tempo"]) == 1, "undo of the ramp")
    # Cubase can route this MIDI track to an existing instrument. The note
    # at bar 3 would then sound in the tail of the later mix-minus tests.
    tool("update_track", {"track": tempo_track, "delete": True})
    created.remove(tempo_track)


def scenario_cursor():
    before = tool("locators")
    tool("locators", {"left": 3, "right": 7})
    r = tool("transport", {"action": "locate", "at": "9.3.1.0"})
    report(r.get("position") == "9.3.1.0", "transport locate", str(r.get("position")))
    r = tool("transport", {"action": "position"})
    report(r.get("position") == "9.3.1.0", "transport position reads the cursor", str(r.get("position")))
    l = tool("locators")
    report((l["left"], l["right"]) == ("3.1.1.0", "7.1.1.0"), "locate leaves the locators alone", f"{l['left']}-{l['right']}")
    tool("transport", {"action": "locate", "at": 1})
    if before["right_s"] > before["left_s"]:
        tool("locators", {"left": before["left"], "right": before["right"]})


def scenario_presets(K):
    tool("add_track", {"type": "instrument", "name": K})
    created.append(K)
    presets_found = instrument_presets(1)
    if not presets_found:
        return skip("presets", "no compatible fixture preset")
    p = presets_found[0]
    if TEST_INSTRUMENT:
        lst = tool("list_presets", {"kind": "instrument", "plugin": SYNTH, "limit": 50})
        report({x["name"] for x in test_key_presets()} <= {x["name"] for x in lst.get("presets", [])},
               "list_presets discovers all three local instrument presets", str(lst.get("total")))
    r = tool("load_preset", {"track": K, "preset": p["preset"]})
    ins = tool("get_inserts", {"track": K})
    report(r.get("loaded") is True and str(ins.get("instrument") or "").startswith(p["plugin"].split(" ")[0]),
           "load_preset instrument", f"{p['plugin']} / {p['name']} -> {ins.get('instrument')}")
    tool("write_notes", {"track": K, "start": 1, "notes": [{"pitch": 60, "start": 0, "length": 8, "velocity": 100}]})
    got = None
    for _ in range(10):  # the sound's samples may still be loading
        level = tool("analyze_audio", {"from": 1, "to": 3, "tracks": [K]})
        got = level["loudness"]["integrated_lufs"] if not level["silent"] else None
        if got is not None:
            break
        time.sleep(2)
    report(got is not None, "the preset's sound is audible", f"{got} LUFS")
    tool("undo")  # the notes
    effects = factory_presets("effect", [], 1, plugin="Compressor")
    if not effects:
        return skip("presets", "no effect fixture")
    f = effects[0]
    r = tool("load_preset", {"track": K, "preset": f["preset"]})
    report(r.get("slot") == 1 and [i["plugin"] for i in r.get("inserts", [])] == [f["plugin"]],
           "load_preset effect into the first free slot", str(r.get("inserts")))
    r = tool("load_preset", {"track": K, "preset": f["preset"], "slot": 3})
    report([(i["slot"], i["plugin"]) for i in r.get("inserts", [])] == [(1, f["plugin"]), (3, f["plugin"])],
           "load_preset effect into slot 3", str(r.get("inserts")))
    before = tool("get_inserts", {"track": K})
    bad, msg = tool_error("load_preset", {"track": K, "preset": "/nonexistent/x.vstpreset"})
    report(bad and re.search(r"not found|does not exist|missing|cannot (open|read)|preset file|no such file|outside|preset folder", msg, re.I) is not None
           and tool("get_inserts", {"track": K}) == before, "missing preset refused without mutation", msg[:200])
    for slot in (1, 3):
        tool("set_insert", {"track": K, "slot": slot, "plugin": None, "discard": True})
    report(tool("get_inserts", {"track": K}).get("inserts") == [], "inserts removed again")


def scenario_sound_audition():
    lst = {"presets": instrument_presets(3)}
    if len(lst["presets"]) < 3:
        return skip("sound audition", "three fixture presets required")
    S = PREFIX + "Phrase"
    tool("add_track", {"type": "instrument", "name": S})
    created.append(S)
    tool("load_preset", {"track": S, "preset": lst["presets"][0]["preset"]})
    # a preset of a plug-in Cubase does not offer is refused before Cubase can block on its error dialog
    missing = None
    if TEST_INSTRUMENT or os.name == "nt" or tool("cubase_status").get("debug_tools"):
        mp = missing_plugin_preset()
        deadline = time.monotonic() + 40  # list_presets keeps its list of preset files for 30 s
        while True:
            missing = next((p for p in tool("list_presets", {"kind": "instrument", "query": "LiveTest Missing Synth"})["presets"]
                            if os.path.normcase(p["preset"]) == os.path.normcase(mp)), None)
            if missing or time.monotonic() >= deadline:
                break
            time.sleep(1)
        report(missing is not None and missing["plugin"] == "Nonexistent Test Synth",
               "list_presets: a preset file of a plug-in that is not installed is listed with its plug-in", json.dumps(missing))
    else:
        skip("load_preset", "the refusal of a missing plug-in's preset needs debug mode (CUBASE_MCP_DEBUG=1): not tested")
    if missing:
        bad, why = tool_error("load_preset", {"track": S, "preset": missing["preset"]})
        report(bad and "does not offer" in why, "load_preset refuses a preset of a plug-in that is not installed", why[:150])
        if os.name == "nt":
            forward = missing["preset"].replace("\\", "/")
            bad, why = tool_error("load_preset", {"track": S, "preset": forward})
            report(bad and "does not offer" in why, "load_preset also refuses the forward-slash path", why[:150])
    has_lyrics = any(x["id"] == "lyrics" and x["status"] != "unavailable" for x in tool("diagnostics")["features"])
    tool("write_notes", {"track": S, "start": 41, "notes": [{"pitch": p, "start": i, "length": 1, "velocity": 90,
                                                            **({"lyric": "test"} if has_lyrics else {})}
                                                           for i, p in enumerate([60, 64, 67, 72])] +
                                                          [{"pitch": 48, "start": 4, "length": 1}]})  # on 'to': not the phrase
    tool("write_controllers", {"track": S, "start": 41, "events": [{"type": "cc", "controller": 64, "start": 0, "value": 127},
                                                                 {"type": "cc", "controller": 64, "start": 3.5, "value": 0}]})
    # Verify the actual phrase, including samples that finish loading asynchronously.
    deadline = time.monotonic() + 15
    while tool("analyze_audio", {"tracks": [S], "from": 41, "to": 42, "timeline": "none"})["silent"]:
        if time.monotonic() >= deadline:
            raise RuntimeError("audition source still silent after 15 s")
        time.sleep(.25)
    before_tracks = {t["id"] for t in tool("project_overview")["tracks"]}
    before_inst = tool("get_inserts", {"track": S}).get("instrument")
    picks = [p["preset"] for p in lst["presets"][1:3]] + ["/nonexistent/x.vstpreset"]
    r = tool("audition_sounds", {"track": S, "from": 41, "to": 42, "presets": picks, "wait_s": 30}, timeout=900)
    c = r.get("candidates", [])
    ready = [x for x in c if x.get("status") == "ready"]
    report(len(ready) == 2 and c[2].get("status") == "unavailable", "audition_sounds: two ready, the missing preset unavailable",
           json.dumps([(x.get("name"), x.get("status")) for x in c]))
    lv = [x["solo"].get("matched_lufs") for x in ready]
    src = (r.get("source") or {}).get("integrated_lufs")
    report(src is not None and all(v is not None and abs(v - src) < 1.0 for v in lv),
           "audition_sounds: solo phrases matched to the source's level", f"{src} {lv}")
    report(all(x.get("in_context", {}).get("source_muted") for x in ready), "audition_sounds: in context the source was muted")
    report(r["phrase"]["controller_events"] == 2, "audition_sounds: the sustain pedal was copied")
    report(r["phrase"].get("notes") == 4, "audition_sounds: the phrase is [from, to): a note on 'to' is not copied", json.dumps(r["phrase"])[:200])
    sf = ready[0].get("solo", {}).get("file") if ready else None
    if sf:
        ons = tool("preview_audio", {"file": sf, "length_s": 1}).get("summary", {}).get("onsets_s", [])
        report(bool(ons) and ons[0] < 0.2, "audition_sounds: the note on 'from' sounds in the solo render", str(ons[:3]))
    report(tool("get_inserts", {"track": S}).get("instrument") == before_inst and
           not next((ch for ch in tool("get_mixer")["channels"] if ch["track"] == S), {}).get("mute"),
           "audition_sounds: the source instrument untouched and unmuted again")
    # a user edit on one preview keeps it; finishing with keep removes only the other unedited one
    edited = ready[1]["track_id"]
    tool("write_notes", {"track": edited, "start": 41, "notes": [{"pitch": 48, "start": 0.5, "length": 0.5}]})
    f = tool("audition_sounds", {"audition": r["audition"], "keep": ready[0]["track_id"]})
    now = {t["id"] for t in tool("project_overview")["tracks"]}
    report(ready[0]["track_id"] in now and edited in now and len(f.get("removed", [])) == 0 and f.get("kept_because_edited"),
           "audition_sounds finish: the kept and the edited preview stay", json.dumps(f)[:300])
    for tid in (ready[0]["track_id"], edited):
        tool("update_track", {"track": tid, "delete": True})
    report({t["id"] for t in tool("project_overview")["tracks"]} == before_tracks, "audition_sounds: no preview left over")
    auto = tool("audition_sounds", {"track": S, "from": 41, "to": 42, "presets": picks[:1], "context": False}, timeout=600)
    tid = auto["candidates"][0]["track_id"]
    if has_lyrics:
        words = [n.get("lyric") for p in tool("get_notes", {"track": tid})["parts"] for n in p["notes"]]
        report(words == ["test"] * 4, "preview copies lyrics", str(words))
    tool("write_automation", {"track": tid, "param": "pan", "read": False, "points": [{"pos": 41, "value": -35}]})
    end = tool("audition_sounds", {"audition": auto["audition"]})
    report([x["track_id"] for x in end.get("kept_because_edited", [])] == [tid], "automation alone protects a preview")
    if tid in {t["id"] for t in tool("project_overview")["tracks"]}:
        tool("update_track", {"track": tid, "delete": True})
    # a phrase the piano cannot play (far below its keys): it loads and sounds on a probe note, so "silent", not
    # "loading"; finishing without keeping removes the unedited preview (#55)
    tool("write_notes", {"track": S, "start": 43, "notes": [{"pitch": 2, "start": 0, "length": 1, "velocity": 90}]})
    r2 = tool("audition_sounds", {"track": S, "from": 43, "to": 44, "presets": [lst["presets"][1]["preset"]], "wait_s": 6}, timeout=600)
    c2 = (r2.get("candidates") or [{}])[0]
    if c2.get("status") == "ready":  # some presets play even the lowest keys: the silent path is not reached
        skip("audition_sounds: the silent-versus-loading path was not reached (the preset plays pitch 2)",
             json.dumps({k: c2.get(k) for k in ("name", "status")}))
    else:
        report(c2.get("status") == "silent" and "sounds" in c2.get("why", ""),
               "audition_sounds: a phrase the sound does not play is 'silent' (a probe note sounds), not 'loading'", json.dumps(c2)[:250])
    f2 = tool("audition_sounds", {"audition": r2["audition"]})
    report(len(f2.get("removed", [])) == 1 and not f2.get("kept_because_edited") and
           {t["id"] for t in tool("project_overview")["tracks"]} == before_tracks,
           "audition_sounds finish: the probed, unedited preview is removed (the probe note left no edit)", json.dumps(f2)[:250])
    # a renamed preview is the user's: finishing keeps it; a preset of a plug-in Cubase lacks is unavailable
    pres = [lst["presets"][1]["preset"]] + ([missing["preset"]] if missing else [])
    r3 = tool("audition_sounds", {"track": S, "from": 41, "to": 42, "presets": pres, "wait_s": 10, "context": False}, timeout=600)
    c3 = r3.get("candidates", [])
    if missing:
        report(len(c3) == 2 and c3[1].get("status") == "unavailable" and "does not offer" in c3[1].get("why", ""),
               "audition_sounds: a preset of a plug-in that is not installed is unavailable", json.dumps(c3)[:300])
    pv3 = c3[0].get("track_id") if c3 else None
    if pv3:
        tool("update_track", {"track": pv3, "name": PREFIX + "My sound"})
        f3 = tool("audition_sounds", {"audition": r3["audition"]})
        kept3 = [k.get("track_id") for k in f3.get("kept_because_edited", [])]
        report(kept3 == [pv3] and not f3.get("removed"), "audition_sounds finish: a renamed preview is kept as the user's", json.dumps(f3)[:250])
        tool("update_track", {"track": pv3, "delete": True})
    # find_similar_sounds: the first audition render as the reference; the same preset should rank first
    ref = ready[0]["solo"]["file"]
    t0 = time.time()
    search = {"plugin": SYNTH} if TEST_INSTRUMENT else {"category": "Piano"}
    fs = tool("find_similar_sounds", {"reference": ref, **search, "limit": 4, "wait_s": 30}, timeout=900)
    cold = time.time() - t0
    ranked = fs.get("ranked", [])
    report(len(ranked) >= 2 and all("differences" in x for x in ranked), "find_similar_sounds: ranked with differences in words",
           json.dumps([(x["name"], x["distance"]) for x in ranked]))
    t0 = time.time()
    fs2 = tool("find_similar_sounds", {"reference": ref, **search, "limit": 4, "adjust": {"brightness": "darker"}}, timeout=900)
    warm = time.time() - t0
    already_cached = bool(ranked) and all(x.get("cached") for x in ranked)
    hits = fs2.get("ranked", [])
    report(bool(hits) and all(x.get("cached") for x in hits),
           "find_similar_sounds: the second search uses the cache",
           f"first {cold:.2f} s (cached: {already_cached}), second {warm:.2f} s")
    names = [x["name"] for x in hits + fs2.get("unmeasured", [])]
    report(bool(hits) and all(("duplicate_name" in x) == (names.count(x["name"]) > 1) for x in hits),
           "duplicate preset names marked")
    report({t["id"] for t in tool("project_overview")["tracks"]} == before_tracks, "find_similar_sounds: the probe tracks are gone")


def scenario_quantize_audio(Q):
    # 16 percussive hits on eighths at 120 bpm, each off the grid by -25..+30 ms
    rate, offs = 48000, [18, -12, 25, -20, 8, -15, 30, -5, 12, -22, 20, -10, 15, -18, 6, -25]
    x = [0.0] * int(rate * 4.4)
    for i, o in enumerate(offs):
        t0 = int((i * 0.25 + 0.05 + o / 1000) * rate)
        for k in range(int(0.15 * rate)):
            x[t0 + k] += 0.5 * math.exp(-k / (0.03 * rate)) * math.sin(2 * math.pi * 180 * k / rate + 0.3 * math.sin(k * 0.7))
    path = os.path.join(tmpdirs.mkdtemp(prefix="cubase-mcp-live-"), "offgrid.wav")
    with open(path, "wb") as f:
        data = b"".join(struct.pack("<h", int(max(-1, min(1, v)) * 32000)) for v in x)
        f.write(b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVE")
        f.write(b"fmt " + struct.pack("<IHHIIHH", 16, 1, 1, rate, rate * 2, 2, 16))
        f.write(b"data" + struct.pack("<I", len(data)) + data)
    tool("import_audio", {"track_name": Q, "files": [{"path": path, "pos": 21}]})
    created.append(Q)
    def events():
        return next(t["parts"] for t in tool("project_overview")["tracks"] if t["name"] == Q)

    original = events()
    for gaps in ("silent", "stretch"):
        bounded = tool("quantize_audio", {"track": Q, "from": 21, "to": 22, "grid": "1/8", "gaps": gaps})
        report(bounded["changed"] and events()[-1]["end_s"] == original[-1]["end_s"], "quantize preserves tail " + gaps)
        if bounded["changed"]:
            tool("undo", {"steps": bounded["undo_steps"]})
    fade = tool("update_events", {"changes": [{"id": events()[0]["id"], "fade_in": 2}]})
    faded = events()
    preview = tool("quantize_audio", {"track": Q, "dry_run": True})
    report(not preview["changed"] and preview["hits"] and preview.get("cannot_apply") and events() == faded,
           "timing preview reads faded events without changing them")
    refused, message = tool_error("quantize_audio", {"track": Q})
    report(refused and "fade" in message and events() == faded,
           "quantize still refuses destructive edits across authored fades")
    zero = tool("quantize_audio", {"track": Q, "strength": 0})
    report(not zero["changed"] and events() == faded, "zero strength preserves the event and fades")
    eighth = tool("quantize_audio", {"track": Q, "grid": "1/8", "dry_run": True})
    report(not eighth["changed"] and eighth["hits"] and "fade" in eighth.get("cannot_apply", "").lower()
           and events() == faded, "eighth-note preview flags the fade without edits", str(eighth)[:120])
    tool("undo", {"steps": fade["recovery"]["undo_steps"]})
    for tracks in ([], [Q]):
        result = tool("export_mix", {"from": 21, "to": 22, "format": "aiff", **({"tracks": tracks} if tracks else {})})
        report(result["format"] == "AIFF" and not tool("analyze_audio", {"file": result["file"]})["silent"], "readable AIFF export")
    before = tool("quantize_audio", {"track": Q, "grid": "1/8", "dry_run": True})
    shifts = [h["shift_ms"] for h in before["hits"]]
    report(before["onsets"] == 16 and before.get("changed") is False and min(abs(v) for v in shifts) >= 5,
           "quantize_audio dry_run finds the 16 attacks off the grid", str(shifts[:6]))
    r = tool("quantize_audio", {"track": Q, "grid": "1/8"})
    report(r.get("changed") is True and r.get("slices") == 16 and len(r.get("ids", [])) == 16
           and r.get("stretched", {}).get("slices", 0) > 0,
           "quantize_audio slices the event and stretches the slices into the gaps",
           f"{r.get('slices')} slices, stretched {r.get('stretched')}")
    # Requantizing would intersect the crossfades just created. Measure the actual attacks.
    def check_hits(limit):
        measured = tool("analyze_timing", {"track": Q, "from": "39.95s", "to": 23, "grid": "1/8"})
        slots = measured["groove"]["slots"]
        # Exactly two hits per slot: the population standard deviation equals half their distance.
        report(measured["hits"] == 16 and len(slots) == 8 and
               all(x["hits"] == 2 and abs(x["offset_ms"]) + x["spread_ticks"] * 500 / 480 <= limit for x in slots),
               "16 attacks at the expected eighths", str(slots)[:500])
    try:
        check_hits(.5)
        report(r.get("timing", {}).get("worst_ms", 9) <= .3 and r.get("undo_steps") == 1,
               "stretch correction within tolerance in one undo", str(r.get("timing")))
    finally:
        tool("undo")
    r = tool("quantize_audio", {"track": Q, "grid": "1/8", "gaps": "silent"})
    try:
        report("stretched" not in r and r["changed"], "silent gaps do not stretch slices")
        check_hits(1)
    finally:
        tool("undo")
    again = tool("quantize_audio", {"track": Q, "grid": "1/8", "dry_run": True})
    report([h["shift_ms"] for h in again["hits"]] == shifts, "undo of quantize_audio")


def scenario_edit_time(T):
    tool("add_track", {"type": "instrument", "name": T})
    created.append(T)
    tool("write_notes", {"track": T, "start": 21, "notes": [{"pitch": 60 + b, "start": b * 4, "length": 1} for b in range(8)]})

    def bars():
        return [(int(n["pos"].split(".")[0]), n["pitch"]) for p in tool("get_notes", {"track": T})["parts"] for n in p["notes"]]
    base = bars()
    tool("edit_time", {"action": "insert", "from": 23, "to": 25})
    got = bars()
    want = [(b if b < 23 else b + 2, p) for b, p in base]
    report(got == want, "edit_time insert of 2 bars at bar 23 moves the rest by 2 bars", str(got[:5]))
    tool("undo")
    tool("edit_time", {"action": "delete", "from": 23, "to": 25})
    got = bars()
    want = [(b if b < 23 else b - 2, p) for b, p in base if not 23 <= b < 25]
    report(got == want, "edit_time delete of bars 23-24 closes the gap", str(got[:5]))
    tool("undo")
    tool("edit_time", {"action": "clear", "from": 23, "to": 25})
    got = bars()
    report(got == [(b, p) for b, p in base if not 23 <= b < 25], "edit_time clear keeps the gap", str(got[:5]))
    tool("undo")
    report(bars() == base, "undo of edit_time")


def scenario_long_renders(stream_call):
    events, final = stream_call("export_mix", {"from": "0s", "to": "120s"}, token="lt-progress")
    prog = [e["progress"] for e in events]
    report(bool(prog) and all(b > a for a, b in zip(prog, prog[1:])) and 0 <= prog[0] <= prog[-1] <= 100
           and all(e.get("progressToken") == "lt-progress" and e.get("total") == 100 for e in events),
           "export_mix with a progress token: increasing progress on an SSE stream", f"{len(prog)} events, last {prog[-1:]}")
    report(isinstance(final, dict) and not final.get("result", {}).get("isError")
           and final.get("result", {}).get("structuredContent", {}).get("length_s") == 120.0,
           "the result ends the stream", json.dumps(final)[:160])
    _, plain = stream_call("export_mix", {"from": "0s", "to": "1s"})
    report(isinstance(plain, dict) and "result" in plain, "without a progress token the answer stays plain JSON")

    cache = os.path.dirname(plain["result"]["structuredContent"]["file"])

    def cancelled(what, **how):
        """closes the stream, waits for the next answer; a render that goes on would block it for a minute"""
        before = set(os.listdir(cache))
        # The late cancellation tests a progress boundary, not a 100-minute file.
        length = "1200s" if "close_at" in how else "6000s"
        events, final = stream_call("export_mix", {"from": "0s", "to": length}, token="lt-cancel", **how)
        t1 = time.time()
        tool("get_markers")
        took = time.time() - t1
        time.sleep(.5)
        left = sorted(set(os.listdir(cache)) - before)
        report(final == "closed" and bool(events) and took < 10 and not left, what,
               f"Cubase answered again {took:.1f} s after the close, left behind: {left}")
        return events

    events = cancelled("closing the stream (2026-07-28) cancels the render", close_after=3)
    report(any("%" in e.get("message", "") and e["progress"] > 0 for e in events), "the progress is read from the growing file",
           str([e.get("message") for e in events[-2:]]))
    cancelled("a render cancelled right at its start", close_after_events=1)
    late = cancelled("a render cancelled near its end", close_at=90)
    report(bool(late) and 90 <= late[-1]["progress"] < 100, "cancel before completion at >=90%",
           str([x["progress"] for x in late[-3:]]))
    _, again = stream_call("export_mix", {"from": "0s", "to": "1s"})
    report(again.get("result", {}).get("structuredContent", {}).get("length_s") == 1.0, "the next render after the cancelled ones works")

    tool("add_track", {"type": "instrument", "name": PREFIX + "Cancel"})
    created.append(PREFIX + "Cancel")
    import threading
    out = {}
    th = threading.Thread(target=lambda: out.update(r=stream_call(
        "analyze_audio", {"from": "0s", "to": "6000s", "tracks": [PREFIX + "Cancel"]}, modern=False, token=3, req_id="lt-42")))
    th.start()
    time.sleep(3)
    body = json.dumps({"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"requestId": "lt-42", "reason": "test"}})
    with urllib.request.urlopen(urllib.request.Request(URL, body.encode(), {"Content-Type": "application/json"})) as r:
        status = r.status
    th.join(30)
    solo = tool("get_mixer", {"track": PREFIX + "Cancel"})["channels"][0]["solo"]
    final = out.get("r", (None, None))[1]
    report(status == 202 and not th.is_alive() and not (isinstance(final, dict) and "result" in final) and solo is False,
           "notifications/cancelled (2025-11-25) cancels a render, no result, solo restored",
           f"status {status}, final {str(final)[:80]}, solo {solo}")


def scenario_mix_setup_interrupted(fx_with, prepare_mix_tracks, stream_call):
    S, D, R = PREFIX + "MsSrc", PREFIX + "MsDst", PREFIX + "MsVerb"
    fx_with(R, "RoomWorks")
    ids = [tool("add_track", {"type": "audio", "name": t})["id"] for t in (S, D)]
    created.extend(ids)
    prepare_mix_tracks(S, D)
    tool("set_insert", {"track": S, "slot": 1, "plugin": "Compressor"})
    tool("set_insert", {"track": S, "slot": 2, "plugin": "DeEsser"})
    tool("set_send", {"track": S, "slot": 1, "destination": R, "on": True, "volume_db": -12})
    tool("set_mixer", {"track": S, "volume_db": -3, "pan": -20})
    tool("capture_mix_setup", {"tracks": [S], "name": "LiveTest interrupted", "overwrite": True})
    args = {"recipe": "LiveTest interrupted", "mapping": [{"from": S, "to": D}]}
    n = tool("apply_mix_setup", args)["channels"][0]["summary"]["apply"]

    def mt(name, a=None):  # the same client as stream_call: its change set collects the streamed call
        return stream_call(name, a or {})[1]["result"]["structuredContent"]
    cs = mt("begin_changes", {"name": "LiveTest interrupted apply"})["change_set"]
    events, final = stream_call("apply_mix_setup", dict(args, apply=True), token="lt-ms", close_after_events=2)
    mt("end_changes")
    left = tool("apply_mix_setup", args)["channels"][0]["summary"]["apply"]
    for _ in range(50):  # the cancelled call finishes its step and is recorded after its stream closed
        rec = next((c for c in tool("list_changes", {"limit": 10})["change_sets"] if c["change_set"] == cs), {})
        if rec.get("changes"):
            break
        time.sleep(0.1)
    report(final == "closed" and events and "step 1 of" in events[0].get("message", "") and 0 < left < n and rec.get("changes", 0) >= 1,
           "apply_mix_setup interrupted between steps: progress per step, the first steps applied and recorded, the rest not run",
           json.dumps({"events": [e.get("message") for e in events], "steps": n, "left": left, "recorded": rec.get("changes")}))
    rv = tool("revert_changes", {"change_set": cs, "confirm": True})
    again = tool("apply_mix_setup", args)["channels"][0]["summary"]["apply"]
    report(rv.get("complete") and again == n and tool("get_inserts", {"track": D})["inserts"] == [],
           "the interrupted apply reverts completely: the destination is as before", json.dumps({"plan": rv.get("plan"), "left": again})[:300])
    cs2 = mt("begin_changes", {"name": "LiveTest apply, then adjusted"})["change_set"]
    done = mt("apply_mix_setup", dict(args, apply=True))
    mt("end_changes")
    tool("set_mixer", {"track": D, "volume_db": -9})  # adjusted after the apply (here by a call outside the set)
    rv2 = tool("revert_changes", {"change_set": cs2, "confirm": True})
    vol = tool("get_mixer", {"track": D})["channels"][0]["volume_db"]
    conflicts = [x for x in rv2.get("plan", []) if x.get("status") == "conflict"]
    report(done["applied"] == n and abs(vol + 9) < 0.05 and tool("get_inserts", {"track": D})["inserts"] == [] and not tool("get_sends", {"track": D})["sends"]
           and rv2.get("complete") is not True and len(conflicts) == 1 and "level, pan" in conflicts[0].get("change", ""),
           "a value adjusted after the apply is kept by its revert (a conflict), the rest is taken back",
           json.dumps({"volume_db": vol, "complete": rv2.get("complete"), "plan": [(x.get("change"), x.get("status")) for x in rv2.get("plan", [])]})[:400])
    for t in ids:
        tool("update_track", {"track": t, "delete": True})
        created.remove(t)


def scenario_preview_interrupted(stream_call):
    PV = PREFIX + "PrevStop"
    tid = tool("add_track", {"type": "instrument", "name": PV})["id"]
    created.append(tid)
    tool("set_instrument", {"track": tid, "plugin": SYNTH})
    chords = [[36, 40, 43, 48, 76], [33, 36, 40, 45, 76], [41, 45, 48, 53, 77], [31, 35, 38, 43, 74]]
    tool("write_notes", {"track": tid, "start": 41, "notes": [{"pitch": p, "start": b * 4, "length": 4, "velocity": 80}
                                                             for b in range(4) for p in chords[b]]})
    notes = lambda: [(n["pitch"], n["pos"], n["length"], n["velocity"]) for p in tool("get_notes", {"track": tid})["parts"] for n in p["notes"]]
    before = notes()
    ask = {"track": tid, "from": 41, "to": 45, "variations": [{"kind": "original", "label": "A"}, {"kind": "revoice", "label": "R", "harmony": "part"}]}
    v = tool("create_variations", ask)
    c = {x["label"]: x for x in v["candidates"]}
    events, final = stream_call("create_variations", dict(ask, preview=[c["R"]["id"]], revision=v["revision"]), token="lt-pv", close_after_events=1)
    # a render keeps Cubase's event loop running, so other calls may run during it: wait for the stopped call to
    # finish and put the part back
    t0 = time.time()
    while notes() != before and time.time() - t0 < 30:
        time.sleep(0.25)
    sets = tool("list_changes", {"limit": 5})["change_sets"]
    mine = [x for x in sets if x.get("client", "").startswith("live_test") and "variation" in x.get("name", "").lower()]
    same, rev = notes() == before, tool("create_variations", ask)["revision"]
    report(final == "closed" and events and same and rev == v["revision"]
           and not any(r.get("undo_steps", 0) for x in mine for r in x.get("records", [])),
           "preview stopped during its render: the part is as before, nothing left in Cubase's history (#50)",
           json.dumps({"events": [e.get("message") for e in events][:3], "final": str(final)[:60], "same_notes": same,
                       "revision": [rev, v["revision"]], "now": notes()[:6], "before": before[:6], "sets": mine[:1]})[:700])
    # a part that overlaps the previewed one plays too: named
    pid = tool("get_notes", {"track": tid})["parts"][0]["id"]
    over = tool("create_part", {"track": tid, "start": 37, "end": 41, "name": "Over"})["id"]
    tool("update_events", {"changes": [{"id": over, "end": 43}]})
    ask_p = {"track": tid, "part": pid, "variations": ask["variations"]}
    vp = tool("create_variations", ask_p)
    ov = tool("create_variations", dict(ask_p, preview=[vp["candidates"][0]["id"]], revision=vp["revision"]), timeout=600)
    report(over in json.dumps(ov.get("also_playing", {})), "preview: an overlapping part is named (also_playing) (#50)", json.dumps(ov.get("also_playing"))[:200])
    tool("update_events", {"changes": [{"id": pid, "muted": True}]})
    vp = tool("create_variations", ask_p)
    bad, why = tool_error("create_variations", dict(ask_p, preview=[vp["candidates"][0]["id"]], revision=vp["revision"]))
    report(bad and "muted" in why, "preview: a muted part is refused, nothing changed (#50)", why[:160])
    tool("update_track", {"track": tid, "delete": True})
    created.remove(tid)


def scenario_reference_excerpt():
    bad, why = tool_error("preview_audio", {"reference": "ref_live_unapproved_77", "kind": "audio", "length_s": .5, "media": True})
    report(bad and "unknown reference" in why.lower(), "unapproved reference rejected", why[:150])


def scenario_previews(A, raw_call):
    import base64
    r = tool("export_mix", {"from": 1, "to": 3, "tracks": [A]})
    report(str(r.get("revision", "")).startswith("rv_"), "export_mix names the render's revision", json.dumps(r)[:160])
    cur = tool("get_events", {"limit": 1})["cursor"]
    p = tool("preview_audio", {"file": r["file"], "kind": "audio", "from_bar": 2, "to_bar": 3})
    report(p["scope"] == {"tracks": [A]} and isinstance(p["bars"], list) and p["bars"][:1] and p["bars"][0]["at_s"] == 0.0 and p["bars"][0]["bar"].startswith("2.")
           and abs(p["excerpt"]["length_s"] - 2.0) < 0.01 and p["media"]["sent"] is False,
           "preview_audio: bar 2 of the stem, scope and bar lines from the render, no media unless asked", json.dumps(p)[:300])
    full = raw_call("preview_audio", {"file": r["file"], "kind": "audio", "from_bar": 2, "to_bar": 3, "media": True})
    ok = not full.get("isError") and len(full["content"]) == 2 and full["content"][1]["type"] == "audio"
    if ok:
        path = os.path.join(tmpdirs.mkdtemp(prefix="cubase-mcp-live-"), "excerpt.wav")
        open(path, "wb").write(base64.b64decode(full["content"][1]["data"]))
        hz = tone_hz(path)
        ok = abs(hz - 1000) < 20
    report(ok, "preview_audio media: true: the excerpt plays the 1 kHz sine", json.dumps(full)[:200] if not ok else f"{hz:.0f} Hz")
    img = raw_call("preview_audio", {"file": r["file"], "kind": "spectrogram", "media": True, "width": 400, "height": 128})
    report(not img.get("isError") and img["content"][1]["mimeType"] == "image/png", "preview_audio spectrogram as an image block")
    ev = tool("get_events", {"cursor": cur, "types": ["render.finished"]})
    report(ev["events"] == [], "previews of an existing render announce no render.finished", json.dumps(ev)[:200])
    tool("set_insert", {"track": A, "slot": 1, "plugin": "DJ-Eq"})
    try:
        other = tool("export_mix", {"from": 1, "to": 2, "tracks": [A]})
        report(other["file"] != r["file"] and other["revision"] != r["revision"], "every render gets its own file and revision")
    finally:
        tool("set_insert", {"track": A, "slot": 1, "plugin": None, "discard": True})


def scenario_render_variation(A, stream_call):
    tool("set_insert", {"track": A, "slot": 1, "plugin": "DJ-Eq"})
    try:
        events, final = stream_call("measure_render_variation", {"from": 1, "to": 3, "tracks": [A], "renders": 3}, token="lt-var")
        b = final.get("result", {}).get("structuredContent", {}) if isinstance(final, dict) else {}
        prog = [e["progress"] for e in events]
        report(b.get("valid") and b.get("passes") == 3 and len(b.get("renders", [])) == 3 and prog and all(y > x for x, y in zip(prog, prog[1:])),
               "measure_render_variation: 3 passes with increasing progress", json.dumps(b)[:300])
        v = b.get("variation", {})
        report("musical_consistency" not in v and len({x["file"] for x in b["renders"]}) == 3,
               "three separate non-vocal renders without vocal screening")
        base = b["baseline"]
        same = tool("analyze_audio", {"from": 1, "to": 3, "tracks": [A], "baseline": base})["variation"]
        report(same["valid"] and same["summary"]["larger_than_spread"] == [], "an unchanged render is within the spread", json.dumps(same["summary"]))
        tool("set_plugin_params", {"track": A, "slot": 1, "params": [{"name": "MidGain", "value": -6}]})
        cut = tool("analyze_audio", {"from": 1, "to": 3, "tracks": [A], "baseline": base})["variation"]
        report(cut["valid"] and cut["metrics"]["integrated_lufs"]["verdict"] == "larger_than_spread",
               "MidGain -6 dB on the 1 kHz sine is larger than the spread", json.dumps(cut["metrics"]["integrated_lufs"]))
        other = tool("analyze_audio", {"from": 1, "to": 2, "tracks": [A], "baseline": base})["variation"]
        report(other["valid"] is False and "range" in other["why"], "another range: the baseline does not apply", other.get("why", ""))
        tool("set_insert", {"track": A, "slot": 1, "bypass": True})
        byp = tool("analyze_audio", {"from": 1, "to": 3, "tracks": [A], "baseline": base})["variation"]
        report(byp["valid"] is False and "plug-ins" in byp["why"], "a bypassed insert: the baseline does not apply", byp.get("why", ""))
        listed = next((e for e in tool("measure_render_variation", {"list": True})["stored"] if e["baseline"] == base), {})
        report(listed.get("applies") is False and "plug-ins" in listed.get("why", "") and listed.get("passes") == 3,
               "list: the stored baseline no longer applies after the bypass, and says why", json.dumps(listed)[:200])
    finally:
        tool("set_insert", {"track": A, "slot": 1, "plugin": None, "discard": True})


def scenario_watch_sound(A):
    tool("set_insert", {"track": A, "slot": 1, "plugin": "DJ-Eq"})
    pin = None
    try:
        p = tool("watch_sound", {"action": "pin", "track": A, "slot": 1, "params": ["MidGain"], "from": 1, "to": 3})
        pin = p["pin"]
        report(p["plugin"]["params_watched"] >= 1 and p.get("observable"),
               "watch_sound pin: before render, watched parameters, what the host can observe", json.dumps(p)[:300])
        c = tool("watch_sound", {"action": "check", "pin": pin})
        report(c["parameters"]["count"] == 0 and c["parameters"]["settled"] is True, "check right after pin: nothing changed", json.dumps(c)[:200])
        unchanged = tool("watch_sound", {"action": "capture", "pin": pin})
        report(unchanged["before"]["file"] == p["before"]["file"] and abs(unchanged["loudness_change_lu"]) < .1,
               "unchanged capture uses the pinned render with stable level", str(unchanged["loudness_change_lu"]))
        tool("set_plugin_params", {"track": A, "slot": 1, "params": [{"name": "MidGain", "value": -6}]})  # stands in for a hand tweak
        c = tool("watch_sound", {"action": "check", "pin": pin})
        ch = c["parameters"]["changed"]
        report(c["parameters"]["count"] == 1 and ch[0]["name"] == "MidGain" and c["parameters"]["settled"] is True,
               "check: MidGain changed, in the plug-in's units, settled", json.dumps(c["parameters"])[:300])
        cap = tool("watch_sound", {"action": "capture", "pin": pin})
        report(cap["loudness_change_lu"] is not None and cap["loudness_change_lu"] < -1.5 and cap["null_test"]["identical"] is False
               and cap["before"]["file"] == p["before"]["file"], "capture: quieter, compared with the pinned render (kept)",
               json.dumps({k: cap.get(k) for k in ("loudness_change_lu", "null_test", "before", "after")})[:400])
        tool("set_insert", {"track": A, "slot": 1, "plugin": None, "discard": True})
        c = tool("watch_sound", {"action": "check", "pin": pin})
        report(c["parameters"].get("plugin_replaced") is True, "check after the plug-in was removed: said so", json.dumps(c["parameters"])[:200])
    finally:
        if pin:
            s = tool("watch_sound", {"action": "stop", "pin": pin})
            report("Nothing was reverted" in s["note"], "stop: observation ends, nothing reverted")
        tool_error("set_insert", {"track": A, "slot": 1, "plugin": None, "discard": True})


def scenario_instrument_params(A):  # issue #64: the instrument of an instrument track as a parameter source
    IP = PREFIX + "InstrParams"
    tid = tool("add_track", {"type": "instrument", "name": IP})["id"]
    created.append(tid)
    pin = None
    try:
        tool("set_instrument", {"track": tid, "plugin": SYNTH})
        tool("write_notes", {"track": tid, "start": 1, "length": 2, "notes": [{"pitch": "C3", "start": 0, "length": 6, "velocity": 100}]})
        g = tool("get_plugin_params", {"track": tid, "slot": "instrument", "filter": "cutoff"})
        report(g["slot"] == "instrument" and g["plugin"].startswith(SYNTH) and len(g["params"]) >= 1,
               f"get_plugin_params slot instrument: {SYNTH}'s cutoff is readable", json.dumps(g)[:300])
        name = g["params"][0]["name"]
        bad, e = tool_error("get_plugin_params", {"track": A, "slot": "instrument"})
        report(bad and "instrument track" in e, "slot instrument on a non-instrument track is refused", e[:150])
        p = tool("watch_sound", {"action": "pin", "track": tid, "slot": "instrument", "params": [name], "from": 1, "to": 3})
        pin = p["pin"]
        report(p["plugin"]["slot"] == "instrument" and p["plugin"]["params_watched"] >= 1, "watch_sound pins the instrument's parameters",
               json.dumps(p["plugin"])[:300])
        r = tool("set_plugin_params", {"track": tid, "slot": "instrument", "params": [{"name": name, "normalized": 0.15}]})  # a hand tweak stand-in
        report(r["recovery"]["kind"] == "restore", "set_plugin_params on the instrument has a restore", json.dumps(r["recovery"])[:200])
        c = tool("watch_sound", {"action": "check", "pin": pin})
        report(c["parameters"].get("count") == 1 and c["parameters"]["changed"][0]["name"] == name,
               "check: the instrument's cutoff change is seen", json.dumps(c["parameters"])[:300])
        cap = tool("watch_sound", {"action": "capture", "pin": pin})
        report(cap["null_test"]["identical"] is False, "capture: a closed filter sounds different", json.dumps(cap["null_test"]))
        for rc in r["recovery"]["restore"]:
            tool(rc["tool"], rc["arguments"])
        c = tool("watch_sound", {"action": "check", "pin": pin})
        report(c["parameters"].get("count") == 0 and "not_the_sound" not in c, "after the restore: no change against the pin", json.dumps(c)[:200])
        # the phrase changes: the comparison says the material changed, not only the sound (#64)
        w = tool("write_notes", {"track": tid, "start": 2, "notes": [{"pitch": "G3", "start": 0, "length": 1, "velocity": 100}]})
        c = tool("watch_sound", {"action": "check", "pin": pin})
        report(any("notes in the pinned range" in x for x in c.get("not_the_sound", {}).get("changes", [])),
               "watch_sound: a changed phrase in the range is reported as not the sound", json.dumps(c.get("not_the_sound"))[:200])
        tool("edit_notes", {"delete": w["note_ids"]})
    finally:
        if pin:
            tool("watch_sound", {"action": "stop", "pin": pin})
        tool_error("update_track", {"track": tid, "delete": True})
        if tid in created:
            created.remove(tid)


def scenario_auditions(wav):
    import audition_cleanup
    from wav_samples import left_channel
    bad, why = tool_error("audition_takes", {"action": "reveal", "audition": "aud_live_missing"})
    report(bad and "unknown audition" in why.lower(), "unknown audition cannot be revealed", why[:160])
    takes = []
    # Earlier scenarios deliberately leave automation on the main test track.
    # A fresh source makes the reference pair independent of that test order.
    track = tool("import_audio", {"track_name": PREFIX + "Audition",
                                  "files": [{"path": wav, "pos": 1}]})["track"]["id"]
    created.append(track)
    peaks = []
    try:
        for label, level in (("loud", 0), ("quiet", -6)):
            tool("set_mixer", {"track": track, "volume_db": level})
            mix = tool("export_mix", {"from": 1, "to": 3, "tracks": [track]})
            samples, _ = left_channel(mix["file"])
            peaks.append(max(map(abs, samples)))
            takes.append({"file": mix["file"], "revision": mix["revision"], "label": label})
    finally:
        tool("update_track", {"track": track, "delete": True})
        created.remove(track)
    report(min(peaks) > 1e-5 and abs(20 * math.log10(peaks[0] / peaks[1]) - 6) < .15,
           "audition source WAVs have the requested 6 dB difference", peaks)
    prepared = tool("audition_takes", {"action": "prepare", "takes": takes})
    aid = prepared["audition"]
    try:
        heard = prepared["takes"]
        report(len(heard) == 2 and all("label" not in t and "metrics" not in t for t in heard),
               "audition_takes hides labels and measurements")
        gains = sorted(t["gain_db"] for t in heard)
        report(abs(gains[0] + 6.02) < .15 and abs(gains[1]) < .01, "blind playback gain match", gains)
        tool("preview_audio", {"audition": aid, "take": 1, "kind": "audio", "length_s": .5})
        vote = tool("audition_takes", {"action": "vote", "audition": aid, "take": 1})
        bad, why = tool_error("audition_takes", {"action": "reveal", "audition": aid})
        status = tool("audition_takes", {"action": "status", "audition": aid})
        report(vote["recorded"]["take"] == 1 and bad and "after the choice" in why and not status["revealed"],
               "a client vote keeps the musician's comparison blind")
    finally:
        report(audition_cleanup.forget([aid]) == 1, "removed the blind audition")
    aid = tool("audition_takes", {"action": "prepare", "blind": False, "takes": takes})["audition"]
    try:
        vote = tool("audition_takes", {"action": "vote", "audition": aid, "take": 1})
        result = tool("audition_takes", {"action": "reveal", "audition": aid})
        chosen = next(t for t in result["takes"] if t["take"] == 1)
        report(vote["recorded"]["take"] == 1 and result["votes"][0]["revision"] == chosen["revision"]
               and sorted(t["label"] for t in result["takes"]) == ["loud", "quiet"],
               "audition_takes reveals the exact voted revision")
    finally:
        report(audition_cleanup.forget([aid]) == 1, "removed the test audition")


def scenario_isolated_sing(sing):
    start = len(created)
    try:
        sing()
    finally:
        for track in reversed(created[start:]):
            tool("update_track", {"track": track, "delete": True})
            created.remove(track)


def scenario_lyrics():
    if next((f["status"] for f in tool("diagnostics")["features"] if f["id"] == "lyrics"), "") == "unavailable":
        skip("lyrics", "lyrics are not available in this Cubase: not tested")
        return
    L = tool("add_track", {"type": "instrument", "name": PREFIX + "Lyrics"})["id"]
    created.append(L)

    def on_notes():
        return [(n["pos"], n.get("lyric")) for p in tool("get_notes", {"track": L})["parts"] for n in p["notes"]]

    def write(words, **more):
        return tool("write_notes", {"track": L, "start": 9, "length": 8, "mode": "replace",
                                    "notes": [dict({"pitch": 60, "start": i, "length": 1}, **({"lyric": w} if w else {})) for i, w in enumerate(words)], **more})
    r = write(["morn-", "ing", None, "sun"])
    four = [("9.1.1.0", "morn-"), ("9.2.1.0", "ing"), ("9.3.1.0", None), ("9.4.1.0", "sun")]
    report(r.get("lyrics") == 3 and on_notes() == four, "write_notes: lyrics are on their notes", on_notes())
    def ids_now():
        return [n["id"] for p in tool("get_notes", {"track": L})["parts"] for n in p["notes"]]

    part = next(t for t in tool("project_overview")["tracks"] if t["id"] == L)["parts"][0]
    report(part.get("controller_events", 0) == 0 and not tool("get_controllers", {"track": L})["events"],
           "lyrics do not count as controllers")
    refused, _ = tool_error("write_notes", {"track": L, "mode": "add", "start": 9,
                                             "notes": [{"start": 0, "pitch": 60, "lyric": "sun"}]})
    report(refused and on_notes() == four, "add cannot overwrite another onset's lyric")
    refused, _ = tool_error("edit_notes", {"changes": [{"id": ids_now()[0], "pos": part["end"]}]})
    report(refused and on_notes() == four, "note at the exclusive part end rejected before editing")
    params = {"track": L, "from": 9, "to": 11,
              "variations": [{"kind": "original"}, {"kind": "dynamics", "amount": 0.2}]}
    first = tool("create_variations", params)
    apply = {**params, "revision": first["revision"], "apply": first["candidates"][1]["id"]}
    write(["even-", "ing", None, "sun"])
    stale, _ = tool_error("create_variations", apply)
    report(stale and first["revision"] != tool("create_variations", params)["revision"]
           and on_notes()[0][1] == "even-", "lyric-only changes invalidate a variation")
    tool("undo")
    before = ids_now()
    result = tool("create_variations", apply)
    report(result["verified"] and ids_now() == before and on_notes() == four,
           "a dynamics variation preserves every syllable, join and note id")
    tool("undo")
    refused, _ = tool_error("edit_notes", {"changes": [{"id": ids_now()[0], "pos": four[1][0]}]})
    report(refused and on_notes() == four, "a sung collision is rejected atomically")
    tool("edit_notes", {"changes": [{"id": ids_now()[1], "move": -0.9}]})
    groove = {"track": L, "source": L, "from": 9, "to": 11, "grid": "1/4", "strength": 1}
    preview = tool("transfer_groove", {**groove, "dry_run": True})
    done = tool("transfer_groove", groove)
    report(done.get("starts_kept_for_lyrics") and preview["changed"] == done["changed"]
           and [w for _, w in on_notes()] == [w for _, w in four], "groove protects sung onsets")
    if done["changed"]:
        tool("undo")
    tool("undo")
    ids_before = ids_now()
    vel = tool("humanize_notes", {"track": L, "timing_ms": 0, "velocity": 5, "seed": 155})
    report(vel["changed"] and not vel["note_ids_changed"] and ids_before == ids_now(),
           "velocity-only edits report stable note ids")
    tool("undo")
    timed = tool("humanize_notes", {"track": L, "timing_ms": 6, "velocity": 0, "seed": 155})
    report(timed["changed"] and [w for _, w in on_notes()] == [w for _, w in four],
           "timing edits preserve syllables and joins")
    tool("undo")
    tool("edit_notes", {"changes": [{"id": ids_now()[1], "move": -0.9}]})
    snap = tool("quantize_notes", {"track": L, "grid": "1/8"})
    report(snap.get("starts_kept_for_lyrics", 0) and [w for _, w in on_notes()] == [w for _, w in four],
           "quantization does not merge syllables at a shared tick")
    if snap["changed"]:
        tool("undo")
    tool("undo")
    folder = tmpdirs.mkdtemp(prefix="cubase-mcp-lyrics-")
    path = os.path.join(folder, "syllables.mid")
    midi = tool("export_midi", {"tracks": [L], "path": path, "from": 9, "to": 10})
    with open(path, "rb") as stream:
        data = stream.read()
    report(midi["tracks"][0].get("lyrics") == 3 and b"\xff\x05\x05morn-" in data and
           b"\xff\x05\x03ing" in data and b"\xff\x05\x03sun" in data, "export_midi: syllables and hyphen", midi)
    check = tool("import_midi", {"path": path, "dry_run": True})
    report(check["file"]["tracks"][0].get("lyrics") == 3, "import_midi: preview counts lyrics", check)
    for enabled in (True, False):
        result = tool("import_midi", {"path": path, "pos": 9, "lyrics": enabled, "type": "midi"})
        try:
            dest = result["tracks"][0]
            back = [(n["pos"], n.get("lyric")) for p in tool("get_notes", {"track": dest["track_id"]})["parts"] for n in p["notes"]]
            expected = four if enabled else [(pos, None) for pos, _ in four]
            report(back == expected, f"import_midi: lyric roundtrip with lyrics={enabled}", back)
        finally:
            tool("undo", {"steps": result["recovery"]["undo_steps"]})
    # A restore-only mixer change separates two undo blocks. The second must read
    # the tempo map restored by the first, while still rejecting unrelated edits.
    snapshot = tool("project_overview")
    cs = tool("begin_changes", {"name": "tempo between undo blocks"})["change_set"]
    try:
        track = tool("import_midi", {"path": path, "type": "instrument"})["tracks"][0]["track_id"]
        tool("set_mixer", {"track": track, "volume_db": -3})
        tool("set_tempo", {"bpm": 116})
    finally:
        tool("end_changes")
    plan = tool("revert_changes", {"change_set": cs})
    undo = tool("revert_changes", {"change_set": cs, "plan_id": plan["plan_id"], "confirm": True})
    restored = tool("project_overview")
    report(undo["complete"] and restored == snapshot, "fresh tempo map between undo blocks", str(undo)[:700])
    if not undo["complete"] or restored != snapshot:
        if any(t["id"] == track for t in restored["tracks"]):
            tool("update_track", {"track": track, "delete": True})
        if restored["tempo"] != snapshot["tempo"] and len(snapshot["tempo"]) == 1:
            tool("set_tempo", {"bpm": snapshot["tempo"][0]["bpm"]})
        return
    cs = tool("begin_changes", {"name": "instrument import"})["change_set"]
    try:
        tid = tool("import_midi", {"path": path, "type": "instrument"})["tracks"][0]["track_id"]
        created.append(tid)
        tool("set_mixer", {"track": tid, "volume_db": -4})
    finally:
        tool("end_changes")
    tool("set_mixer", {"track": tid, "volume_db": -10})
    plan = tool("revert_changes", {"change_set": cs})
    report(conflict(plan, cs) and tool("get_mixer", {"track": tid})["channels"][0]["volume_db"] == -10, "protected mixer value blocks import undo")
    original_bpm = tool("project_overview")["tempo"][0]["bpm"]
    tool("set_tempo", {"bpm": 116})
    try:
        for bar in (49, 69):
            section = {"track": L, "start": bar, "mode": "replace", "length": 4,
                       "notes": [{"pitch": 64, "lyric": "one"}]}
            tool("write_notes", section)
            tool("write_notes", section)
            matches = [w for pos, w in on_notes() if pos == f"{bar}.1.1.0"]
            report(matches == ["one"], "replace at a late downbeat leaves one onset", matches)
            tool("write_notes", dict(section, notes=[]))
    finally:
        tool("set_tempo", {"bpm": original_bpm})
    ids = [n["id"] for p in tool("get_notes", {"track": L})["parts"] for n in p["notes"]]
    tool("edit_notes", {"changes": [{"id": i, "move": 1} for i in ids]})
    moved = [("9.2.1.0", "morn-"), ("9.3.1.0", "ing"), ("9.4.1.0", None), ("10.1.1.0", "sun")]
    report(on_notes() == moved, "edit_notes: lyrics move with their notes", on_notes())
    tool("undo", {"steps": 1})
    report(on_notes() == four, "undo: notes and lyrics are one step", on_notes())
    bad = tool_error("write_notes", {"track": L, "start": 9, "notes": [{"pitch": 60, "lyric": "two words"}]})[1]
    report("one syllable per note" in bad and on_notes() == four, "write_notes: two words on a note are refused", bad[:160])
    # Repeated creation and removal catches released temporary identity adapters
    # on Windows. Include UTF-8 and a string beyond the short-string buffer.
    for words in (["あ", "い", "う", "え"], ["everlastinglylong", "ing", None, "sun"]):
        change = write(words, lyric_language="ja" if words[0] == "あ" else "en")
        report([w for _, w in on_notes()] == words, "lyrics: fresh attributes survive the call", on_notes())
        tool("undo", {"steps": change["recovery"]["undo_steps"]})
        report(on_notes() == four, "lyrics: replacement undo restores every syllable", on_notes())


def scenario_review_passage():
    RV = PREFIX + "Review"
    tool("add_track", {"type": "midi", "name": RV})
    created.append(RV)
    tool("write_notes", {"track": RV, "start": 9, "notes": [{"pitch": 48, "start": b * 0.5, "length": 0.4, "velocity": 90} for b in range(16)]})
    armed = tool("review_passage", {"action": "arm", "track": RV, "from": 9, "to": 13})
    observer = tool("cubase_status")["watcher"]
    report(observer["content_snapshot_complete"] and observer["stage"] != "suspended",
           "review_passage arm: observer baseline ready before the first edit", json.dumps(observer))
    report(armed.get("armed") and len(armed["baseline"]) == 1 and armed["baseline"][0]["notes"] == 16,
           "review_passage arm: the passage's part captured by id and content", json.dumps(armed["baseline"]))
    tool("write_notes", {"track": RV, "start": 11, "notes": [{"pitch": 50, "start": 0.03, "length": 0.4}]})  # the assistant's own edit
    tool("transport", {"action": "play"})
    time.sleep(1.0)
    tool("transport", {"action": "stop"})
    r = tool("review_passage", {"action": "check", "wait_s": 4}, timeout=60)
    st = tool("review_passage", {"action": "status"})
    report(assistant_edit_ignored(r, st), "review_passage: the assistant edit becomes the baseline with zero reviews",
           json.dumps({"state": r["state"], "status": st, "check": r})[:1000])
    r2 = tool("review_passage", {"action": "check"})
    report(r2["state"] == "idle" and not r2.get("fresh_parts"), "review_passage: nothing to review twice", json.dumps(r2)[:200])
    report(tool("review_passage", {"action": "disarm"}).get("armed") is False and
           tool("review_passage", {"action": "check"}).get("armed") is False, "review_passage disarm: watching stops")
    # the ready path: a change the user made (stood in for by a debug event naming the track after a content
    # change) is reviewed; harmony comes with voicing alternatives, proposals only (#63 via #53)
    if tool("cubase_status").get("debug_tools") or tool("diagnostics").get("debug_tools"):
        tid = next(t["id"] for t in tool("project_overview")["tracks"] if t["name"] == RV)
        tool("review_passage", {"action": "arm", "track": RV, "from": 9, "to": 13, "analyses": ["harmony"], "settle_s": 0.5})
        tool("write_notes", {"track": RV, "start": 10, "notes": [{"pitch": p, "start": 0, "length": 4, "velocity": 80} for p in (40, 47, 52, 55, 60)]})
        tool("debug_event", {"name": "project.edited", "data": {"tracks": [{"id": tid, "change": "edited"}], "summary": "hand edit (test)"},
                             "origin": "user"})
        notes_before = tool("get_notes", {"track": RV})["parts"]
        r3 = tool("review_passage", {"action": "check", "wait_s": 8}, timeout=180)
        vo = r3.get("analyses", {}).get("harmony", {}).get("voicings", {})
        alts = vo.get("alternatives", []) if isinstance(vo, dict) else []
        report(r3.get("state") == "ready" and len(alts) == 2 and {a["voicing"] for a in alts} == {"close", "open"} and vo.get("revision") and
               tool("get_notes", {"track": RV})["parts"] == notes_before,
               "review_passage ready: harmony with close and open voicing alternatives, nothing written", json.dumps(r3.get("analyses"))[:400])
        tool("review_passage", {"action": "disarm"})
    else:
        skip("review_passage", "ready path not tested: it needs the debug tools (CUBASE_MCP_DEBUG=1, not on Windows)")


def scenario_delivery(A, fx_with, stream_call, await_restoration):
    import glob
    import shutil
    folder = tmpdirs.mkdtemp(prefix="cubase-mcp-delivery-")
    O = PREFIX + "DelOther"  # something is left to play without A, whichever steps ran before; it makes no sound
    tool("add_track", {"type": "instrument", "name": O})
    created.append(O)
    mixer_before = {c["id"]: (c.get("mute"), c.get("solo")) for c in tool("get_mixer")["channels"]}
    loc = lambda: {k: v for k, v in tool("locators").items() if k in ("left", "right", "cycle")}
    tool("locators", {"left": 6, "right": 7})
    loc_before = loc()
    # A is sounding and O is silent. Simultaneous exports must never share solo state.
    from concurrent.futures import ThreadPoolExecutor
    with ThreadPoolExecutor(max_workers=2) as pool:
        full = pool.submit(tool, "export_mix", {"from": 1, "to": 3})
        solo = pool.submit(tool, "export_mix", {"from": 1, "to": 3, "tracks": [O]})
        full_result, solo_result = full.result(), solo.result()
    report(not tool("analyze_audio", {"file": full_result["file"], "revision": full_result["revision"]})["silent"] and
           tool("analyze_audio", {"file": solo_result["file"], "revision": solo_result["revision"]})["silent"],
           "export_mix: concurrent full and silent solo stay isolated")
    status = tool("cubase_status")
    rate = status["project"]["sample_rate"]
    native_float = sys.platform == "darwin" and status["cubase"]["arch"] == "arm64"
    if native_float:
        report(all(x["host_sample_format"] == x["sample_format"] == "float32"
                   for x in (full_result, solo_result)), "export_mix: native IEEE float32 before any processing")
    report(rate == full_result["sample_rate"] == full_result["project_sample_rate"] and
           rate == full_result["host_sample_rate"] and full_result["resampled"] is False and
           solo_result["host_sample_rate"] == rate and solo_result["resampled"] is False,
           "export_mix: both renders native at project rate")
    sets = tool("list_changes", {"limit": 1})["total"]
    ask = {"versions": [{"name": "Full"}, {"name": "Without A", "without": [A]}, {"name": "Only A", "tracks": [A]},
                        {"name": "Full -6", "gain_db": -6}],
           "from": 1, "to": 3, "tail_s": 1, "folder": folder}
    try:
        pv = tool("export_delivery", ask)
        report(pv.get("preview") is True and not pv.get("errors") and not os.listdir(folder)
               and len(pv["versions"]) == len(ask["versions"]) and all("errors" not in v for v in pv["versions"]),
               "export_delivery: the preview resolves every version and writes nothing", json.dumps(pv["versions"])[:300])
        report(pv["versions"][2].get("track_ids") and A not in pv["versions"][1]["plays"],
               "export_delivery: track membership by id, 'without' leaves the track out", json.dumps(pv["versions"][1:3])[:300])
        r = tool("export_delivery", dict(ask, confirm=True, encode=["aac", "mp3"]), timeout=900)
        if not report(not r.get("preview") and not r.get("errors") and all("verified" in x for x in r["versions"]),
                      "export_delivery produced measured files", str(r.get("errors") or [(x["name"], x.get("problems")) for x in r["versions"]])):
            return
        v = {x["name"]: x for x in r["versions"]}
        report(v["Full"]["verified"] and v["Only A"]["verified"] and abs(v["Full"]["seconds"] - (2 * 2 + 1)) < 0.01,
               "export_delivery: versions written and verified, range plus tail", json.dumps({k: x.get("status") for k, x in v.items()}))
        report(v["Without A"]["verified"] or any("silent" in p for p in v["Without A"].get("problems", [])),
               "export_delivery: a version without the only sounding track is verified or reported silent", json.dumps(v["Without A"])[:200])
        report(abs(v["Full -6"]["integrated_lufs"] - v["Full"]["integrated_lufs"] + 6) < 0.2, "export_delivery: gain-only version 6 dB quieter",
               f'{v["Full -6"]["integrated_lufs"]} / {v["Full"]["integrated_lufs"]}')
        if native_float:
            report(all(x["host_sample_format"] == x["sample_format"] == "float32" for x in v.values()),
                   "export_delivery: native and delivered files are float32")
        frames = {x.get("frames") for x in r["versions"] if x.get("frames")}
        report(len(frames) == 1 and all(x["sample_rate"] == rate == x["host_sample_rate"] and
                                        x["resampled"] is False for x in v.values()) and
               r["alignment"]["aligned"] == all(x["verified"] for x in v.values()),
               "export_delivery: equal frames and project rate, alignment requires all versions verified", str(frames))
        for name in ("Full", "Full -6"):
            take = v[name]["preview_audio"]
            tool("preview_audio", dict(take, kind="audio", length_s=0.25))
            with open(take["file"], "rb") as cached, open(v[name]["file"], "rb") as delivered:
                report(cached.read() == delivered.read(), "export_delivery: preview matches " + name)
        aac = [p for p in v["Full"].get("previews", []) if p["codec"] == "aac"]
        report(aac and aac[0]["available"] and abs(aac[0]["delay_samples"]) <= 1 and aac[0]["length_difference_samples"] == 0,
               "export_delivery: AAC preview decoded and aligned with its WAV", json.dumps(aac)[:300])
        report(r["session"]["unchanged"] is True and {c["id"]: (c.get("mute"), c.get("solo")) for c in tool("get_mixer")["channels"]} == mixer_before
               and tool("list_changes", {"limit": 1})["total"] == sets and loc() == loc_before,
               "export_delivery: content, mutes, solos and locators as before, no change recorded", json.dumps([r["session"], loc(), loc_before]))
        report(os.path.exists(r["manifest"]) and not r["folder"].startswith(CACHE),
               "export_delivery: outside the render cache, with a manifest", r["manifest"])
        again = tool("export_delivery", ask)
        report(any("exists" in e for x in again["versions"] for e in x.get("errors", [])), "export_delivery: existing files are refused before export")
        # a shared return: A also feeds an FX channel; leaving A out leaves out what it sends there, the return stays (#66)
        RET = PREFIX + "Ret"
        fx_with(RET, "StereoDelay")
        tool("set_send", {"track": A, "slot": 5, "destination": RET, "on": True, "volume_db": 0})
        try:
            sr = tool("export_delivery", {"versions": [{"name": "Shared full"}, {"name": "Shared without A", "without": [A]}],
                                          "from": 1, "to": 3, "tail_s": 1, "folder": os.path.join(folder, "shared"), "confirm": True}, timeout=900)
            sv = {x["name"]: x for x in sr["versions"]}
            wo = sv["Shared without A"]
            report(sv["Shared full"]["verified"] and (wo.get("integrated_lufs") is None or any("silent" in p for p in wo.get("problems", []))),
                   "export_delivery: without A, A's signal through the shared return is gone too", json.dumps(wo)[:250])
        finally:
            tool("set_send", {"track": A, "slot": 5, "destination": None})
        # Capture the actual pre-cancel mixer, including the return just created.
        mixer_before = {c["id"]: (c.get("mute"), c.get("solo")) for c in tool("get_mixer")["channels"]}
        events, final = stream_call("export_delivery", dict(ask, folder=os.path.join(folder, "cancel"), confirm=True, to="900s", tail_s=0,
                                                            versions=[{"name": "One", "tracks": [A]}, {"name": "Two"}, {"name": "Three"}]),
                                    token="lt-delivery", close_at=100 / 3)
        now = await_restoration(mixer_before, os.path.join(folder, "cancel"))
        changed = {k: {"before": mixer_before.get(k), "after": now.get(k)} for k in mixer_before.keys() | now.keys() if now.get(k) != mixer_before.get(k)}
        after = loc()
        report(final == "closed" and not changed and after == loc_before,
               "export_delivery: cancelled mid-set, mutes, solos and locators as before",
               json.dumps({"stream_closed": final == "closed", "progress": events[-1:], "changed_channels": changed,
                           "locators_before": loc_before, "locators_after": after}))
        man = glob.glob(os.path.join(folder, "cancel", "*delivery.json"))
        if len(man) == 1:
            with open(man[0]) as stream:
                print("CANCELLED DELIVERY", [(v["name"], v["status"], v.get("problems")) for v in json.load(stream)["versions"]])
        report(len(man) == 1 and manifest_ok(man[0]),
               "export_delivery: the manifest lists what a cancelled set wrote", man[0] if man else "no manifest")
    finally:
        shutil.rmtree(folder, ignore_errors=True)


def scenario_contexts(A, fx_with, wav, stream_call, await_restoration):
    if not any(t["type"] in ("audio", "instrument") and t["name"] != A for t in tool("project_overview")["tracks"]):
        created.append(tool("add_track", {"type": "audio", "name": PREFIX + "ContextSilent"})["id"])
    mixer_before = {c["id"]: (c.get("mute"), c.get("solo")) for c in tool("get_mixer")["channels"]}
    loc = lambda: {k: v for k, v in tool("locators").items() if k in ("left", "right", "cycle")}  # noqa: E731
    tool("locators", {"left": 6, "right": 7})
    loc_before = loc()
    sets = tool("list_changes", {"limit": 1})["total"]
    def level(f):
        r = tool("analyze_audio", {"file": f, "timeline": "none"})
        return None if r.get("silent") else r["loudness"]["integrated_lufs"]
    ask = {"views": [{"name": "Full"}, {"name": "Only A", "tracks": [A]}, {"name": "Minus A", "without": [A]}],
           "from": 2, "to": 3, "pre_roll_s": 1, "tail_s": 0.5}
    cur = tool("get_events", {"types": ["render.finished"]}, client="cubase-mcp live test (watching)").get("cursor")
    bad, msg = tool_error("render_contexts", dict(ask, views=[{"name": "Full"}, {"name": "X", "tracks": ["No Such Track 75"]}]))
    ev = tool("get_events", {"cursor": cur, "types": ["render.finished"]}, client="cubase-mcp live test (watching)").get("events", [])
    report(bad and "nothing rendered" in msg and "No Such Track 75" in msg and not ev,
           "render_contexts: a missing track is refused before any render", msg[:200])
    r = tool("render_contexts", ask, timeout=600)
    v = {x["name"]: x for x in r["views"]}
    report(r["renders"] == 3 and r["aligned"] and all(x["status"] == "rendered" and x.get("revision") for x in r["views"]),
           "render_contexts: three views rendered, each with a revision, sample-aligned", r.get("summary", ""))
    bar_s = 2.0  # 120 bpm, 4/4
    report(abs(r["clip"]["passage_at_s"] - 1.0) < 0.01 and abs(r["clip"]["seconds"] - (bar_s + 1.5)) < 0.01,
           "render_contexts: one range with pre-roll and tail for every view", json.dumps(r["clip"]))
    only = level(v["Only A"]["file"])
    report(only is not None and abs(only + 20) <= 0.6 and v["Only A"]["track_ids"] and "solo" in v["Only A"]["route"],
           "render_contexts: the solo view plays only A (-20 LUFS)", f"{only} LUFS")
    minus = level(v["Minus A"]["file"])
    report(A not in v["Minus A"]["plays"] and v["Minus A"]["left_out"] == [A] and "complement" in v["Minus A"]["route"]
           and (minus is None or minus < (level(v["Full"]["file"]) or 0) - 0.5),
           "render_contexts: mix-minus leaves A out by soloing the rest (quieter than the full mix or silent)", f"{minus} LUFS")
    pv = tool("preview_audio", {"file": v["Only A"]["file"], "offset_s": r["clip"]["passage_at_s"], "length_s": 1})
    report(abs(pv["excerpt"]["offset_s"] - 1.0) < 0.01 and pv.get("revision") == v["Only A"]["revision"],
           "render_contexts: a view previews directly, from the passage start", json.dumps(pv.get("excerpt"))[:200])
    report(r["session"]["unchanged"] is True and loc() == loc_before and tool("list_changes", {"limit": 1})["total"] == sets
           and {c["id"]: (c.get("mute"), c.get("solo")) for c in tool("get_mixer")["channels"]} == mixer_before,
           "render_contexts: content, mutes, solos and locators as before, no change recorded", json.dumps(r["session"]))
    # a solo that was already on, and a source that was already muted: reported, left as they were
    tool("set_mixer", {"track": A, "solo": True})
    try:
        r2 = tool("render_contexts", {"views": [{"name": "Full"}], "from": 2, "to": 3}, timeout=600)
        report(any("solo is already on" in w for w in r2["views"][0].get("warnings", [])) and
               next(c for c in tool("get_mixer")["channels"] if c.get("track") == A).get("solo") is True,
               "render_contexts: a solo already on is reported and kept", json.dumps(r2["views"][0].get("warnings")))
    finally:
        tool("set_mixer", {"track": A, "solo": False})
    tool("set_mixer", {"track": A, "mute": True})
    try:
        r3 = tool("render_contexts", {"views": [{"name": "Muted A", "tracks": [A]}], "from": 2, "to": 3}, timeout=600)
        m3 = r3["views"][0]
        report(any("muted" in w for w in m3.get("warnings", [])) and
               (level(m3["file"]) is None if "file" in m3 else m3.get("status", "").startswith("silent")) and
               next(c for c in tool("get_mixer")["channels"] if c.get("track") == A).get("mute") is True,
               "render_contexts: an already muted source is reported, silent, and stays muted", json.dumps(r3["views"][0].get("warnings")))
    finally:
        tool("set_mixer", {"track": A, "mute": False})
    # a shared return: in A's solo view the return follows and carries A's send; the mix-minus keeps the rest
    RET = PREFIX + "Ret75"
    fx_with(RET, "StereoDelay")
    tool("set_send", {"track": A, "slot": 6, "destination": RET, "on": True, "volume_db": 0})
    try:
        r4 = tool("render_contexts", ask, timeout=600)
        v4 = {x["name"]: x for x in r4["views"]}
        only4, minus4 = level(v4["Only A"]["file"]), level(v4["Minus A"]["file"])
        report(only4 is not None and only4 > only + 0.5 and (minus4 is None) == (minus is None) and
               (minus4 is None or abs(minus4 - minus) < 0.5),
               "render_contexts: the shared return follows A's solo and is gone from the mix-minus", f"only {only} -> {only4}, minus {minus} -> {minus4}")
    finally:
        tool("set_send", {"track": A, "slot": 6, "destination": None})
        tool("update_track", {"track": RET, "delete": True})
        created.remove(RET)
    # a kick-triggered compressor: the key is not in A's solo view; the view says so
    K = PREFIX + "Key75"
    d = os.path.dirname(wav)
    low = os.path.join(d, "sine-100-loud-75.wav")
    sine_wav(low, freq=100.0, amp=0.5)
    tool("import_audio", {"track_name": K, "files": [{"path": low, "pos": 1}]})
    created.append(K)
    # Cubase assigns existing FX returns to new tracks, even when their sends are off.
    # This disposable key needs a free slot for the side-chain, independent of earlier groups.
    for send in tool("get_sends", {"track": K})["sends"]:
        tool("set_send", {"track": K, "slot": send["slot"], "destination": None})
    tool("set_mixer", {"track": K, "output": None})
    tool("set_insert", {"track": A, "slot": 1, "plugin": "Compressor"})
    try:
        tool("set_plugin_params", {"track": A, "slot": 1, "params": [{"index": 0, "value": "-20"}, {"index": 1, "value": "8"}, {"index": 7, "value": "Off"}]})
        tool("set_sidechain", {"track": A, "slot": 1, "sources": [K]})
        r5 = tool("render_contexts", {"views": [{"name": "Full"}, {"name": "Only A", "tracks": [A]}, {"name": "A and key", "tracks": [A, K]}],
                                      "from": 2, "to": 3}, timeout=600)
        v5 = {x["name"]: x for x in r5["views"]}
        sc = v5["Only A"].get("sidechains", [])
        report(sc and sc[0]["key_not_in_view"] == [K] and any("side-chain" in w for w in v5["Only A"].get("warnings", [])) and
               v5["A and key"].get("sidechains", [{}])[0].get("key_not_in_view") == [],
               "render_contexts: a side-chain key missing from a view is reported, present when soloed with it", json.dumps(sc))
        print(f"    observed (#75): A ducked by its key - full {level(v5['Full']['file'])}, A solo {level(v5['Only A']['file'])}, "
              f"A with key {level(v5['A and key']['file'])} LUFS")
    finally:
        tool("set_sidechain", {"track": A, "slot": 1, "active": False})
        tool("set_insert", {"track": A, "slot": 1, "plugin": None, "discard": True})
        tool("update_track", {"track": K, "delete": True})
        created.remove(K)
    # cancelled in the middle of the batch: views rendered before stay, solo, mutes and locators as before
    mixer_before = {c["id"]: (c.get("mute"), c.get("solo")) for c in tool("get_mixer")["channels"]}
    events, final = stream_call("render_contexts", {"views": [{"name": f"V{i}", "tracks": [A]} for i in range(6)], "from": 1, "to": "60s"},
                                token="lt-contexts", close_at=100 / 6)
    now = await_restoration(mixer_before)
    report(final == "closed" and now == mixer_before and loc() == loc_before,
           "render_contexts: cancelled mid-batch, mutes, solos and locators as before",
           json.dumps({"closed": final == "closed", "response": str(final)[:180], "changed": [k for k in now.keys() | mixer_before.keys() if now.get(k) != mixer_before.get(k)],
                       "locators": [loc(), loc_before], "progress": events[-1:]}))


def scenario_structure():
    ref = os.path.join(tmpdirs.mkdtemp(prefix="cubase-mcp-live-"), "reference.wav")
    sine_wav(ref, seconds=16)
    stamp = (os.path.getmtime(ref), os.path.getsize(ref))
    added = tool("write_markers", {"add": [{"name": PREFIX + " Intro", "pos": 1, "end": 5}, {"name": PREFIX + " Main", "pos": 5, "end": 9}]})
    ids = [m["id"] for m in added.get("added", [])]
    try:
        sets = tool("list_changes", {"limit": 1})["total"]
        r = tool("compare_structure", {"reference": ref, "from": 1, "to": 9}, timeout=600)
        names = [s.get("name") for s in r["project"]["sections"]]
        report(names == [PREFIX + " Intro", PREFIX + " Main"] and all(s["boundary"]["source"] == "markers" for s in r["project"]["sections"]),
               "compare_structure: the cycle markers are the project's sections", json.dumps(names))
        report([s.get("bar") for s in r["project"]["sections"]] == [1, 5] and [s.get("bars") for s in r["project"]["sections"]] == [4, 4],
               "compare_structure: project bars from the time map", json.dumps([(s.get("bar"), s.get("bars")) for s in r["project"]["sections"]]))
        report(r["project"]["tempo"]["source"] == "project" and r["reference"]["tempo"]["source"] in ("inferred", "none"),
               "compare_structure: project tempo measured, reference tempo inferred", json.dumps([r["project"]["tempo"], r["reference"]["tempo"]]))
        report(r["comparison"].get("comparable") is True and isinstance(r["comparison"].get("proposal"), list),
               "compare_structure: alignment and a read-only proposal", json.dumps(r["comparison"].get("proposal"))[:300])
        for p in r["comparison"]["proposal"]:
            if p.get("would_call"):
                report("at_risk" in p, "compare_structure: a proposed edit names the material at risk", json.dumps(p)[:300])
                break
        report(tool("list_changes", {"limit": 1})["total"] == sets and (os.path.getmtime(ref), os.path.getsize(ref)) == stamp,
               "compare_structure: no change recorded, the reference file untouched")
        bad, why = tool_error("compare_structure", {"reference": ref, "sections": [{"from": 0, "to": 4}]})
        report(bad and "file" in why, "compare_structure: 'sections' only with a file", why[:120])
    finally:
        if ids:
            tool("write_markers", {"delete": ids})


def scenario_commands():
    # Discovery only. Availability of a mixer undo command does not prove which edit it would reverse.
    commands = tool("list_commands", {"filter": "Undo", "limit": 200})["commands"]
    print("MIXER_UNDO_DISCOVERY", json.dumps([c for c in commands if "mix" in str(c).lower()]))

    position = tool("transport", {"action": "position"})
    r = tool("run_command", {"category": "Transport", "name": "Start", "check_only": True})
    report(isinstance(r.get("enabled"), bool) and tool("transport", {"action": "position"}) == position, "check_only leaves transport unchanged")
    c = tool("list_commands", {"filter": "Start"})
    report(any(x["category"] == "Transport" and x["name"] == "Start" for x in c["commands"]), "list_commands", f"{len(c.get('commands', []))} matches")


def scenario_verified_status():
    d = tool("diagnostics")
    st = tool("cubase_status")
    fd = {f["id"]: f["status"] for f in d["features"]}
    fs = {f["id"]: f["status"] for f in st.get("features", [])} if isinstance(st.get("features"), list) else st.get("features", {})
    report(fd and set(fs) == set(fd) and all(fs[k] == v for k, v in fd.items()), "diagnostics and cubase_status agree on every feature (the same set)",
           json.dumps([fd, fs])[:300])
    vw = d["cubase"].get("verified_with")
    sh = d.get("source_hash") or ""
    report(bool(re.fullmatch("[0-9a-f]{12}", sh)) and d["cubase_mcp"] == st["version"],
           "MCP reports a build ID and consistent extension version", str((sh, d["cubase_mcp"], st["version"])))
    report((vw is None) or (vw.get("extension") == d["cubase_mcp"] and vw.get("commit") and vw.get("source") == d.get("source_hash")),
           "a verified build names the tested extension version, commit and sources, and they are this build's", json.dumps(d["cubase"])[:300])
    if vw is None:
        reasons = [f.get("reason", "") for f in d["features"] if f["status"] == "untested"]
        report(reasons and all("sources" in r or "has not been" in r for r in reasons),
               "an unchecked build says which build was checked, with its sources, or that none was", (reasons or [""])[0][:250])


def main():
    global initial
    options = [a for a in sys.argv[1:] if a.startswith("--")]
    invalid = [a for a in options if a not in ("--keep", "--test-instrument", "--require-all") and not a.startswith("--only=")]
    if invalid or len(ARGS) > 1 or sum(a.startswith("--only=") for a in options) > 1:
        raise ValueError(f"invalid arguments: {sys.argv[1:]}")
    planned.update(plan(__file__, ONLY, ON_REQUEST))
    print(f"cubase-mcp live regression suite against {URL}")
    print("PROFILE", "test keys" if TEST_INSTRUMENT else "factory", "planned", len(planned))
    if TEST_INSTRUMENT:
        print(f"Optional instrument run with {SYNTH} and {SECOND_SYNTH}. Factory instruments remain unverified.")

    # --- the build and how its internals were located --------------------------------------------
    st = tool("cubase_status")
    cb = st.get("cubase", {})
    print(f"Cubase {cb.get('version')} {cb.get('arch')} {cb.get('build_uuid')} "
          f"(fingerprints from this build: {cb.get('same_build_as_fingerprints')})")
    if not precondition(bool(cb.get("running_in_cubase")), "running inside Cubase"):
        return

    # --- only in a disposable scratch project: the suite adds and deletes tracks and changes the mixer ---
    ok, why = disposable(tool("project_overview"), [PREFIX], tool("get_markers").get("markers", []))
    if not precondition(ok, "the open project is a disposable scratch project", why):
        return

    # the audio and quantize checks expect a new project's tempo
    tempo = tool("project_summary").get("tempo", {}).get("items", [])
    if not precondition([t.get("bpm") for t in tempo] == [120.0], "the project runs at 120 BPM, one tempo (as a new project)", json.dumps(tempo)):
        print("\nSet the tempo back to 120 BPM (set_tempo) or use a new empty project.")
        return

    # --- scratch project precondition (right after Cubase starts, its export may not be ready yet) ---
    for attempt in range(10):
        try:
            got, _ = lufs()
            break
        except ToolError as e:
            if "ExportMix" not in str(e) or attempt == 9:
                raise
            time.sleep(3)
    if not precondition(got is None, "bars 1-3 silent before the test (scratch project)", f"{got} LUFS"):
        print("\nUse an empty scratch project (or mute everything in bars 1-3) and run again.")
        return

    start = snapshot(tool)
    if any(t["name"].startswith(PREFIX) for t in start["tracks"]):
        raise ValueError("pre-existing LiveTest tracks, refusing to reuse names")
    initial = start
    wav = os.path.join(tmpdirs.mkdtemp(prefix="cubase-mcp-live-"), "sine-20.wav")
    sine_wav(wav)
    A = PREFIX + "Audio"
    # every edit of this suite is made by a tool: none of them may come out as the user's (checked at the end)
    events_start = tool("get_events", {"limit": 1})["cursor"]


    def verify_delivery(voice, backing):
        tool("set_instrument", {"track": voice, "plugin": "Omnivocal"})
        tool("write_notes", {"track": voice, "start": 2, "notes": [
            {"start": i, "pitch": n, "length": .8, "lyric": w}
            for i, (n, w) in enumerate(zip([60, 64, 62, 65], ["take", "the", "last", "train"]))]})
        analysis = tool("measure_render_variation", {"from": 2, "to": 4, "tracks": [voice], "renders": 3}, timeout=600)
        report(len({x["file"] for x in analysis["renders"]}) == 3 and
               "musical_consistency" in analysis["variation"], "vocal screening selected automatically")
        versions = [{"name": "Mix", "tracks": [backing, voice]}, {"name": "Backing", "tracks": [backing]},
                    {"name": "Voice", "tracks": [voice]}, {"name": "Changed", "tracks": [voice], "gain_db": -6}]
        result = tool("export_delivery", {"from": 2, "to": 4, "folder": tmpdirs.mkdtemp(prefix="cubase-mcp-shared-"),
                                          "versions": versions, "confirm": True}, timeout=600)
        if not report(not result.get("preview") and not result.get("errors"), "shared delivery rendered", str(result.get("errors"))):
            return
        files = {v["name"]: v["file"] for v in result["versions"] if v.get("verified")}
        prints = [p for p in result["shared_prints"] if p["tracks"] == [voice]]
        report(len(prints) == 1 and len(files) == 4 and result["session"]["unchanged"],
               "one voice print across four verified files", str(result["shared_prints"])[:300])
        for name, expected in [("Voice", "exact"), ("Changed", "different")]:
            entries = [{"file": files[k], "role": role} for k, role in
                       [("Mix", "mix"), ("Backing", "stem"), (name, "stem")]]
            check = tool("check_delivery", {"files": entries})["reconstruction"]
            report(check["status"] == expected, "shared stem sum " + expected, str(check)[:500])
    step("shared_delivery", partial(scenario_shared_delivery, wav, verify_delivery))

    step("map_pool_revert", scenario_map_pool_revert)

    step("incremental_rollback", scenario_incremental_rollback)

    step("imported_mixer_revert", partial(scenario_imported_mixer_revert, wav))

    step("rollback_sources_and_lanes", scenario_rollback_sources_and_lanes)

    step("nested_group_revert", scenario_nested_group_revert)

    step("own_change_revert", scenario_own_change_revert)

    step("rollback_scope", scenario_rollback_scope)

    step("rollback_identity", partial(scenario_rollback_identity, wav))

    step("locator_ramp", scenario_locator_ramp)

    # --- issue #25: changes the history no longer holds (it keeps 500) -----------------------------
    # Run the 1,002 mixer edits before other fixtures grow the project. Each edit fingerprints every track.
    step("history_gap", scenario_history_gap)

    # --- audio track and mixer --------------------------------------------------------------------
    step("import_audio", partial(scenario_imp, A, wav))

    step("stereo_import", partial(scenario_stereo_import, wav, A))
    if A not in created:
        return

    step("set_mixer volume", partial(scenario_volume, A))

    step("set_mixer pan", partial(scenario_pan, A))

    step("set_mixer mute", partial(scenario_mute, A))

    m = tool("get_mixer", {"track": A})
    report([c["track"] for c in m["channels"] if "volume_db" in c] == [A], "get_mixer reads the requested channel")

    # --- per-track analysis -----------------------------------------------------------------------
    step("per-track analysis", partial(scenario_track_analysis, wav, A))

    # --- routing: output to a group, folders ------------------------------------------------------
    step("routing", partial(scenario_routing, A))

    # --- side-chain: a loud low tone ducks the sine through the compressor's side-chain ------------
    step("side-chain", partial(scenario_sidechain, wav, A))

    # --- inserts and plug-in parameters -----------------------------------------------------------
    step("inserts", partial(scenario_inserts, A))

    step("channel strip", partial(scenario_channel_strip, A))

    # --- recovery: every change says how to take it back (counted undo steps, restore calls, discard) ----
    step("recovery", partial(scenario_recovery, A))


    def selection_checks(a, b, S1, cmd, editor):
        # Adding a track does not select it. Navigate from the current row to the last
        # of the two test tracks. Hidden buses can be skipped by Cubase.
        one = tool("get_selection")
        if "selection_range" in one and "selection_range" not in one["unsupported"]:
            selection_range_checks(cmd)
            one = tool("get_selection")
        report(("selection_range" in one) != ("selection_range" in one["unsupported"]) and "locators" in one,
               "selection: range capability is distinct from locators")
        if "tracks" not in one["unsupported"]:
            for _ in range(len(tool("project_overview")["tracks"]) + 1):
                if [t["id"] for t in one["tracks"]] == [b]:
                    break
                cmd("Select Track: Next", "Project")
                one = tool("get_selection")
            report([t["id"] for t in one["tracks"]] == [b], "selection: one native track", str(one.get("tracks")))
            cmd("Select Track: Add Prev", "Project")
            two = tool("get_selection")
            report({t["id"] for t in two["tracks"]} == {a, b} and S1 in two.get("duplicate_track_names", []),
                   "selection: duplicate names and separate ids", str(two.get("tracks")))
            report(two["tracks"] == tool("get_selection")["tracks"], "selection: reading preserves selection")
        cmd("Select None")
        s = tool("get_selection")
        report(s["empty"] == (not s.get("tracks")) and s["parts"] == [] and s["note_count"] == 0 and (("tracks" in s) != ("tracks" in s["unsupported"])),
               "selection: nothing selected is empty (and unsupported data is listed apart)", json.dumps(s)[:160])
        for _ in range(3):
            cmd("Select All")
            s = tool("get_selection")
            mine = [p for p in s["parts"] if p["track"] in (a, b)]
            if len(mine) == 2:
                break
        report(len(mine) == 2 and S1 in s.get("duplicate_track_names", []),
               "selection: Select All gives both parts, with their track ids and the duplicate name flagged", json.dumps(mine)[:200])
        # in a window of its own: the lower zone would keep the focus (and its cursor) after the test
        cmd("Open Key Editor in Window", "Editors")
        editor.append(True)
        time.sleep(0.7)
        for _ in range(3):
            r = cmd("Select All", where="focused")
            if tool("get_selection")["note_count"] == 4:
                break
        report(r.get("window", "") != "" and "Pool" not in r.get("window", ""), "run_command names the window it acted in (the key editor)",
               r.get("window", ""))
        s = tool("get_selection")
        na = [n for n in s["notes"] if n["track"] == a]
        nb = [n for n in s["notes"] if n["track"] == b]
        report(len(na) == 3 and len(nb) == 1, "selection: notes selected in the editor, across two parts", f"{len(na)} + {len(nb)}")
        before = {n["id"]: n["velocity"] for n in tool("get_notes", {"track": a})["parts"][0]["notes"]}
        r = tool("humanize_notes", {"track": a, "notes": [na[0]["id"], na[1]["id"]], "timing_ms": 0, "velocity": 30, "seed": 5})
        after = {n["id"]: n["velocity"] for n in tool("get_notes", {"track": a})["parts"][0]["notes"]}
        report(r["notes"] == 2 and after.get(na[2]["id"]) == before[na[2]["id"]],
               "selection: humanize_notes with the selected ids changes only those notes", json.dumps(r)[:120])
        tool("undo", {"steps": r["recovery"]["undo_steps"]})
        for args, what in (({"track": a, "notes": [nb[0]["id"]]}, "a note of the other track"),
                           ({"track": a, "notes": ["note_0"]}, "a stale id")):
            try:
                tool("quantize_notes", args)
                report(False, f"selection: {what} is refused")
            except ToolError as e:
                report("Nothing was changed" in str(e), f"selection: {what} is refused, the edit is not widened", str(e)[:100])
        # issue #29: in: project acts in exactly that project's project window, checked at the moment of dispatch
        pname = tool("cubase_status").get("project", {}).get("name") or tool("project_overview").get("project", {}).get("name", "")
        r = tool("run_command", {"category": "Edit", "name": "Select None", "in": "project"})
        report(pname and r.get("window", "").endswith(" - " + pname) and "Pool" not in r.get("window", ""),
               "run_command in: project acts in the project window (verified at dispatch)", f"{r.get('window')} / {pname}")
    step("selection", partial(scenario_selection, selection_checks))

    step("project_summary", scenario_summary)

    step("music", scenario_music)

    step("change_sets", partial(scenario_change_sets, A))

    step("structured_scope", scenario_structured_scope)


    step("events", scenario_events)

    step("list_plugins", partial(scenario_plugins, A))

    # --- group channel and send -------------------------------------------------------------------
    G = PREFIX + "Group"

    step("sends", partial(scenario_sends, G, A))

    # --- FX channel: created without the Add Track dialog, fed by a send ---------------------------
    step("FX channel", partial(scenario_fx_channel, A))

    # --- automation, undo / redo ------------------------------------------------------------------
    step("automation", partial(scenario_automation, A))

    # --- automation targets, edges kept, revert by writing the lane back, gestures (issues #57, #58) ----------
    def bars_of(pos):  # "bar.beat.sixteenth.tick" in 4/4 at 120 BPM -> bar number with fraction
        b, be, si, ti = (float(x) for x in pos.split("."))
        return b + ((be - 1) + (si - 1) / 4 + ti / 480) / 4

    def curve_at(points, bar):  # the lane's normalized value at a bar (linear, as Cubase plays it)
        pts = sorted((bars_of(p["pos"]), p["normalized"]) for p in points)
        if not pts:
            return None
        if bar <= pts[0][0]:
            return pts[0][1]
        for (t0, v0), (t1, v1) in zip(pts, pts[1:]):
            if t0 <= bar <= t1:
                return v1 if t1 == t0 else v0 + (v1 - v0) * (bar - t0) / (t1 - t0)
        return pts[-1][1]

    def fx_with(name, plugin):
        before = {t["id"] for t in tool("project_overview")["tracks"]}
        tool("add_track", {"type": "fx", "name": name})
        created.append(name)
        new = [t for t in tool("project_overview")["tracks"] if t["id"] not in before]
        if any(t["type"] == "folder" for t in new):
            created.insert(0, next(t["id"] for t in new if t["type"] == "folder"))
        tool("set_insert", {"track": name, "slot": 1, "plugin": plugin})

    def prepare_mix_tracks(*tracks):
        # Cubase can pre-route new channels to existing FX returns. Establish
        # the test's empty starting state only on the newly created channels.
        for track in tracks:
            sends = tool("get_sends", {"track": track})["sends"]
            if sends:
                print("    initial sends on", track, json.dumps(sends))
                for send in sends:
                    tool("set_send", {"track": track, "slot": send["slot"], "destination": None})
                report(not tool("get_sends", {"track": track})["sends"], "mix setup starts without sends", track)

    step("automation_targets", partial(scenario_automation_targets, fx_with, A, curve_at))

    step("send_plugin_lanes", partial(scenario_send_plugin_lanes, A))

    step("automation_write_switch", partial(scenario_automation_write_switch, A))

    step("gestures", partial(scenario_gestures, A, fx_with, curve_at))

    step("automation_cleanup", partial(scenario_reset_automation, A))

    # --- tune one control to a measured target (issue #60) ----------------------------------------
    step("tune", partial(scenario_tune, A, wav))

    # --- mix setups: capture, compare, apply, revert (issue #61) ----------------------------------
    step("mix_setup", partial(scenario_mix_setup, fx_with, wav, prepare_mix_tracks))

    # --- mix findings -> loops and reversible experiments (issue #59) -----------------------------
    step("review", partial(scenario_review_mix, A, wav))

    # --- MIDI -------------------------------------------------------------------------------------
    M = PREFIX + "Midi"

    step("midi", partial(scenario_midi, M))

    # --- MIDI files ---------------------------------------------------------------------------------
    step("midi_file", scenario_midi_file)

    step("export_midi", partial(scenario_export_midi, A))

    # --- a whole track copied -----------------------------------------------------------------------
    step("duplicate_track", partial(scenario_duplicate_track, A))

    # --- recording setup ----------------------------------------------------------------------------
    def strip_notes(r):
        return {"tracks": r["tracks"], "metronome": r["metronome"]}

    step("recording_setup", partial(scenario_recording_setup, strip_notes, A))

    step("record_take", scenario_record_take)

    step("save_project", scenario_save_project)

    # --- arrangement: parts as a whole --------------------------------------------------------------
    R = PREFIX + "Arr"

    step("arrangement", partial(scenario_arrangement, R, A))

    # --- native chord track events (issue #67) -------------------------------------------------------------------
    step("chords", scenario_chords)

    # --- Follow Chord Track (issue #67): a bass on the roots, keys on the chords; undo and the recovery restore -------
    step("chord_follow", scenario_chord_follow)

    # --- expression maps and articulations (issue #68): a map from HALion Sonic's articulations, attributes on notes,
    # directions in the part; undo, the recovery and revert_changes take it all back ---------------------------------
    XS = PREFIX + "Artic"

    def test_key_map():
        tid = tool("add_track", {"type": "instrument", "name": XS})["id"]
        created.append(tid)
        tool("load_preset", {"track": tid, "preset": instrument_presets(1)[0]["preset"]})
        ids = tool("write_notes", {"track": tid, "start": 50,
                                   "notes": [{"pitch": 60 + i, "start": i, "length": 1} for i in range(4)]})["note_ids"]
        maps = lambda: sorted(m["name"] for m in tool("get_expression_maps")["maps"])
        before = maps()
        m = tool("set_expression_map", {"track": tid, "from_instrument": True, "map": XS + " Map"})
        kinds = {a["name"]: a["kind"] for a in m["articulations"]}
        report(m.get("verified") and kinds == {"Staccato": "attribute", "Pizzicato": "direction"},
               "MCP Test Keys provides two articulation types", json.dumps(kinds))
        refused, why = tool_error("delete_expression_map", {"map": m["created"]})
        report(refused and "in use" in why, "an assigned test map cannot be deleted", why[:120])
        initial = tool("get_articulations", {"track": tid})
        result = tool("set_articulations", {"track": tid,
                                            "notes": [{"note": ids[1], "articulations": ["Staccato"]}],
                                            "directions": [{"pos": "50.3.1.0", "articulation": "Pizzicato"}]})
        got = tool("get_articulations", {"track": tid})
        report(result["undo_steps"] == 1 and [(n["note"], n["articulations"]) for n in got["notes"]] == [(ids[1], ["Staccato"])]
               and [(d["pos"], d["articulation"]) for d in got["directions"]] == [("50.3.1.0", "Pizzicato")],
               "MCP Test Keys reads the attribute and direction back", json.dumps(got)[:280])
        tool("undo")
        report(tool("get_articulations", {"track": tid}) == initial, "undo restores the test part's articulations")
        for action in m["recovery"]["restore"]:
            tool(action["tool"], action["arguments"])
        report(maps() == before, "restoring the instrument's map removes the test map")

    step("articulations", partial(scenario_articulations, A, test_key_map, XS))

    # --- edition limits: cubase_status gives the running edition's slots and track limits; a slot the edition does
    # not have is refused before Cubase is asked -----------------------------------------------------------------------
    step("edition_limits", partial(scenario_edition_limits, A))

    # --- native arranger sections (issue #69) --------------------------------------------------------------------
    step("arranger", scenario_arranger)

    # --- arranger chains (issue #69): build, edit, switch, audition; undo takes it all back ----------------------
    step("arranger_chains", scenario_arranger_chains)

    # --- create_variations (issue #49): proposals change nothing; apply is bound to the revision ----------------
    VR = PREFIX + "Var"

    step("create_variations", partial(scenario_variations, VR))

    # --- revoice (issue #53), previews (#50) and combined takes (#52) on one keys part -------------------------
    RV = PREFIX + "Revoice"

    step("revoice", partial(scenario_takes, RV))

    # --- audio events: volume, fades, mute, split, copy --------------------------------------------
    step("audio events", partial(scenario_audio_events, A))

    # --- tempo and time signature -----------------------------------------------------------------
    T = PREFIX + "Tempo"

    step("tempo", partial(scenario_tempo, T))

    # --- transport: the project cursor ------------------------------------------------------------
    step("cursor", scenario_cursor)

    # --- presets: MediaBay sounds and effect settings ----------------------------------------------
    K = PREFIX + "Preset"

    step("presets", partial(scenario_presets, K))

    # --- audition_sounds (issue #55) and find_similar_sounds (issue #56) ----------------------------------
    step("sound audition", scenario_sound_audition)

    # --- audio quantize: slices at the attacks, moved to the grid ------------------------------------
    Q = PREFIX + "Quantize"

    step("quantize_audio", partial(scenario_quantize_audio, Q))

    # --- edit_time: insert, delete, clear a range that does not start at the project start ------------
    T = PREFIX + "Time"

    step("edit_time", partial(scenario_edit_time, T))

    # --- long renders: progress over SSE, cancellation -----------------------------------------------

    step("long renders", partial(scenario_long_renders, stream_call))

    # --- #61: an interrupted apply_mix_setup, and a value adjusted after an apply ------------------------------
    step("mix_setup_interrupted", partial(scenario_mix_setup_interrupted, fx_with, prepare_mix_tracks, stream_call))

    # --- #50: a stopped preview restores the part; an overlapping part is named; a muted part is refused ----------
    step("preview_interrupted", partial(scenario_preview_interrupted, stream_call))

    # issue #77: a reference recording approved for the open project (as the companion writes references.json), heard
    # as an exact excerpt; revoked, replaced or another project's: nothing sent. The entry is removed afterwards.
    step("reference_excerpt", scenario_reference_excerpt)

    # --- issues #62, #54, #64, #51: previews, normal render variation, a watched tweak, blind auditions ----------
    def raw_call(name, args):
        body = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": name, "arguments": args}}
        req = urllib.request.Request(URL, json.dumps(body).encode(), {"Content-Type": "application/json"})
        return json.load(urllib.request.urlopen(req, timeout=180))["result"]

    step("preview_audio", partial(scenario_previews, A, raw_call))

    step("measure_render_variation", partial(scenario_render_variation, A, stream_call))

    step("watch_sound", partial(scenario_watch_sound, A))

    step("instrument params", partial(scenario_instrument_params, A))

    step("audition_takes", partial(scenario_auditions, wav))

    # --- a sung demo line (Omnivocal, which comes with Cubase) --------------------------------------------------
    def sing():
        if next((f["status"] for f in tool("diagnostics")["features"] if f["id"] == "lyrics"), "") == "unavailable":
            skip("sing_melody", "lyrics are not available in this Cubase: not tested")
            return
        M, V = PREFIX + "Melody", PREFIX + "Voice"
        tool("add_track", {"type": "midi", "name": M})
        created.append(M)
        tool("add_track", {"type": "instrument", "name": V})
        created.append(V)
        tool("write_notes", {"track": M, "start": 9, "notes": [{"pitch": p, "start": i, "length": 2 if i == 4 else 1} for i, p in enumerate([60, 62, 64, 65, 67])]})
        song = {"track": V, "melody": {"track": M}}

        def sung():
            return [(n["pos"], n["pitch"]["number"] if isinstance(n["pitch"], dict) else n["pitch"], n.get("lyric"))
                    for p in tool("get_notes", {"track": V}).get("parts", []) for n in p["notes"]]
        if not tool("list_plugins", {"kind": "instrument", "filter": "Omnivocal", "track": V})["instruments"]:
            skip("sing_melody", "Omnivocal is not installed: not tested")
            return
        bad = tool_error("sing_melody", {**song, "lyrics": "one two three"})[1]
        report("3 syllables for 5 notes" in bad, "sing_melody: one syllable per note", bad[:160])
        bad = tool_error("sing_melody", {"track": V, "notes": [{"start": 9, "length": 2, "pitch": 60}, {"start": "9.2.1.0", "length": 1, "pitch": 64}]})[1]
        report("one note at a time" in bad, "sing_melody: overlapping notes are refused", bad[:160])
        report(sung() == [] and tool("get_inserts", {"track": V})["instrument"] is None, "sing_melody: a refusal changes nothing", sung())
        r = tool("sing_melody", song)
        rec = r.get("recovery", {})
        report(r.get("notes") == 5 and r["line"][0] == {"pos": "9.1.1.0", "pitch": 60, "lyric": "la"} and rec.get("kind") == "restore" and rec.get("undo_steps", 0) > 0,
               "sing_melody: the MIDI track's line, on la, with its way back", json.dumps(r)[:300])
        # right after the line: export_mix waits for the voice
        x = tool("export_mix", {"from": 9, "to": 12, "tracks": [V]}, timeout=240)
        report(x.get("file") and not tool("analyze_audio", {"file": x["file"]})["silent"],
               "sing_melody: immediate export contains voice audio")
        r = tool("sing_melody", {**song, "lyrics": "ne-ver let - go"})
        report([n[2] for n in sung()] == ["ne-", "ver", "let", None, "go"] and r.get("replaced_notes") == 5 and r["recovery"].get("kind") == "undo",
               "sing_melody: new words replace the line as undo steps", (sung(), r.get("recovery")))
        tool("undo", {"steps": r["recovery"]["undo_steps"]})
        report([n[2] for n in sung()] == ["la"] * 5, "sing_melody: undo brings the line before back", sung())
        # a tempo change before the line: it stays on its notes
        bpm = tool("project_overview")["tempo"][0]["bpm"]
        tool("set_tempo", {"bpm": bpm * 0.75, "at": 5, "until": 9})
        try:
            tool("sing_melody", song)
            report([n[0] for n in sung()] == ["9.1.1.0", "9.2.1.0", "9.3.1.0", "9.4.1.0", "10.1.1.0"], "sing_melody: after a slower section the line is on its notes", sung())
        finally:
            tool("set_tempo", {"bpm": bpm})
        tool("set_instrument", {"track": V, "plugin": SYNTH, "discard": True})
        bad = tool_error("sing_melody", song)[1]
        report("discard" in bad, "sing_melody: another instrument is replaced only with discard", bad[:160])
        r = tool("sing_melody", {**song, "discard": True})
        report(r["recovery"].get("kind") == "lost", "sing_melody: the instrument replaced is named as lost", json.dumps(r["recovery"])[:200])
    step("sing_melody", partial(scenario_isolated_sing, sing))

    step("lyrics", scenario_lyrics)



    # --- issue #63: opt-in review; the suite's own edits and playback are never reviewed ------------------------
    step("review_passage", scenario_review_passage)

    # --- issue #66: a delivery set of named versions, written outside the render cache, with codec previews ---
    def await_restoration(expected, manifest_dir=None):
        # Disconnect is asynchronous. The server may still be unwinding Cubase's solo and writing its final manifest.
        import glob
        deadline = time.monotonic() + 90
        while True:
            channels = {c["id"]: (c.get("mute"), c.get("solo")) for c in tool("get_mixer")["channels"]}
            complete = manifest_dir is None
            if manifest_dir:
                paths = glob.glob(os.path.join(manifest_dir, "*delivery.json"))
                if len(paths) == 1:
                    try:
                        with open(paths[0]) as stream:
                            complete = len(json.load(stream)["versions"]) == 3
                    except (FileNotFoundError, json.JSONDecodeError):
                        pass
            if (complete and channels == expected) or time.monotonic() >= deadline:
                return channels
            time.sleep(.25)

    step("export_delivery", partial(scenario_delivery, A, fx_with, stream_call, await_restoration))

    # --- issue #75: listening views of one passage (full mix, solo, mix-minus) in the render cache ----------------
    step("render_contexts", partial(scenario_contexts, A, fx_with, wav, stream_call, await_restoration))

    # --- issue #65: song form against a reference; cycle markers are the project's sections ----------
    step("compare_structure", scenario_structure)

    # --- commands ---------------------------------------------------------------------------------
    step("commands", scenario_commands)

    # --- issue #43: verified status is for the tested pair of Cubase build and extension version ---------
    step("verified_status", scenario_verified_status)


    phase("event_audit")
    # --- how each internal was located (internals resolve on first use, so this comes last) -------
    internals = tool("cubase_status").get("internals", {})
    states = {}
    for k, v in sorted(internals.items()):
        states.setdefault(v.get("state"), []).append(k)
    print("\ninternals used: " + ", ".join(f"{len(v)} {k}" for k, v in sorted(states.items())))
    for k in states.get("similar", []) + states.get("moved", []):
        print(f"     {k}: {json.dumps(internals[k])}")
    time.sleep(1.5)
    user_edits, cur = [], events_start
    for _ in range(50):  # every page since the start of the suite
        page = tool("get_events", {"cursor": cur, "limit": 200, "types": ["project.edited", "mixer.changed", "transport.started", "transport.stopped"]})
        user_edits += [x for x in page["events"] if x["by"] == "user" and x.get("summary") != "hand edit (test)"  # #63 injects that one
                       and PREFIX + "Take" not in x.get("summary", "")]  # what record_take plays in counts as the musician's
        cur = page["cursor"]
        if not page.get("more"):
            break
    report(not user_edits, "no edit, mixer change or playback of the suite was taken for the user's", json.dumps([[x.get("time"), x["type"], x["summary"]] for x in user_edits])[:400])
    report(not states.get("missing"), "every internal located (none missing)", ", ".join(states.get("missing", [])))
    names = tool("cubase_status").get("parameter_names", {})
    requires_parameters = "instrument params" in executed or "inserts" in executed
    report((not requires_parameters or names.get("plugin_vst3", 0) > 0) and not names.get("cubase_copy") and not names.get("none"),
           "parameter names read from the plug-in (VST3 getParameterInfo)", json.dumps(names))


def cleanup():
    if missing_preset:
        try:
            os.unlink(missing_preset)
            os.rmdir(os.path.dirname(missing_preset))
            if not TEST_INSTRUMENT and os.name != "nt":
                os.rmdir(MISSING_DIR)
        except OSError:
            pass  # leave unrelated files alone
    if KEEP:
        print(f"\n--keep: left {created}")
        return
    if not initial:
        return
    recover_imports()
    if marker_track and not tool("get_markers")["markers"]:
        if marker_track in {t["id"] for t in tool("project_overview")["tracks"]}:
            created.insert(0, marker_track)
    for name in reversed(created):
        if not name:
            continue
        try:
            remove_fixture_track(name)
        except Exception as e:  # noqa: BLE001
            report(False, "cleanup", f"could not delete {name}: {e}")


if __name__ == "__main__":
    t0 = time.time()
    restored = False
    try:
        main()
    except Exception as e:  # noqa: BLE001
        report(False, "suite aborted", f"{type(e).__name__}: {e}")
    finally:
        phase("cleanup")
        try:
            cleanup()
            if initial and not KEEP:
                if tool("locators") != initial["locators"]:
                    tool("locators", {k: v for k, v in initial["locators"].items() if k in ("left", "right", "cycle")})
                if tool("transport", {"action": "position"})["position"] != initial["position"]:
                    tool("transport", {"action": "locate", "at": initial["position"]})
                after = snapshot(tool)
                restored = all(after.get(k) == v for k, v in initial.items())
                for k, v in initial.items():
                    report(v == after[k], "cleanup " + k, "" if v == after[k] else str(after[k])[:800])
        except Exception as exc:
            report(False, "cleanup verification", str(exc))
    phase("finished")
    missing = planned - executed.keys()
    if missing:
        report(False, "missing scenarios", sorted(missing))
    if ("--require-all" in sys.argv and optional) or (ONLY and any(executed.get(k) == "incomplete" for k in ONLY)):
        report(False, "explicitly requested checks incomplete", optional)
    print("TOTALS", json.dumps({s: list(executed.values()).count(s) for s in ("passed", "incomplete", "failed")}))
    print("SCENARIOS", json.dumps(executed, sort_keys=True))
    print("OPTIONAL GAPS", json.dumps(optional))
    print("CLEANUP", "verified" if restored else "retained by request" if KEEP else "unverified")
    print(f"\n{failures} failure(s), {warnings} warning(s), {time.time() - t0:.0f} s")
    sys.exit(1 if failures else 0)
