# SPDX-License-Identifier: Apache-2.0
"""Live linked audio edits on a disposable 48 kHz Cubase project with linear fades."""
import hashlib
import math
from pathlib import Path
import random
import struct
import tempfile
import wave

from live_audio_comp import RATE, read_wav
from live_test import disposable, tool, ToolError


def write_stereo(path, values):
    with wave.open(str(path), "wb") as w:
        w.setparams((2, 2, RATE, 0, "NONE", ""))
        w.writeframes(b"".join(struct.pack("<hh", x, x) for x in values))


def microphones(folder):
    rng = random.Random(136)
    signal = [rng.randrange(-6500, 6501) for _ in range(3*RATE)]
    delay = 37
    paths = [folder / f"CleanupMic{i}.wav" for i in (1, 2)]
    write_stereo(paths[0], signal)
    write_stereo(paths[1], [0]*delay + signal[:-delay])
    return paths


def request(inv, regions, fade=96):
    return dict(project_id=inv["project_id"], revision=inv["revision"], tracks=inv["tracks"],
                sources=[e["id"] for e in inv["events"]], regions=regions,
                crossfade_samples=fade, curve="cubase_default")


def reject(call, args):
    try:
        call("edit_audio_regions", **args, apply=True)
    except ToolError as exc:
        print("Rejected", str(exc).splitlines()[0])
        return
    raise AssertionError("an invalid batch was committed")


def render(call, track, end=3):
    result = call("export_mix", tracks=[track], **{"from": "0s", "to": f"{end}s"})
    rate, audio = read_wav(result["file"])
    assert rate == RATE and len(audio[0]) == round(end*RATE)
    return audio[0]


def verify_curve(original, printed, regions, fade):
    expected = list(original)
    reduced = 10**(-18/20)
    for r in regions:
        a, b = r["start"], r["end"]
        for i in range(a-fade//2, b+fade//2):
            mix = min(1., (i-a+fade//2)/fade, (b+fade//2-i)/fade)
            expected[i] *= 1 + (reduced-1)*mix
    peak = max(abs(x-y) for x, y in zip(expected, printed))
    print("linear curve peak error", peak)
    assert peak < 1e-6


def exercise(call, ids, paths):
    def read():
        return call("get_audio_takes", tracks=ids)

    def state():
        return [call("trace_signal", track=t) for t in ids]

    hashes = [hashlib.sha256(p.read_bytes()).digest() for p in paths]
    before = read()
    assert len(before["events"]) == 2 and before["sample_rate"] == RATE
    assert all(e["start"] == 0 and e["end"] == 3*RATE for e in before["events"])
    regions = [dict(start=503+1400*i, end=1107+1400*i, gain_db=-18) for i in range(100)]
    args = request(before, regions)
    reference = [render(call, t) for t in ids]
    assert max(abs(x-y) for x, y in zip(reference[0][:-37], reference[1][37:])) < 1e-7
    routing = state()
    empty = call("edit_audio_regions", **dict(args, regions=[]), apply=True)
    assert empty["unchanged"] and not empty["applied"] and read() == before
    preview = call("edit_audio_regions", **args)
    assert not preview["applied"] and len(preview["slices"]) == 402 and read() == before
    reject(call, dict(args, project_id="other"))
    reject(call, dict(args, sources=[args["sources"][0], "missing"]))
    reject(call, dict(args, regions=[dict(start=13, end=300, gain_db=-18)]))
    assert read() == before
    result = call("edit_audio_regions", **args, apply=True)
    assert result["verified"] and len(result["actual"]) == 402
    after = read()
    assert result["after_revision"] == after["revision"]
    reject(call, args)
    assert after == read()
    maps = [[(e["start"], e["end"], e["offset"], e["fade_in"], e["fade_out"])
             for e in result["actual"] if e["track_id"] == t] for t in ids]
    assert len(maps[0]) == 201 and maps[0] == maps[1]
    printed = [render(call, t) for t in ids]
    for x, y in zip(reference, printed):
        verify_curve(x, y, regions, args["crossfade_samples"])
    # The same project-time gain envelope preserves the microphone delay.
    for region in regions:
        a, b = region["start"]+50, region["end"]-50
        assert max(abs(x-y) for x, y in zip(printed[0][a:b-37], printed[1][a+37:b])) < 1e-7
    assert hashes == [hashlib.sha256(p.read_bytes()).digest() for p in paths]
    assert state() == routing and after == read()
    call("undo", steps=result["recovery"]["undo_steps"])
    assert read() == before and [render(call, t) for t in ids] == reference
    print("PASS 100 linked regions, delay, source hashes, mixer and sample-exact undo")


def isolated_print(call, source, path):
    monitor = call("add_track", type="audio", name="CleanupPrint")["id"]
    try:
        tracks = [monitor, source]
        row = next(t for t in call("project_overview")["tracks"] if t["id"] == source)
        call("update_events", changes=[dict(id=row["parts"][0]["id"], volume_db=-6)])
        call("set_mixer", track=source, volume_db=-12)
        call("set_mixer", track=monitor, automation_read=False)
        before = call("get_audio_takes", tracks=tracks)
        event, = before["events"]
        start, end = 12000, 60000
        args = dict(tracks=tracks, project_id=before["project_id"], revision=before["revision"],
                    segments=[dict(event=event["id"], start=start, end=end)])
        reference = read_wav(str(path))[1][0][start:end]
        for mode, gain in (("clip", 1), ("event", 10**(-6/20))):
            result = call("read_event_audio", mode=mode, **args)
            rate, audio = read_wav(result["file"])
            assert result["mode"] == mode and result["restored"] and result["track"] == monitor
            assert result["source_revision"] == before["revision"] and result["project_id"] == before["project_id"]
            assert (result["start"], result["end"], result["offset"]) == (start, end, start)
            assert rate == RATE and len(audio) == 2
            for channel in audio:
                assert len(channel) == len(reference)
                assert max(abs(x - y * gain) for x, y in zip(channel, reference)) < 1e-6
            assert call("get_audio_takes", tracks=tracks) == before
        call("set_mixer", track=monitor, volume_db=-3)
        try:
            call("read_event_audio", **args)
        except ToolError as exc:
            assert "unity" in str(exc), exc
        else:
            raise AssertionError("non-unity print path accepted")
        assert call("get_audio_takes", tracks=tracks) == before
        print("PASS isolated clip and event samples, offset, channel isolation, dirty path and restoration")
    finally:
        call("update_track", track=monitor, delete=True)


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
        paths = microphones(Path(folder))
        ids = []
        try:
            for p in paths:
                call("import_audio", track_name=p.stem, files=[dict(path=str(p), pos="0s")])
                rows = call("find_tracks", name=p.stem)["tracks"]
                tid, = (r["id"] for r in rows if r["name"] == p.stem)
                ids.append(tid)
            exercise(call, ids, paths)
            isolated_print(call, ids[0], paths[0])
        finally:
            for tid in reversed(ids):
                call("update_track", track=tid, delete=True)


if __name__ == "__main__":
    run()
