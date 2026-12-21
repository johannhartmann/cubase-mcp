#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Opt-in live test. The default only reads an open Cubase 16 project.
--exercise writes to a saved, empty scratch project named MCP-Windows.
It leaves the test material in that project and never saves it.
"""
import argparse
import json
from pathlib import Path
import math
import struct
import subprocess
import tempfile
import urllib.request
import wave


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bridge", default="build/win/bin/cubase-mcp-stdio.exe")
    parser.add_argument("--exercise", action="store_true")
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    client = subprocess.Popen([args.bridge, "--cubase", "16"], stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, text=True, encoding="utf-8")
    report = {"calls": []}
    sequence = 0

    def request(method, params, http=False):
        nonlocal sequence
        sequence += 1
        data = json.dumps(dict(jsonrpc="2.0", id=sequence, method=method, params=params))
        if http:
            req = urllib.request.Request("http://127.0.0.1:7720/mcp", data.encode(),
                                         {"Content-Type": "application/json",
                                          "Accept": "application/json, text/event-stream"})
            with urllib.request.urlopen(req, timeout=30) as response:
                reply = json.load(response)
        else:
            print(data, file=client.stdin, flush=True)
            while True:
                line = client.stdout.readline()
                require(line, "Bridge closed before returning a result")
                reply = json.loads(line)
                if "id" in reply:
                    break
        require(reply.get("id") == sequence and "result" in reply, str(reply)[:500])
        result = reply["result"]
        require(not result.get("isError"), str(result.get("content"))[:500])
        return result

    def call(name, /, **kwargs):
        result = request("tools/call", {"name": name, "arguments": kwargs})["structuredContent"]
        report["calls"].append(name)
        return result

    def scratch():
        status = call("cubase_status")
        project = status["project"]
        require(status["cubase"]["pid"] == pid and project.get("id") == project_id
                and project["name"] == "MCP-Windows" and project["count"] == 1,
                "The test project must be the only open project")

    def render():
        mix = call("export_mix", **{"from": "1.1.1.0", "to": "2.1.1.0"})
        level = call("analyze_audio", file=mix["file"])["level"]
        return level["peak_dbfs"]

    try:
        request("initialize", dict(protocolVersion="2025-11-25", capabilities={},
                                   clientInfo=dict(name="WindowsLiveTest", version="1")))
        tools = {t["name"] for t in request("tools/list", {})["tools"]}
        require(tools == {t["name"] for t in request("tools/list", {}, http=True)["tools"]},
                "HTTP and stdio catalogs differ")
        require({"get_notes", "write_notes", "get_mixer", "export_mix", "save_project",
                 "get_recording_setup", "set_recording_setup"} <= tools, "Incomplete catalog")
        status = call("cubase_status")
        require(status["connected"] and status["cubase"]["major"] == 16
                and status["cubase"]["entry"] == "project" and status["project"]["open"]
                and status["host_interfaces"]["IProjectPluginHost"], "Activate the project plug-in")
        pid = status["cubase"]["pid"]
        project_id = status["project"]["id"]
        report.update(version=status["cubase"]["version"], tool_count=len(tools))
        overview = call("project_overview")
        for tool in ("get_selection", "get_markers", "get_mixer", "locators", "get_events"):
            call(tool)
        # A working first save used to hide a missing writeProject mapping.
        # Check the complete feature dependencies, including unused proxy slots.
        features = {f["id"]: f for f in call("diagnostics")["features"]}
        report["features"] = {name: feature["status"] for name, feature in features.items()}
        require({"recording", "save"} <= features.keys(), "Missing recording or save diagnostics")
        for name, feature in features.items():
            require(not feature.get("missing") and feature["status"] not in ("partial", "unavailable"),
                    f"{name}: {feature.get('reason')}")
        click = call("get_recording_setup")["metronome"]
        require({"on", "while_recording", "while_playing", "count_in", "count_in_bars"} <= click.keys(),
                "Incomplete metronome settings")
        call("transport", action="position")
        if args.exercise:
            scratch()
            require(all(t["type"] in ("folder", "input", "output") for t in overview["tracks"]),
                    "Start with an empty project")
            require(overview["tempo"][0]["bpm"] == 120, "Use a 120 bpm project")
            track = call("add_track", type="midi", name="MCP MIDI 16")["id"]
            pitches = [60, 64, 67, 72]
            call("write_notes", track=track, start="1.1.1.0",
                 notes=[dict(start=i, pitch=p, length=.75, velocity=87+i) for i, p in enumerate(pitches)])
            notes = call("get_notes", track=track)["parts"][0]["notes"]
            require([n["pitch"] for n in notes] == pitches, "Wrong MIDI notes")
            call("edit_notes", changes=[dict(id=notes[0]["id"], velocity=91)])
            require(call("get_notes", track=track)["parts"][0]["notes"][0]["velocity"] == 91,
                    "Note edit did not persist")
            call("analyze_timing", track=track)
            call("analyze_harmony", tracks=[track])
            call("write_markers", add=[dict(name="MCP Start", pos="1.1.1.0")])
            require(call("get_markers")["markers"][0]["name"] == "MCP Start", "Missing marker")
            call("write_controllers", track=track, start="1.1.1.0",
                 events=[dict(start=0, controller=1, value=50)])
            require(call("get_controllers", track=track)["count"] == 1, "Missing CC")
            scratch()
            call("undo", steps=1)
            require(call("get_controllers", track=track)["count"] == 0, "Undo failed")
            call("set_tempo", bpm=112)
            try:
                require(call("project_overview")["tempo"][0]["bpm"] == 112, "Tempo change failed")
            finally:
                scratch()
                call("set_tempo", bpm=120)
            signal = Path(tempfile.mkdtemp(prefix="cubase-mcp-")) / "signal.wav"
            with wave.open(str(signal), "wb") as w:
                w.setparams((1, 2, 48000, 48000, "NONE", "none"))
                w.writeframes(b"".join(struct.pack("<h", int(2000*math.sin(2*math.pi*440*i/48000)))
                                       for i in range(48000)))
            audio = call("import_audio", files=[dict(path=str(signal), pos="1.1.1.0")],
                         track_name="MCP Signal")["track"]["id"]
            call("get_inserts", track=audio)
            call("get_sends", track=audio)
            initial = render()
            scratch()
            try:
                call("set_mixer", track=audio, volume_db=-6)
                lowered = render()
            finally:
                scratch()
                call("set_mixer", track=audio, volume_db=0)
            restored = render()
            report["peaks_dbfs"] = [initial, lowered, restored]
            require(abs(initial - lowered - 6) < .2 and abs(initial - restored) < .2,
                    "The rendered level did not follow the fader")
        report["passed"] = True
    finally:
        client.stdin.close()
        client.wait(timeout=10)
        output = json.dumps(report, indent=2)
        print(output)
        if args.report:
            args.report.write_text(output + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
