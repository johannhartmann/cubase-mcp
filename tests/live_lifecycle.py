# SPDX-License-Identifier: Apache-2.0
"""Interactive persistence test. Start in a NEW empty unsaved project under
cubase-mcp-scratch. Open the printed copy when prompted. Keep both projects
and their media together until Cubase is closed. No existing files are replaced.
"""
from pathlib import Path
import tempfile
import time
import urllib.error

from live_resilience import tone
from live_test import disposable, tool, ToolError
from wav_samples import left_channel


def verify(names, rate):
    rows = {r["name"]: r["id"] for r in tool("project_overview")["tracks"]}
    assert names.keys() <= rows.keys()
    parts = tool("get_notes", {"track": rows["Persistence MIDI"]})["parts"]
    assert sorted(n["pitch"] for p in parts for n in p["notes"]) == [43, 62, 70]
    channel, = tool("get_mixer", {"track": rows["Persistence Audio"]})["channels"]
    assert abs(channel["volume_db"] + 6) < .05
    mix = tool("export_mix", {"from": "0s", "to": "1s"})
    data, hz = left_channel(mix["file"])
    assert hz == rate == len(data)
    assert .08 < max(data) < .1, max(data)
    return data


def run():
    project = tool("cubase_status")["project"]
    dry = tool("save_project", {"dry_run": True})
    folder = Path(dry.get("project_folder") or ".").resolve()
    ok, why = disposable(tool("project_overview"), [], tool("get_markers")["markers"])
    if (not ok or project["count"] != 1 or dry["file"] or not dry.get("project_folder")
            or "cubase-mcp-scratch" not in folder.parts[-2:]):
        raise RuntimeError(why or "use one new unsaved project in cubase-mcp-scratch")

    def call(name, args=None):
        if tool("cubase_status")["project"]["id"] != project["id"]:
            raise RuntimeError("active project changed during setup")
        return tool(name, args)

    assets = Path(tempfile.mkdtemp(prefix="Persistence-", dir=folder))
    signal = assets / "Prüfung.wav"
    rate = project["sample_rate"]
    tone(signal, rate, 2)
    audio = call("import_audio", {"track_name": "Persistence Audio", "files": [{"path": str(signal), "pos": "0s"}]})
    names = {"Persistence Audio": audio["track"]["id"],
             "Persistence MIDI": call("add_track", {"type": "midi", "name": "Persistence MIDI"})["id"]}
    call("set_mixer", {"track": names["Persistence Audio"], "volume_db": -6})
    call("locators", {"left": 1, "right": 2})
    call("write_notes", {"track": names["Persistence MIDI"], "start": 2, "notes": [
        {"pitch": pitch, "start": 0, "length": 1, "velocity": 63} for pitch in (43, 62, 70)]})
    first = call("save_project", {"path": assets.name})
    assert first["did"] == "first_save" and Path(first["file"]).is_file()
    before = verify(names, rate)
    copy = call("save_project", {"copy": True, "path": str(folder / (assets.name + " copy.cpr"))})
    assert copy["saved"] and copy["file"] == first["file"] and Path(copy["path"]).is_file()
    layout = [{"id": names["Persistence MIDI"], "name": "Stale edit"}]
    pending = call("update_track", {"project_id": project["id"], "layout": layout})
    assert pending["revision"]
    cursor = call("get_events", {"limit": 1})["cursor"]
    print("ACTION Open and activate this copy in Cubase within 165 seconds:", copy["path"], flush=True)
    deadline = time.monotonic() + 165
    opened = set()
    while not opened and time.monotonic() < deadline:
        change = tool("wait_for_event", {"cursor": cursor, "timeout_s": max(1, int(deadline - time.monotonic())),
                                         "types": ["project.opened"]})
        if change.get("timed_out"):
            break
        cursor = change["cursor"]
        opened.update(e["project"]["id"] for e in change["events"] if e["type"] == "project.opened")
        opened.discard(project["id"])
    assert opened, "no activation event for a different project"
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        try:
            current = tool("cubase_status")["project"]
            target = tool("save_project", {"dry_run": True})
            if (current.get("id") in opened and target.get("file")
                    and Path(target["file"]).samefile(copy["path"]) and not (target.get("cannot") or "").startswith("a dialog")):
                break
        except (ToolError, urllib.error.URLError, FileNotFoundError):
            pass
        time.sleep(1)
    else:
        raise TimeoutError("expected copied project did not become active")
    try:
        tool("update_track", {"project_id": project["id"], "layout": layout, "revision": pending["revision"]})
    except ToolError as exc:
        assert "project changed" in str(exc).lower(), exc
    else:
        raise AssertionError("a stale edit was accepted in another project")
    assert before == verify(names, rate)
    print("PASS save, activate copy, project event, stale edit refusal, MIDI, mixer and identical WAV samples")


if __name__ == "__main__":
    run()
