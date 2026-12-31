# SPDX-License-Identifier: Apache-2.0
"""Focused checks for project and mixer workflows in a new disposable Cubase project."""
import argparse
import json

from live_test import ToolError, disposable, tool


def musical_passage(call, add):
    """Two independent Retrologue parts. Compare the same two bars through a grouped fader edit."""
    window = {"from": 1, "to": 3}
    pair = [add("instrument", role) for role in ("Pulse", "Answer")]
    for track, pitches, offset in zip(pair, [(38, 38, 45, 41), (62, 65, 69, 64)], [0, 0.75]):
        call("set_instrument", track=track, plugin="Retrologue")
        call("create_part", track=track, name="WF-Phrase-" + str(pitches[0]), start=1, end=3)
        call("write_notes", track=track, start=1, notes=[
            dict(pitch=p, start=2 * i + offset, length=0.5, velocity=48 if i == 1 else 82)
            for i, p in enumerate(pitches)])
    call("update_track", tracks=pair, prefix="Duo ")
    found = call("find_tracks", name="Duo WF-", type="instrument")
    assert found["total"] == 2 and {row["id"] for row in found["tracks"]} == set(pair)
    parts = call("find_events", tracks=pair, kind="midi", **window)
    assert parts["total"] == 2, parts
    ids = [row["id"] for row in parts["events"]]
    selected = call("set_selection", parts=ids)
    assert {row["id"] for row in selected["parts"]} == set(ids)
    assert call("project_view", action="zoom_selection", check_only=True)["enabled"]
    assert call("project_view", action="zoom_selection")["executed"]
    notes = call("find_events", tracks=pair, kind="note", pitch=65, velocity_max=50, **window)
    assert notes["total"] == 1 and notes["events"][0]["track_id"] == pair[1], notes
    accent = notes["events"][0]["id"]
    call("edit_notes", changes=[{"id": accent, "velocity": 77}])
    after = call("find_events", tracks=pair, kind="note", **window)
    assert after["total"] == 8 and [n["id"] for n in after["events"] if n["velocity"] == 77] == [accent]
    assert [n["track_id"] for n in after["events"] if n["velocity"] == 48] == [pair[0]]
    print("PASS phrase selection, zoom and isolated accent across two parts")

    call("set_mixer", tracks=pair, volume_db=-15)
    call("set_mixer", track=pair[1], volume_db=-19)
    for track in pair:
        route = call("trace_signal", track=track)
        assert len(route["path"]) >= 2, route
    call("set_insert", tracks=pair, slot=1, plugin="DJ-Eq")
    call("set_plugin_params", track=pair[0], slot=1, params=[dict(name="MidGain", value=-3)])
    slots = dict(track=pair[0], slot=1, to_track=pair[1], to_slot=1)
    diff = call("manage_inserts", action="compare", **slots)["steps"]
    assert any(step["status"] != "same" for step in diff)
    call("manage_inserts", action="copy", **slots)
    assert call("manage_inserts", action="compare", **slots)["steps"] == diff
    call("set_insert", tracks=pair, slot=1, bypass=True)
    call("set_channel_eq", tracks=pair, bands=[dict(band=2, on=True, gain_db=-2)])
    for track in pair:
        assert call("get_inserts", track=track)["inserts"][0]["bypass"]
        band = call("get_channel_strip", track=track, params=False)["eq"]["bands"][1]
        assert band["on"] and band["gain_db"] == -2, band
    print("PASS signal paths, insert preview without writes, shared bypass and channel EQ")

    def render(label):
        clip = call("export_mix", **window)
        ref = {k: clip[k] for k in ("file", "revision")}
        result = call("analyze_audio", **ref, timeline="none")
        assert not result["silent"], label
        level = result["loudness"]["integrated_lufs"]
        print("RENDER", json.dumps(dict(label=label, lufs=level, **ref)))
        return level

    def levels():
        channels = {row["id"]: row for row in call("get_mixer")["channels"]}
        return [channels[t]["volume_db"] for t in pair]

    for track in pair:
        assert not call("analyze_audio", tracks=[track], **window)["silent"]
    baseline = render("before")
    call("begin_changes", name="Trim both parts by 3 dB")
    try:
        change = call("adjust_levels", tracks=pair, volume_delta_db=-3)
    finally:
        call("end_changes")
    assert change["completed"] == 2 and levels() == [-18, -22]
    quiet = render("trim")
    plan = call("revert_changes", change_set=change["change_set"])
    call("revert_changes", change_set=change["change_set"], plan_id=plan["plan_id"], confirm=True)
    assert levels() == [-15, -19]
    restored = render("restored")
    assert abs(baseline - quiet - 3) < 0.6 and abs(restored - baseline) < 0.6
    print("PASS both solo parts audible, relative balance, measured trim and recovery")


