# SPDX-License-Identifier: Apache-2.0
"""Delivery at different rates and repeated live renders on a populated scratch project."""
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
        tid = call("add_track", type=kind, name=label)["id"]
        created.append(tid)
        return tid

    try:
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
            call("update_track", track=track, delete=True)
        assert snapshot(tool) == original
        print("PASS cleanup")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
        matrix(Path(folder))
        run(Path(folder), max(10, int(os.environ.get("CUBASE_MCP_LIVE_ROUNDS", "10"))))
