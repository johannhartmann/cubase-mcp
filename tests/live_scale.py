#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run against an empty, unsaved 48 kHz / 120 BPM project via the live suite's MCP client.

    python3 -u tests/live_scale.py

Each audio track has a separate frequency. Verify every contribution in the
MCP export, mute one after the 100-track boundary, and repeat under MIDI load.
"""
import json
import math
import os
from pathlib import Path
import statistics
import struct
import sys
from tmpdirs import mkdtemp
import time

from live_test import tool
from live_checks import snapshot
from scratch_guard import disposable
from wav_samples import left_channel


def timed(name, args=None):
    start = time.monotonic()
    value = tool(name, args)
    return value, round(1000 * (time.monotonic() - start), 2)


def stats(samples):
    return {"n": len(samples), "median_ms": round(statistics.median(samples), 2),
            "p95_ms": sorted(samples)[math.ceil(.95 * len(samples)) - 1], "max_ms": max(samples)}


def require(condition, label, *details):
    print("PASS" if condition else "FAIL", label, *details, flush=True)
    if not condition:
        raise RuntimeError(label)


def watch(tracks, notes):
    start = time.monotonic()
    tool("get_events", {"limit": 1})
    while True:
        w = tool("cubase_status")["watcher"]
        elapsed = time.monotonic() - start
        current = w["content_snapshot_complete"] and w["snapshot_notes"] == notes and w["snapshot_tracks"] == tracks
        if current or elapsed > 55:
            break
        time.sleep(.1)
    print("METRIC", json.dumps({f"snapshot_{tracks}_{notes}_s": elapsed}))
    require(current, "complete snapshot", round(elapsed, 2), w)
    if notes:
        require(elapsed < float(os.getenv("MCP_SNAPSHOT_DEADLINE_S", "10")), "dense snapshot latency", elapsed)


def frequency(index):
    return 210 + 10 * index


def signal(path, index):
    # Exactly 100 ms of stereo PCM, repeated without a phase discontinuity.
    data = b"".join(struct.pack("<hh", *([round(.003 * 32767 * math.sin(2 * math.pi * frequency(index) * j / 48000))] * 2))
                    for j in range(4800)) * 100
    path.write_bytes(struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", 36 + len(data), b"WAVE", b"fmt ", 16, 1, 2, 48000,
                                 192000, 4, 16, b"data", len(data)) + data)


def export(count, muted=None):
    result, ms = timed("export_mix", {"from": 1, "to": 2})
    samples, rate = left_channel(result["file"])
    require(rate == 48000 and len(samples) == 96000, "frames and rate", len(samples), rate, "render ms", ms)
    # Goertzel magnitude over the middle second, excluding start/end transients.
    data = samples[24000:72000]
    bad = []
    for i in range(count):
        k = 2 * math.cos(2 * math.pi * frequency(i) / rate)
        p = q = 0.
        for x in data:
            p, q = x + k * p - q, p
        gain = math.sqrt(max(0, p*p + q*q - k*p*q)) * 2 / len(data) / .003
        if abs(gain - (i != muted)) > .04:
            bad.append((i + 1, gain))
    if bad:
        # Capture evidence before cleanup. Never retry a failed render as a pass.
        tracks = {t["name"]: t for t in tool("project_overview")["tracks"]}
        mixer = {c["track"]: c for c in tool("get_mixer")["channels"]}
        for number, gain in bad[:5]:
            name = f"LiveScale_{number}"
            print("unexpected signal", name, gain, result["file"], tracks.get(name), mixer.get(name))
    require(not bad, "spectral contributions", count, "muted index", muted, "unexpected channels", bad)


def probe(ids, *, instrument=False):
    overview, ms = timed("project_overview")
    mixer, mm = timed("get_mixer")
    kind = "instrument" if instrument else "audio"
    require(len(set(ids)) == len(ids) and set(ids) <= {t["id"] for t in overview["tracks"] if t["type"] == kind}
            and set(ids) <= {t["id"] for t in mixer["channels"]}, "tracks", len(ids), "overview ms", ms, "mixer ms", mm)
    print("METRIC", json.dumps({f"overview_{len(ids)}_bytes": len(json.dumps(overview, separators=(",", ":"), ensure_ascii=False).encode())}))
    target = {"track": ids[-1]}
    for name, args in [("cubase_status", {}), ("get_mixer", target), ("get_inserts", target), ("project_summary", {})]:
        sample = stats([timed(name, args)[1] for _ in range(10)])
        print(len(ids), name, sample)
        print("METRIC", json.dumps({f"{name}_{len(ids)}_{k}": sample[k] for k in ("median_ms", "p95_ms")}))
    edits = []
    levels = [-43, -44, -45, -42] if instrument else [-2, -4, -1, 0]
    for db in levels * 2:
        edits.append(timed("set_mixer", dict(target, volume_db=db))[1])
        actual = tool("get_mixer", target)["channels"][0]
        if abs(actual["volume_db"] - db) >= (.1 if instrument else .05):
            raise RuntimeError("mixer readback mismatch")
    print(len(ids), "set_mixer", stats(edits))


def exercise(folder, ids, initial_count):
    tool("get_events", {"limit": 1})
    times = []
    for i in range(150):
        path = folder / f"Ch{i+1:03}.wav"
        signal(path, i)
        r, ms = timed("import_audio", {"track_name": f"LiveScale_{i+1}", "files": [{"path": str(path), "pos": 1}]})
        ids.append(r["track"]["id"])
        times.append(ms)
        if len(ids) % 10 == 0:
            print("imports", len(ids), stats(times[-10:]))
            tool("get_events", {"limit": 1})
        if len(ids) in (10, 100, 101, 150):
            probe(ids)
            if len(ids) in (100, 150):
                export(len(ids))
    watch(initial_count + 150, 0)
    tool("set_mixer", {"track": ids[100], "mute": True})
    export(150, 100)
    tool("set_mixer", {"track": ids[100], "mute": False})
    tool("transport", {"action": "locate", "at": 1})
    try:
        tool("transport", {"action": "play"})
        start = time.monotonic()
        latencies = []
        while time.monotonic() - start < 6:
            latencies.append(timed("cubase_status")[1])
            time.sleep(.12)
        pos = tool("transport", {"action": "position"})["position"]
        require(int(pos.split(".")[0]) >= 3, "playback cursor", pos, stats(latencies))
    finally:
        tool("transport", {"action": "stop"})
    midi = tool("add_track", {"type": "midi", "name": "LiveScale_Dense"})["id"]
    ids.append(midi)
    path = folder / "dense.mid"
    body = b"\x00\x90\x3c\x01\x3c\x80\x3c\x00" * 20000 + b"\x00\xff\x2f\x00"
    path.write_bytes(struct.pack(">4sIHHH4sI", b"MThd", 6, 0, 1, 480, b"MTrk", len(body)) + body)
    args = {"path": str(path), "track": midi, "pos": 1}
    require(tool("import_midi", dict(args, dry_run=True))["events"] == 20000, "MIDI fixture")
    print("import MIDI ms", timed("import_midi", args)[1])
    watch(initial_count + 151, 20000)
    notes, ms = timed("get_notes", {"track": midi})
    count = sum(len(p["notes"]) for p in notes["parts"])
    require(count == 20000, "get_notes", count, "ms", ms)
    probe(ids[:-1])
    watch(initial_count + 151, 20000)
    export(150)


def main():
    before = snapshot(tool)
    status = tool("cubase_status")
    ok, reason = disposable(tool("project_overview"), [], before["markers"])
    require(ok and not before["markers"] and status["project"]["sample_rate"] == 48000
            and before["tempo"] == [{"at": "1.1.1.0", "bpm": 120}] and before["meter"] == [{"bar": 1, "signature": "4/4"}]
            and all(t["type"] in ("folder", "input", "output") for t in before["tracks"]),
            "empty project at 120 BPM", reason, tool("diagnostics")["source_hash"])
    ids = []
    # Cubase may retain source handles until this project closes on Windows.
    # Best-effort temp cleanup must never replace a failed host assertion.
    folder = Path(mkdtemp(prefix="cubase-mcp-live-scale-"))
    print("fixture directory", folder, flush=True)
    try:
        exercise(folder, ids, len(before["tracks"]))
    finally:
        original = sys.exc_info()[1]
        try:
            if tool("cubase_status").get("project", {}).get("id") != before["project"]:
                raise RuntimeError("project identity unavailable or changed, refusing cleanup")
            tool("transport", {"action": "locate", "at": before["position"]})
            # Include a partially imported track whose call failed before returning
            # its id. The precondition required an empty project without this prefix.
            previous = {t["id"] for t in before["tracks"]}
            owned = [t["id"] for t in tool("project_overview")["tracks"]
                     if t["id"] not in previous and t["name"].startswith("LiveScale_")]
            for track in reversed(owned):
                tool("update_track", {"track": track, "delete": True})
            after = snapshot(tool)
            require(before == after, "project restored", [k for k in before if before[k] != after[k]])
        except Exception as cleanup_error:
            if original is None:
                raise
            print("FAIL cleanup (original failure preserved):", cleanup_error, flush=True)



if __name__ == "__main__":
    main()
