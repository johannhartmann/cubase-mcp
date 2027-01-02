# SPDX-License-Identifier: Apache-2.0
"""Live sample-level audio comp test. Requires a disposable 48 kHz project
with a clean stereo path and linear Cubase crossfade defaults.
"""
import hashlib
import math
from pathlib import Path
import struct
import sys
import tempfile
import time
import wave

from live_test import disposable, stream_call, tool, ToolError

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / ".agents/skills/cubase-listening/scripts"))
from listen import read_wav  # noqa: E402

RATE = 48000


def signal(path, frequency):
    with wave.open(str(path), "wb") as w:
        w.setparams((1, 2, RATE, 0, "NONE", ""))
        w.writeframes(b"".join(struct.pack("<h", round(6000 * math.sin(math.tau * frequency * n / RATE)))
                              for n in range(6 * RATE)))


def compare(file, reference, spans, overlap):
    rate, audio = read_wav(str(file))
    assert rate == RATE and len(audio[0]) == spans[-1]["end"]
    inputs = [read_wav(str(f))[1][0] for f in reference]
    cuts = [s["end"] for s in spans[:-1]]
    # Fit one constant mono-to-stereo gain, with no delay compensation.
    source = inputs[0][:rate]
    gain = sum(x*y for x, y in zip(audio[0], source)) / sum(x*x for x in source)
    assert 0.1 < gain <= 2
    peak = [0., 0.]
    for i, x in enumerate(audio[0]):
        edge = next((k for k, cut in enumerate(cuts) if cut-overlap//2 <= i < cut+overlap//2), None)
        if edge is None:
            expected = inputs[sum(i >= cut for cut in cuts)][i]
        else:
            alpha = (i - cuts[edge] + overlap//2) / overlap
            expected = (1-alpha)*inputs[edge][i] + alpha*inputs[edge+1][i]
        index = int(edge is not None)
        peak[index] = max(peak[index], abs(x - gain*expected))
    print("outside/overlap peak errors", peak)
    assert peak[0] < 1e-6 and peak[1] < 1e-4


def exercise(call, ids, paths, events):
    def read():
        return call("get_audio_takes", tracks=ids)

    def state():
        channels = call("get_mixer")["channels"]
        return ([(r["id"], r["mute"], r["solo"]) for r in channels],
                call("get_selection"), call("transport", action="position")["position_s"])

    inventory = read()
    assert inventory["sample_rate"] == RATE and len(inventory["events"]) == 8
    if len(ids) == 1:
        assert len({e["lane"] for e in inventory["events"]}) == 8
    hashes = [hashlib.sha256(p.read_bytes()).digest() for p in paths]
    candidates = [1, 2, 6]
    spans = [dict(event=events[take], start=i*2*RATE, end=(i+1)*2*RATE)
             for i, take in enumerate(candidates)]
    request = dict(tracks=ids, project_id=inventory["project_id"], revision=inventory["revision"])
    before = state()
    preview = dict(**request, segments=spans[1:2])
    audition = call("preview_audio_take", **preview)
    assert audition["restored"] and read() == inventory and state() == before
    progress, result = stream_call("preview_audio_take", preview, token="comp-cancel", close_after_events=1)
    assert progress and result == "closed"
    # Closing the client socket does not wait for Cubase to undo the temporary edit.
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        if read() == inventory and state() == before:
            break
        time.sleep(0.05)
    assert read() == inventory and state() == before
    request.update(segments=spans, crossfade_samples=4800)
    plan = call("apply_audio_comp", **request)
    assert not plan["applied"] and read() == inventory
    if len(ids) == 1:
        assert plan["promote"] and not plan["mute_sources"]
        assert plan["priority"] > max(event["priority"] for event in inventory["events"])
    result = call("apply_audio_comp", apply=True, **request)
    assert result["verified"] and len(result["actual"]) == len(spans)
    for expected, actual in zip(plan["slices"], result["actual"]):
        assert all(actual[k] == expected[k] for k in ("start", "end", "offset", "fade_in", "fade_out"))
    after = read()
    # Check the winner at the center of each phrase independently of the edit receipt.
    for span, actual in zip(spans, result["actual"]):
        mid = (span["start"] + span["end"]) // 2
        audible = [r["active"] for r in after["intervals"] if r["start"] <= mid < r["end"]]
        assert audible == [actual["id"]], audible
    assert result["after_revision"] == after["revision"]
    try:
        call("apply_audio_comp", apply=True, **request)
    except ToolError as exc:
        assert "stale" in str(exc), exc
    else:
        raise AssertionError("repeated commit succeeded")
    assert read() == after
    audio = call("export_mix", tracks=ids, **{"from": "0s", "to": "6s"})
    compare(audio["file"], [paths[i] for i in candidates], spans, 4800)
    assert [hashlib.sha256(p.read_bytes()).digest() for p in paths] == hashes
    assert read() == after
    call("undo", steps=result["recovery"]["undo_steps"])
    assert read() == inventory and state() == before


def run():
    project = tool("cubase_status")["project"]["id"]
    ok, why = disposable(tool("project_overview"), [], tool("get_markers").get("markers", []))
    if not ok:
        raise RuntimeError(why)

    def call(method, **args):
        if tool("cubase_status")["project"]["id"] != project:
            raise RuntimeError("active project changed")
        return tool(method, args)

    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
        for separate in (False, True):
            paths, created = [], []
            prefix = "CompTrack" if separate else "CompLane"
            for i, hz in enumerate((259, 331, 427, 559, 643, 751, 857, 929), 1):
                path = Path(folder) / f"{prefix}{i}.wav"
                signal(path, hz)
                paths.append(path)
            try:
                for path in paths:
                    call("import_audio", track_name=path.stem, files=[dict(path=str(path), pos="0s")])
                    tracks = call("find_tracks", name=path.stem)["tracks"]
                    tid, = (r["id"] for r in tracks if r["name"] == path.stem)
                    created.append(tid)
                    if not separate and tid != created[0]:
                        event, = call("get_audio_takes", tracks=[tid])["events"]
                        call("edit_arrangement", op="move", ids=[event["id"]], track=created[0])
                if separate:
                    lead = call("duplicate_track", track=created[0], parts=False, name="Comp Lead")
                    created.append(lead["id"])
                    ids = [created[-1], *created[:-1]]
                else:
                    ids = created[:1]
                    call("set_selection", tracks=ids)
                    for name in ("Lane Display Type", "Clean Up Lanes"):
                        assert call("run_command", category="Edit", name=name)["executed"]
                rows = call("get_audio_takes", tracks=ids)["events"]
                by_name = {r["name"]: r["id"] for r in rows}
                exercise(call, ids, paths, [by_name[p.stem] for p in paths])
                print("PASS", "separate tracks" if separate else "native lanes")
            finally:
                for track in reversed(created):
                    call("update_track", track=track, delete=True)


if __name__ == "__main__":
    run()
