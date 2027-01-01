#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Live MCP for Cubase scale regression with 150 Retrologue instances.

Run python3 -u tests/live_instrument_scale.py in a fresh 48 kHz, 120 BPM
scratch project. Playback is audible. See docs/testing/design-performance.md.
"""
import json
import time
import statistics

from live_scale import probe, require, snapshot, stats, timed, tool, watch
from scratch_guard import disposable


def cutoff(i):
    return round(0.68 + 0.002 * i, 4)


def pattern(i):
    """132 or 133 simultaneous-pattern notes plus one isolated bar per instrument."""
    notes = [dict(pitch=40 + (j * 7 + i * 11) % 42, start=0.5 * j, length=0.375, velocity=65 + i % 25) for j in range(132 + (i < 50))]
    return notes + [dict(pitch=55 + i % 20, start=76 + 4 * i, length=1, velocity=100)]


def export(a, b):
    s = time.monotonic()
    out = tool('export_mix', {'from': a, 'to': b}, timeout=360)
    print('export', a, b, round(time.monotonic() - s, 3), out['file'])
    r, ms = timed('analyze_audio', dict(file=out['file'], timeline='bars', **{'from': a}))
    print("METRIC", json.dumps({f"analysis_{a}_{b}_ms_per_minute": ms * 60 / out["length_s"]}))
    peaks = [x['peak_dbfs'] if x['peak_dbfs'] is not None else -180 for x in r['timeline']]
    print('MCP peak dBFS', a, b, peaks)
    require(len(peaks) == b - a and (not r['silent']) and (not r['level']['clipped_samples']), 'audio', a, b)
    return peaks


def check_project(before):
    deadline = time.monotonic() + 15
    status = tool("cubase_status")
    while status.get("main_thread", {}).get("responding") is False and time.monotonic() < deadline:
        # A stalled host returns a status without project details. Retry only
        # the read and never guess the owner of the tracks during cleanup.
        time.sleep(.25)
        status = tool("cubase_status")
    project = status.get("project", {})
    if project.get("id") != before["project"] or project.get("count") != 1:
        raise RuntimeError(status.get("note", "active project changed or could not be verified"))


def exercise(ids, before, close_times):
    timings = []
    # Cubase can open a separate editor for every loaded instrument. Keep
    # these windows out of the measurement without changing user preferences.
    close = {"category": "Windows", "name": "Close All Plug-in Windows"}
    supported = close in tool("list_commands", {"filter": close["name"]})["commands"]
    for i in range(150):
        if i % 10 == 0:
            check_project(before)
            tool("get_events", {"limit": 1})
        row = {"index": i + 1}
        start = time.monotonic()
        track, row["add_track"] = timed("add_track", dict(type="instrument", name=f"LiveVST_{i+1:03}"))
        tid = track["id"]
        ids.append(tid)
        _, row["set_mixer"] = timed("set_mixer", dict(track=tid, volume_db=-42))
        _, row["set_instrument"] = timed("set_instrument", dict(track=tid, plugin="Retrologue"))
        params = [dict(name="Filter Cutoff", normalized=cutoff(i))]
        _, row["set_plugin_params"] = timed("set_plugin_params", dict(track=tid, slot="instrument", params=params))
        if supported:
            check_project(before)
            _, row["close_editors"] = timed("run_command", {**close, "in": "project"})
        _, row["write_notes"] = timed("write_notes", dict(track=tid, start=1, notes=pattern(i)))
        row["total"] = round(1000 * (time.monotonic() - start), 2)
        print("setup_ms", json.dumps(row))
        timings.append(row)
        if len(ids) % 10 == 0:
            print("created", len(ids), stats([r["total"] for r in timings[-10:]]))
        # Keep each group below the server's 500-record history capacity.
        if len(ids) == 75:
            closed, ms = timed("end_changes")
            close_times.append(ms / 75)
            print("close_ms", closed["changes"], ms)
            print("change set", tool("begin_changes", dict(name="instruments 76-150"))["change_set"])
        if len(ids) in (10, 100, 101, 150):
            if len(ids) == 150:
                watch(len(before["tracks"]) + 150, 20000)
            probe(ids, instrument=True)
            if len(ids) == 100:
                export(1, 2)
    watch(len(before["tracks"]) + 150, 20000)
    verify(ids)
    return timings


def performance(timings, close_times):
    def median(key, rows):
        return statistics.median(row[key] for row in rows)
    first, last = timings[:10], timings[-10:]
    return {"add_track": median("add_track", last), "write_notes": median("write_notes", last),
            "growth": median("total", last) - median("total", first), "close_per_track": max(close_times)}


LIMITS_MS = {"add_track": 480, "write_notes": 100, "growth": 480, "close_per_track": 120}


def verify(ids):
    total = 0
    values = set()
    for i, tid in enumerate(ids):
        g = tool('get_plugin_params', dict(track=tid, slot='instrument', filter='Filter Cutoff'))
        val = next((x['normalized'] for x in g['params'] if x['name'] == 'Filter Cutoff'))
        if not g['plugin'].startswith('Retrologue') or abs(val - cutoff(i)) > 0.0005:
            raise RuntimeError((i, g))
        values.add(val)
        ns = [n for p in tool('get_notes', dict(track=tid))['parts'] for n in p['notes']]
        key = lambda n: (n['pitch'], round(n['start'], 3), round(n['length'], 3), n['velocity'])
        if sorted(map(key, ns)) != sorted(map(key, pattern(i))):
            raise RuntimeError((i, len(ns), ns[:1], ns[-1:]))
        total += len(ns)
        if (i + 1) % 25 == 0:
            print('read back', i + 1, len(values), total)
    require(total == 20000 and len(values) == 150, 'independent Retrologue states and notes', len(values), total)
    tool('transport', dict(action='locate', at=1))
    try:
        tool('transport', dict(action='play'))
        start = time.monotonic()
        lat = []
        while time.monotonic() - start < 6:
            lat.append(timed('cubase_status')[1])
            time.sleep(0.12)
        pos = tool('transport', dict(action='position'))['position']
        require(int(pos.split('.')[0]) >= 3, 'playback', pos, stats(lat))
    finally:
        tool('transport', dict(action='stop'))
    require(min(export(1, 5)) > -70, 'parallel mix')
    for a in (20, 70, 120):
        require(min(export(a, a + 50)) > -78, 'individual signals', a - 19, a + 30)
    tool('set_mixer', dict(track=ids[100], mute=True))
    muted = export(119, 122)
    require(muted[0] > -78 and muted[1] < -90 and (muted[2] > -78), 'mute 101')
    tool('set_mixer', dict(track=ids[100], mute=False))
    require(min(export(120, 121)) > -78, 'unmute 101')
    require(min(export(1, 2)) > -70, 'final mix')


def main():
    before = snapshot(tool)
    ok, reason = disposable({"tracks": before["tracks"]}, [], before["markers"])
    status = tool("cubase_status")
    require(ok and status["project"]["count"] == 1 and not before["markers"] and before["position"] == "1.1.1.0"
            and status["project"]["sample_rate"] == 48000
            and before["tempo"] == [{"at": "1.1.1.0", "bpm": 120}]
            and before["meter"] == [{"bar": 1, "signature": "4/4"}]
            and all(t["type"] in ("folder", "input", "output") for t in before["tracks"]),
            "empty project", reason, tool("diagnostics")["source_hash"])
    ids, close_times = [], []
    cs = tool("begin_changes", dict(name="150 independent instruments and 20000 notes"))
    print("change set", cs["change_set"])
    try:
        try:
            timings = exercise(ids, before, close_times)
        finally:
            closed, ms = timed("end_changes")
            close_times.append(ms / 75)
            print("close_ms", closed["changes"], ms)
        results = performance(timings, close_times)
        print("METRIC", json.dumps({key + "_ms": ms for key, ms in results.items() if ms > 0}))
        print("METRIC", json.dumps({"set_plugin_params_ms": statistics.median(
            row["set_plugin_params"] for row in timings[-10:])}))
        for key, ms in results.items():
            require(ms < LIMITS_MS[key], key, round(ms, 2), "ms, limit", LIMITS_MS[key])
    finally:
        check_project(before)
        tool("begin_changes", dict(name="remove instrument scale fixtures"))
        try:
            check_project(before)
            tool("transport", dict(action="locate", at=before["position"]))
            owned = {x["id"] for x in tool("project_overview")["tracks"] if x["name"].startswith("LiveVST_")}
            for tid in reversed(ids):
                if tid in owned:
                    tool("update_track", dict(track=tid, delete=True))
        finally:
            tool("end_changes")
        after = snapshot(tool)
        require(before == after, "restored", [k for k in before if before[k] != after[k]])


if __name__ == "__main__":
    main()
