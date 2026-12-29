# SPDX-License-Identifier: Apache-2.0
"""Negative controls for the live test harness. No connection to Cubase."""
import json
import math
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch
import live_checks as c
import live_test as live


class Checks(unittest.TestCase):
    def test_instrument_limits(self):
        from live_instrument_scale import performance, LIMITS_MS
        first = dict(add_track=130, write_notes=15, total=588)
        last = dict(add_track=744, write_notes=288, total=1527)
        slow = performance([first]*140 + [last]*10, [60, 267])
        self.assertEqual(set(slow), set(LIMITS_MS))
        self.assertTrue(all(v > LIMITS_MS[k] for k, v in slow.items()))
        normal = performance([first]*149 + [last], [60, 55])
        self.assertTrue(all(v < LIMITS_MS[k] for k, v in normal.items()))

    def test_assistant_review_requires_no_delivery_or_content_change(self):
        status = {"armed": True, "reviews_delivered": 0}
        r = {"state": "idle", "events": {"assistant_edits_ignored": 1}, "baseline_updated": "updated"}
        self.assertTrue(c.assistant_edit_ignored(r, status))
        r.update(state="nothing_confirmed", fresh_parts=[], changed_parts=[])
        self.assertTrue(c.assistant_edit_ignored(r, status))
        for change in ({"state": "ready"}, {"state": "recording"}, {"events": {"assistant_edits_ignored": 0}},
                       {"removed_parts": ["x"]}, {"fresh_parts": ["x"]}, {"changed_parts": ["x"]},
                       {"analyses": {"harmony": {}}}, {"baseline_updated": None}):
            self.assertFalse(c.assistant_edit_ignored(dict(r, **change), status))
        self.assertFalse(c.assistant_edit_ignored(r, dict(status, reviews_delivered=1)))

    def test_select(self):
        with patch.object(live, "ONLY", ["typo"]), patch.object(live, "tool") as call:
            with self.assertRaises(ValueError):
                live.main()
            call.assert_not_called()
        self.assertEqual(c.plan(live.__file__, ["revoice"], set()), {"import_audio", "revoice"})
        self.assertFalse(c.plan(live.__file__, None, live.ON_REQUEST) & live.ON_REQUEST)

    def test_automation_subset_has_its_own_effects_and_cleanup(self):
        for name in ("gestures", "automation_write_switch", "send_plugin_lanes"):
            self.assertEqual(c.plan(live.__file__, [name], set()),
                             {"import_audio", "automation_targets", name, "automation_cleanup"})

    def test_step_failure_keeps_accounting_and_stops_dependents(self):
        def fail():
            live.created.append("owned")
            raise live.ToolError("host refused")

        with patch.object(live, "planned", {"first", "next"}), patch.object(live, "executed", {}), \
                patch.object(live, "created", ["shared"]), patch.object(live, "tool") as call:
            with self.assertRaisesRegex(RuntimeError, "host refused"):
                live.step("first", fail)
                live.step("next", lambda: None)
            self.assertEqual(live.executed, {"first": "failed"})
            self.assertEqual(live.created, ["shared"])
            self.assertEqual([x.args for x in call.call_args_list], [
                ("transport", {"action": "stop"}), ("update_track", {"track": "owned", "delete": True})])

    def test_step_preserves_selection_and_optional_accounting(self):
        with patch.object(live, "planned", {"selected"}), patch.object(live, "executed", {}), \
                patch.object(live, "optional", []), patch.object(live, "tool") as call:
            live.step("not selected", lambda: self.fail("unplanned scenario ran"))
            live.step("selected", lambda: live.skip("optional", "unavailable"))
            self.assertEqual(live.executed, {"selected": "incomplete"})
            call.assert_not_called()

    def test_cleanup_failure(self):
        def fake(name, *args):
            if name == "cubase_status":
                return {"project": {"id": "p"}}
            raise live.ToolError("delete refused")

        with patch.object(live, "initial", {"project": "p"}), patch.object(live, "created", ["mine"]), \
                patch.object(live, "tool", side_effect=fake), patch.object(live, "report") as report:
            live.cleanup()
            self.assertIs(report.call_args.args[0], False)

    def test_project_switch(self):
        with patch.object(live, "initial", {"project": "p"}), patch.object(live, "created", ["mine"]), \
                patch.object(live, "tool", return_value={"project": {"id": "other"}}) as call:
            with self.assertRaises(RuntimeError):
                live.cleanup()
            call.assert_called_once_with("cubase_status")

    def test_interrupted_import_recovers_only_its_new_track(self):
        tracks = [{"id": "old", "name": "LiveTestAudio Row0"},
                  {"id": "new", "name": "LiveTestAudio Row0"},
                  {"id": "unrelated", "name": "LiveTestOther"}]
        def fake(name, *args):
            return {"project": {"id": "p"}} if name == "cubase_status" else {"tracks": tracks}
        pending = {"name": "LiveTestAudio Row0", "before": {"old"}}
        with patch.object(live, "initial", {"project": "p"}), patch.object(live, "created", []), \
                patch.object(live, "pending_imports", [pending]), patch.object(live, "tool", side_effect=fake):
            live.recover_imports()
            self.assertEqual(live.created, ["new"])
            self.assertEqual(live.pending_imports, [])
            live.recover_imports()
            self.assertEqual(live.created, ["new"])

    def test_interrupted_import_ambiguity_is_not_deleted(self):
        tracks = [{"id": n, "name": "LiveTestAudio"} for n in ("one", "two")]
        def fake(name, *args):
            return {"project": {"id": "p"}} if name == "cubase_status" else {"tracks": tracks}
        with patch.object(live, "initial", {"project": "p"}), patch.object(live, "created", []), \
                patch.object(live, "pending_imports", [{"name": "LiveTestAudio", "before": set()}]), \
                patch.object(live, "tool", side_effect=fake):
            with self.assertRaisesRegex(RuntimeError, "ambiguous"):
                live.recover_imports()
            self.assertEqual(live.created, [])
            self.assertEqual(len(live.pending_imports), 1)

    def test_import_timeout_is_registered_before_sending(self):
        from io import BytesIO
        def reply(request, **kwargs):
            name = json.loads(request.data)["params"]["name"]
            if name == "import_audio":
                self.assertEqual(live.pending_imports, [{"name": "LiveTestLost", "before": {"old"}}])
                raise TimeoutError("response lost")
            value = {"project": {"id": "p"}} if name == "cubase_status" else {"tracks": [{"id": "old", "name": "Old"}]}
            return BytesIO(json.dumps({"result": {"structuredContent": value}}).encode())
        with patch.object(live, "initial", {"project": "p"}), patch.object(live, "pending_imports", []), \
                patch.object(live.urllib.request, "urlopen", side_effect=reply):
            with self.assertRaises(TimeoutError):
                live.tool("import_audio", {"track_name": "LiveTestLost"})
            self.assertEqual(len(live.pending_imports), 1)

    def test_failed_group_does_not_clean_a_switched_project(self):
        def fake(name, *args):
            return {"project": {"id": "other"}}
        with patch.object(live, "initial", {"project": "p"}), patch.object(live, "created", []), \
                patch.object(live, "planned", {"import"}), patch.object(live, "executed", {}), \
                patch.object(live, "tool", side_effect=fake) as call:
            def fail():
                live.created.append("owned")
                raise TimeoutError("lost response")
            with self.assertRaisesRegex(RuntimeError, "different project"):
                live.step("import", fail)
            self.assertTrue(all(x.args == ("cubase_status",) for x in call.call_args_list))

    def test_silent_success(self):
        self.assertFalse(c.reverted({"plan": [{"status": "will do"}]}))
        self.assertFalse(c.conflict({"change_set": "a", "plan": []}, "a"))
        self.assertFalse(c.conflict({"change_set": "b", "plan": [{"status": "conflict"}]}, "a"))
        self.assertFalse(c.roundtrip([1, 2], [{"beats": 1}], [1, 2]))
        self.assertFalse(c.roundtrip([], [], [1, 2]))

    def test_manifest(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            manifest = root / "delivery.json"
            manifest.write_text('{"versions":[]}')
            self.assertFalse(c.manifest_ok(manifest))
            rows = [{"name": "One", "verified": True, "status": "written and verified", "file": str(root / "1.wav")},
                    {"name": "Two", "verified": False, "status": "cancelled while rendering: no file", "file": str(root / "2.wav")},
                    {"name": "Three", "verified": False, "status": "not rendered (cancelled)", "file": str(root / "3.wav")}]
            manifest.write_text(json.dumps({"versions": rows}))
            (root / "1.wav").write_bytes(bytes(60))
            self.assertTrue(c.manifest_ok(manifest))
            rows[1]["status"] = "failed"
            manifest.write_text(json.dumps({"versions": rows}))
            self.assertFalse(c.manifest_ok(manifest))
            rows[1]["status"] = "cancelled while rendering: no file"
            manifest.write_text(json.dumps({"versions": rows}))
            manifest.write_text(json.dumps({"versions": rows[:2]}))
            self.assertFalse(c.manifest_ok(manifest))
            manifest.write_text(json.dumps({"versions": rows}))
            for name in [".writing-2.wav", "2.wav", "3.wav"]:
                f = root / name
                f.touch()
                self.assertFalse(c.manifest_ok(manifest))
                f.unlink()

    def test_input_choice(self):
        tracks = [{"type": "fx", "name": "Room"}]
        label = "Effekt - Room"
        self.assertTrue(c.input_matches(label, "Room", [label], tracks))
        self.assertFalse(c.input_matches(label, "Room", [label, "Room - Bus"], tracks))
        self.assertFalse(c.input_matches(label, "Room", [label], [{"type":"input", "name":"Room"}]))
        want = "Room - Effekt"
        self.assertTrue(c.input_matches(want, "Room", [want], tracks))
        self.assertFalse(c.input_matches(want, "Room", [want, "Room - Bus"], tracks))
        self.assertFalse(c.input_matches(want, "Room", [want], tracks * 2))
        self.assertFalse(c.input_matches(want, "Hall", [want], tracks))
        self.assertFalse(c.input_matches("Left - Stereo In", "Left", ["Left - Stereo In"], tracks))
        self.assertTrue(c.input_matches(None, None, [], []))

    def test_stereo_channels(self):
        for quiet in [None, -194, -200]:
            self.assertTrue(c.isolated(-23, quiet))
        for levels in [(-23, -23), (-23, -80), (-194, -23), (-194, None), (None, None)]:
            self.assertFalse(c.isolated(*levels))

    def test_channels_and_encodings(self):
        with tempfile.TemporaryDirectory() as d:
            wav = Path(d) / "signal.wav"
            rate = 8000
            for tag, fmt, scale, bits in [(1, "h", 30000, 16), (3, "f", .9, 32)]:
                data = b"".join(struct.pack("<" + fmt * 2, *(round(scale * math.sin(i * 2 * math.pi * h / rate)) if tag == 1
                                else scale * math.sin(i * 2 * math.pi * h / rate) for h in (440, 880))) for i in range(rate))
                wav.write_bytes(struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", len(data) + 36, b"WAVE", b"fmt ", 16, tag, 2, rate,
                                            len(data), bits // 4, bits, b"data", len(data)) + data)
                self.assertAlmostEqual(c.tone_hz(wav), 440, delta=1.3)


if __name__ == "__main__":
    unittest.main()