def run(musical=False):
    project = tool("cubase_status")["project"]["id"]
    initial = tool("project_overview")
    ok, why = disposable(initial, ["WF-"], tool("get_markers").get("markers", []))
    if not ok or any(row["name"].startswith("WF-") for row in initial["tracks"]):
        raise RuntimeError(why or "use a fresh test project")
    created = []

    def call(method, **args):
        if tool("cubase_status")["project"]["id"] != project:
            raise RuntimeError("active project changed")
        return tool(method, args)

    def add(kind, label):
        track = call("add_track", type=kind, name="WF-" + label)["id"]
        created.append(track)
        return track

    def refuse(method, **args):
        try:
            call(method, **args)
        except ToolError:
            return
        raise AssertionError(f"{method} accepted invalid request")

    try:
        if musical:
            musical_passage(call, add)
            return
        a = add("audio", "A & B")
        midi = add("midi", "Keys")
        b = add("audio", "C")
        pair = [a, b]
        instrument = add("instrument", "Toggle")

        def mixer_ids():
            return {ch["id"] for ch in call("get_mixer")["channels"]}

        def toggle(targets):
            call("set_selection", tracks=targets)
            before = mixer_ids()
            status = call("project_view", action="toggle_disabled", check_only=True)
            assert status["enabled"] and isinstance(status["host_check_enabled"], bool), status
            assert mixer_ids() == before
            result = call("project_view", action="toggle_disabled")
            assert result["executed"] and {row["id"] for row in result["tracks"]} == set(targets), result

        original = mixer_ids()
        assert {a, b, instrument} <= original
        toggle([a])
        assert mixer_ids() == original - {a}
        toggle([a])
        assert mixer_ids() == original
        toggle([a, instrument, midi])
        assert mixer_ids() == original - {a, instrument}
        toggle([a, instrument, midi])
        assert mixer_ids() == original
        print("PASS track disable, re-enable, multi-selection and read-only check")
        assert call("find_tracks", name="WF-", type="audio", empty=True)["total"] == 2
        call("create_part", track=midi, name="WF-Part", start=1, end=3)
        call("write_notes", track=midi, start=1, notes=[dict(pitch=60, velocity=32, length=1, start=0),
                                                       dict(pitch=64, velocity=65, length=1, start=5)])
        notes = call("find_events", kind="note", tracks=[midi], pitch=60, velocity_max=32)
        assert notes["total"] == 1, notes
        parts = call("find_events", name="WF-Part", **{"from": 2, "to": 4})
        assert parts["total"] == 1, parts
        print("PASS track, part and MIDI search")
        selected = call("set_selection", tracks=pair, color="Color 4")
        assert selected["color_requested"] == "Color 4"
        assert set(selected["track_colors"]) == set(pair)
        colors = {r["id"]: r["color"] for r in call("find_tracks", layout=True, limit=1000)["tracks"]}
        assert all(selected["track_colors"][t] == colors[t] for t in pair)
        assert {t["id"] for t in selected["tracks"]} == set(pair)
        selected = call("set_selection", parts=[parts["events"][0]["id"]])
        assert selected["parts"][0]["id"] == notes["events"][0]["part_id"]
        assert call("project_view", action="zoom_full", check_only=True)["enabled"]
        assert call("project_view", action="zoom_full")["executed"]
        call("set_selection", tracks=[b])
        call("project_view", action="up")
        assert call("find_tracks", name="WF-C")["tracks"][0]["index"] < call("find_tracks", name="WF-Keys")["tracks"][0]["index"]
        print("PASS selection, zoom and track order")
        call("update_track", tracks=pair, prefix="Mix ")
        assert call("find_tracks", name="Mix WF-")["total"] == 2
        call("set_mixer", track=a, volume_db=-2)
        refuse("adjust_levels", tracks=[a, a], volume_delta_db=1)
        refuse("adjust_levels", tracks=pair, volume_delta_db=7)
        refuse("set_mixer", tracks=[a, midi], mute=True)
        assert call("get_mixer", track=a)["channels"][0]["volume_db"] == -2
        change = call("adjust_levels", tracks=pair, volume_delta_db=-3)
        assert change["completed"] == 2 and change["change_set"]
        for track, expected in zip(pair, [-5, -3]):
            assert call("get_mixer", track=track)["channels"][0]["volume_db"] == expected
        change_id = change["change_set"]
        preview = call("revert_changes", change_set=change_id)
        call("revert_changes", change_set=change_id, plan_id=preview["plan_id"], confirm=True)
        for track, expected in zip(pair, [-2, 0]):
            assert call("get_mixer", track=track)["channels"][0]["volume_db"] == expected
        bus = call("get_mixer", track=a)["channels"][0]["output"]
        call("set_mixer", tracks=pair, mute=True, output=None)
        assert call("find_tracks", name="Mix WF-", mute=True, output=None)["total"] == 2
        trace = call("trace_signal", track=a)
        assert trace["end"] == "disconnected" and trace["issues"][0]["reason"] == "mute", trace
        assert bus
        call("set_mixer", tracks=pair, mute=False, output=bus)
        assert call("trace_signal", track=b)["path"][-1]["track"] == bus
        print("PASS batch naming, level, mute, routing and diagnosis")
        call("set_channel_eq", tracks=pair, bands=[dict(band=2, on=True, gain_db=-2)])
        before = {row["id"] for row in call("project_overview")["tracks"]}
        group = add("group", "Group")
        folders = [row["id"] for row in call("project_overview")["tracks"]
                   if row["type"] == "folder" and row["id"] not in before]
        if len(folders) == 1:
            created.insert(0, folders[0])
        call("set_send", tracks=pair, slot=1, destination="WF-Group", volume_db=-10, on=True)
        for track in pair:
            assert any("WF-Group" in (s.get("destination") or "") for s in call("get_sends", track=track)["sends"])
        assert call("set_send", tracks=pair, slot=1, destination=None)["completed"] == 2
        call("set_mixer", tracks=pair, output="WF-Group")
        assert call("trace_signal", track=a)["path"][1]["id"] == group
        call("set_mixer", tracks=pair, output=bus)
        print("PASS grouped recovery, sends and routing through group")
        call("set_insert", tracks=pair, slot=1, plugin="DJ-Eq")
        call("set_plugin_params", track=a, slot=1, params=[dict(name="MidGain", value=-12)])
        call("set_insert", tracks=pair, slot=1, bypass=True)
        assert all(call("get_inserts", track=t)["inserts"][0]["bypass"] for t in pair)
        transfer = dict(track=a, slot=1, to_slot=2)
        assert call("manage_inserts", **transfer, action="compare")["steps"]
        assert len(call("get_inserts", track=a)["inserts"]) == 1
        call("manage_inserts", **transfer, action="copy", apply=True)
        assert all(s["status"] == "same" for s in call("manage_inserts", **transfer, action="compare")["steps"])
        refuse("manage_inserts", **transfer, action="move", apply=True)
        call("manage_inserts", action="move", track=a, slot=2, to_slot=3, apply=True, discard=True)
        assert [i["slot"] for i in call("get_inserts", track=a)["inserts"]] == [1, 3]
        call("manage_inserts", action="swap", track=a, slot=3, to_track=b, to_slot=1, apply=True, discard=True)
        assert all(s["status"] == "same" for s in call("manage_inserts", track=a, slot=1, to_track=b, to_slot=1, action="compare")["steps"])
        print("PASS channel EQ, insert bypass, comparison, copy, move and swap")
        folder = add("folder", "Folder")
        call("update_track", tracks=pair, folder=folder)
        assert call("find_tracks", folder="WF-Folder")["total"] == 2
        assert call("set_selection", tracks=[folder])["tracks"][0]["id"] == folder
        assert not call("project_view", action="toggle_disabled", check_only=True)["enabled"]
        refuse("project_view", action="toggle_disabled")
        assert call("project_view", action="fold")["executed"]
        assert call("project_view", action="unfold")["executed"]
        call("update_track", tracks=pair, folder=None)
        print("PASS folder selection, folding and moving tracks")
        locators = call("locators")
        try:
            call("locators", left=1, right=2)
            call("set_selection", parts=[parts["events"][0]["id"]])
            call("project_view", action="key_editor")
            current = call("set_selection", action="cycle_notes")
            assert [note["pitch"] for note in current["notes"]] == [60], current
            print("PASS MIDI cycle selection")
        finally:
            call("locators", left=locators["left"], right=locators["right"])
    finally:
        for track in reversed(created):
            call("update_track", track=track, delete=True)
        assert {t["id"] for t in initial["tracks"]} == {t["id"] for t in call("project_overview")["tracks"]}
        print("PASS cleanup")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--musical", action="store_true", help="Run the two-part Retrologue render test instead")
    run(parser.parse_args().musical)
