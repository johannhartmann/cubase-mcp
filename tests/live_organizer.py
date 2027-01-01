# SPDX-License-Identifier: Apache-2.0
"""Live organizer acceptance test in a disposable Cubase project."""
from live_test import tool, ToolError, disposable


def run():
    initial = tool("project_overview")
    ok, why = disposable(initial, [], tool("get_markers").get("markers", []))
    if not ok:
        raise RuntimeError(why)
    project = tool("cubase_status")["project"]["id"]
    created = []

    def call(method, **args):
        if tool("cubase_status")["project"]["id"] != project:
            raise RuntimeError("active project changed")
        return tool(method, args)

    def add(kind, label):
        track = call("add_track", type=kind, name="Layout " + label)["id"]
        created.append(track)
        return track

    def inventory():
        result = call("find_tracks", layout=True, limit=1000)
        rows = {r["id"]: r for r in result["tracks"]}
        assert result["total"] == len(rows) and result["project_id"] == project
        return rows

    def plan(batch):
        return call("update_track", project_id=project, layout=batch)

    def apply(batch, preview):
        result = call("update_track", project_id=project, layout=batch, revision=preview["revision"])
        assert result.get("verified"), [x for x in result["steps"] if not x.get("verified")][:2]
        return result

    def activate(track, state):
        return call("project_view", action="toggle_disabled", tracks=[track], project_id=project, active=state)

    def selection():
        return [r["id"] for r in call("get_selection")["tracks"]]

    try:
        roots = [add("folder", name) for name in ("Drums", "Bass", "Guitars", "Singers")]
        vocals = [add("folder", "Vocals") for _ in range(2)]
        for t, parent in zip(vocals, roots[-2:]):
            call("update_track", track=t, folder=parent)
        destinations = roots[:3] + vocals
        example = add("midi", "Sorted")
        selected = call("set_selection", tracks=[example], color="Color 4")
        color = inventory()[example]["color"]
        assert color is not None and selected["track_colors"][example] == color
        palette = call("find_tracks", layout=True, palette=True)["saved_palette"]
        if palette:
            assert any(r["name"] == "Color 4" and r["color"] == color for r in palette)
            assert selected["color_verified"]
            print("PASS saved palette matches live assignment", len(palette), hex(color))
        families = ("Drums", "Bass", "Guitars", "Backing Vocals", "Lead Vocals")
        tracks = [add("midi", families[i % 5] + " Take") for i in range(101)]
        call("write_notes", track=tracks[0], start=1,
             notes=[dict(pitch=36, velocity=65, length=1, start=0)])
        reference = add("audio", "Reference")
        unknown = add("midi", "Unknown")
        inactive = add("midi", "Inactive")
        call("set_selection", tracks=[tracks[0]])
        preview = call("project_view", action="toggle_disabled", tracks=[inactive], project_id=project,
                       active=False, check_only=True)
        assert not preview["executed"] and preview["targets"] == [inactive]
        assert inventory()[inactive]["active"] is True and selection() == [tracks[0]]
        assert activate(inactive, False)["verified"]
        assert not activate(inactive, False)["executed"]
        assert selection() == [tracks[0]]
        before = inventory()
        assert before[inactive]["active"] is False
        assert before[reference]["index"] > 100 and len(call("find_tracks")["tracks"]) == 100
        expected = [dict(id=t, name=f"Layout {families[i % 5]} {i // 5:02}", parent_id=destinations[i % 5],
                         position=1 + i // 5 + int(i % 5 == 2), color=color) for i, t in enumerate(tracks)]
        # The Guitars folder already contains a nested Vocals folder.
        first, second = expected[:64], expected[64:]
        baseline = call("get_mixer")["channels"]
        route = call("trace_signal", track=reference)
        def events():
            return call("find_events", tracks=[tracks[0]], kind="note")["events"]
        notes = events()
        assert len(notes) == 1
        preview = plan(first)
        try:
            call("update_track", project_id="other", layout=first, revision=preview["revision"])
        except ToolError as e:
            assert "project changed" in str(e)
        else:
            raise AssertionError("foreign project accepted")
        assert before == inventory()
        change_set = call("begin_changes", name="Organize session like the sorted tracks")["change_set"]
        try:
            apply(first, preview)
            apply(second, plan(second))
        finally:
            call("end_changes")
        now = inventory()
        for row in expected:
            assert all(now[row["id"]][k] == v for k, v in row.items()), (row, now[row["id"]])
        for track in (reference, unknown, inactive):
            for key in ("name", "parent_id", "active", "color"):
                assert now[track][key] == before[track][key]
        assert selection() == [tracks[0]]
        assert call("trace_signal", track=reference) == route
        current = events()
        assert len(current) == 1
        for key in ("pitch", "velocity", "part_id", "start"):
            assert current[0][key] == notes[0][key]
        assert not plan(first)["steps"] and not plan(second)["steps"]
        assert {r["id"]: r for r in baseline} == {r["id"]: r for r in call("get_mixer")["channels"]}
        print("PASS 101 targets, duplicate names, nested folders, palette, activation, selection, mixer, repeat")
        call("revert_changes", change_set=change_set)
        call("revert_changes", change_set=change_set, confirm=True)
        assert inventory() == before
        print("PASS named recovery")
        completed = apply(first, plan(first))
        pending = plan(second)
        interrupted = inventory()
        # Simulate an intervening user command, separate from both batches.
        call("update_track", track=tracks[-1], name="Layout Manual")
        try:
            apply(second, pending)
        except ToolError as e:
            assert "stale" in str(e)
        else:
            raise AssertionError("manual rename overwritten")
        current = inventory()
        conflicts = [r["id"] for r in second if current[r["id"]] != interrupted[r["id"]]]
        assert conflicts == [tracks[-1]]
        safe = [r for r in second if r["id"] not in conflicts]
        resumed = apply(safe, plan(safe))
        assert not plan(first)["steps"] and not plan(safe)["steps"]
        assert inventory()[tracks[-1]]["name"] == "Layout Manual"
        print("PASS stale preview refused, resumed around pending rename")
        call("update_track", track=tracks[0], name="Layout Keep")
        for batch in (resumed, completed):
            snapshot = inventory()
            inverse = []
            for step in batch["steps"]:
                old, actual = step["before"], snapshot[step["after"]["id"]]
                restore = {k: v for k, v in old.items() if actual[k] == step["after"][k]}
                if len(restore) > 1:
                    inverse.append(restore)
            apply(inverse, plan(inverse))
        before[tracks[0]]["name"] = "Layout Keep"
        before[tracks[-1]]["name"] = "Layout Manual"
        assert inventory() == before
        print("PASS recovery preserves both later edits")

        # A to 3 with B pinned in place must yield C, B, A.
        audio = [add("audio", label) for label in ("A", "B", "C")]
        for track in audio:
            call("update_track", track=track, folder=roots[0])
        def order():
            return [r["id"] for r in inventory().values() if r["parent_id"] == roots[0]]
        a, b, c = order()
        source = call("trace_signal", track=a)
        reorder = [dict(id=a, position=3), dict(id=b, position=2)]
        result = apply(reorder, plan(reorder))
        assert order() == [c, b, a]
        assert source == call("trace_signal", track=a)
        assert call("update_track", **result["restore_layout"])["verified"]
        assert order() == [a, b, c]
        print("PASS pinned sibling, audio signal path and immediate recovery")
        prior_selection = selection()
        assert activate(inactive, True)["verified"]
        assert inventory()[inactive]["active"] is True and selection() == prior_selection
        print("PASS explicit reactivation restores the previous selection")
    finally:
        remaining = inventory()
        for track in reversed(created):
            if track in remaining:
                call("update_track", track=track, delete=True)


if __name__ == "__main__":
    run()
