# SPDX-License-Identifier: Apache-2.0
"""Delivery at different rates and repeated live renders on a populated scratch project."""
import argparse
import math
import os
from pathlib import Path
import struct
import tempfile
import time
import wave

from live_checks import snapshot
from live_test import disposable, tool, ToolError
from wav_samples import left_channel


def tone(path, rate, channels):
    data = b"".join(struct.pack("<h", round(6000*math.sin(math.tau*440*i/rate))) * channels
                    for i in range(rate))
    with wave.open(str(path), "wb") as w:
        w.setparams((channels, 2, rate, 0, "NONE", ""))
        w.writeframes(data)


def matrix(folder):
    for rate in (44100, 48000, 96000):
        for channels in (1, 2):
            path = folder / f"Prüfung 東京 {rate}-{channels}.wav"
            tone(path, rate, channels)
            out = tool("check_delivery", {"files": [str(path)]})["versions"][0]
            assert out["verified"] and out["frames"] == rate and out["sample_rate"] == rate, out
            assert out["channels"] == channels
    print("PASS mono and stereo WAV at 44.1, 48 and 96 kHz on Unicode paths")


def existing(rounds):
    """Render the current locator selection without adding fixtures to an existing project."""
    project = tool("cubase_status")["project"]
    before = snapshot(tool)
    if not any(t.get("parts") for t in before["tracks"]):
        raise RuntimeError("select a populated project for --existing")
    if not 0 < before["locators"]["right_s"] - before["locators"]["left_s"] <= 30:
        raise RuntimeError("choose a short audible locator range of at most 30 seconds")
    window = {"from": before["locators"]["left"], "to": before["locators"]["right"]}
    durations = []
    frames = None
    for _ in range(rounds):
        if tool("cubase_status")["project"]["id"] != project["id"]:
            raise RuntimeError("active project changed")
        start = time.monotonic()
        mix = tool("export_mix", window)
        durations.append(time.monotonic() - start)
        samples, rate = left_channel(mix["file"])
        if frames is None:
            frames = len(samples)
        assert frames and len(samples) == frames and rate == project["sample_rate"]
        assert all(map(math.isfinite, samples)) and max(map(abs, samples)) > 1e-6
        assert snapshot(tool) == before
    print("PASS existing project", len(before["tracks"]), "tracks", frames, "frames", rounds, "renders",
          "first/last seconds", durations[0], durations[-1])


def run(folder, rounds):
    ok, why = disposable(tool("project_overview"), [], tool("get_markers")["markers"])
    if not ok:
        raise RuntimeError(why)
    original = snapshot(tool)
    rate = tool("cubase_status")["project"]["sample_rate"]
    created = []

    def call(method, **args):
        if tool("cubase_status")["project"]["id"] != original["project"]:
            raise RuntimeError("active project changed")
        return tool(method, args)

    def add(kind, label):
        added = call("add_track", type=kind, name=label)
        tid = added["id"]
        created.append(tid)
        if kind == "group" and added.get("undo_steps") == 2:
            previous = {t["id"] for t in original["tracks"]}
            folder_id, = (t["id"] for t in call("project_overview")["tracks"]
                          if t["id"] not in previous and t["type"] == "folder")
            created.insert(0, folder_id)
        return tid

    try:
        # Compare note placement with the independent project read path. Change
        # both values between writes so stale or assumed timing cannot pass.
        midi = add("midi", "Coverage Timing")
        base_tempo, = original["tempo"]
        base_meter, = original["meter"]
        n, d = map(int, base_meter["signature"].split("/"))
        try:
            call("set_time_signature", at=1, numerator=7, denominator=8)
            call("set_tempo", at=1, bpm=97)
            call("write_notes", track=midi, start=3, notes=[dict(pitch=46, start=0, length=1)])
            part, = call("get_notes", track=midi)["parts"]
            assert part["notes"][0]["pos"] == "3.1.1.0", part
            track, = (t for t in call("project_overview")["tracks"] if t["id"] == midi)
            assert abs(track["parts"][0]["start_s"] - 7 * 60 / 97) < .002, track
        finally:
            call("set_tempo", at=1, bpm=base_tempo["bpm"])
            call("set_time_signature", at=1, numerator=n, denominator=d)
        call("write_notes", track=midi, start=7, notes=[dict(pitch=55, start=0, length=1)])
        assert any(note["pitch"] == 55 and note["pos"] == "7.1.1.0"
                   for part in call("get_notes", track=midi)["parts"] for note in part["notes"])
        print("PASS MIDI placement at 97 BPM in 7/8 and after restoring project timing")
        # Keep unrelated content, a muted instrument and a bus present across retries.
        bus = add("group", "Coverage Bus")
        inst = add("instrument", "Coverage Keys")
        call("set_instrument", track=inst, plugin="Retrologue")
        call("write_notes", track=inst, start=1, notes=[dict(pitch=53, start=0, length=1, velocity=70)])
        call("set_mixer", track=inst, mute=True)
        path = folder / "Signal.wav"
        tone(path, rate, 2)
        source = call("import_audio", track_name="Coverage Signal", files=[dict(path=str(path), pos="0s")])["track"]["id"]
        created.append(source)
        call("set_mixer", track=source, output="Coverage Bus")
        call("set_mixer", track=bus, volume_db=-6)
        before = snapshot(tool)
        notes = call("get_notes", track=inst)["parts"]
        reference, _ = left_channel(path)
        durations = []
        for i in range(rounds):
            if i == rounds // 2:
                try:
                    call("set_instrument", track=inst, plugin="Coverage Missing Instrument")
                except ToolError as exc:
                    assert "Coverage Missing Instrument" in str(exc), exc
                else:
                    raise AssertionError("unavailable instrument accepted")
            start = time.monotonic()
            mix = call("export_mix", **{"from": "0s", "to": "1s"})
            durations.append(time.monotonic()-start)
            signal, hz = left_channel(mix["file"])
            assert hz == rate and len(signal) == len(reference) == rate
            peak = max(abs(x - y * 10**(-6/20)) for x, y in zip(signal, reference))
            assert peak < 1e-5, (i, peak)
            assert call("get_notes", track=inst)["parts"] == notes
            assert snapshot(tool) == before
        print("PASS repeated full renders and missing instrument recovery", rounds,
              "first/last seconds", durations[0], durations[-1])
    finally:
        for track in reversed(created):
            row = next(t for t in call("project_overview")["tracks"] if t["id"] == track)
            if row["type"] == "folder" and row.get("child_tracks"):
                raise RuntimeError("unexpected content in the new group folder")
            call("update_track", track=track, delete=True)
        after = snapshot(tool)
        assert after == original, [k for k, v in original.items() if after[k] != v]
        print("PASS cleanup")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--existing", action="store_true", help="repeat a short audible locator range without edits")
    rounds = max(10, int(os.environ.get("CUBASE_MCP_LIVE_ROUNDS", "10")))
    if parser.parse_args().existing:
        existing(rounds)
    else:
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
            matrix(Path(folder))
            run(Path(folder), rounds)
