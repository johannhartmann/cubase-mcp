# SPDX-License-Identifier: Apache-2.0
"""Profile coverage and negative controls for the local offline receipt."""
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import test_profile as profiles
from live_checks import plan
from unittest.mock import patch
import live_test


class Profiles(unittest.TestCase):
    def test_scopes(self):
        full = list(profiles.live_commands("full", [], Path("build"), "client"))
        self.assertEqual([x[0] for x in full], ["live", "scale", "instrument", "protocol", "companion"])
        self.assertFalse(any("--only" in a for a in full[0][1]))
        self.assertIsNone(profiles.selection("regression", ["source/watch.cpp"]))
        self.assertIsNone(profiles.selection("regression", ["unmapped"]))
        for profile in ("fast", "regression"):
            subset = profiles.selection(profile, ["source/audio_analysis.cpp", "source/midi_file.cpp"])
            self.assertNotIn("save_project", subset)
            self.assertNotIn("record_take", subset)
            self.assertTrue(subset <= plan(Path(__file__).with_name("live_test.py"), subset, set()))
            if profile == "regression":
                self.assertTrue({"long renders", "midi_file"} <= subset)

    def test_failed_calls_count_and_keep_the_exception(self):
        @live_test.measure
        def failed(name):
            raise live_test.ToolError("expected")
        with patch.object(live_test, "_calls", {}) as data:
            with self.assertRaises(live_test.ToolError):
                failed("example")
            self.assertEqual(data["example"]["calls"], 1)
            live_test.phase("next")
            self.assertFalse(data)

    def test_receipt_requires_same_files_toolchain_profile_and_local_run(self):
        with tempfile.TemporaryDirectory() as directory:
            p = Path(directory) / "input"
            stamp = Path(directory) / "receipt"
            p.write_text("before")
            def key(version="A"):
                return profiles.fingerprint([p], version)
            self.assertFalse(profiles.reusable("regression", stamp, key(), False))
            stamp.write_text(key())
            self.assertTrue(profiles.reusable("regression", stamp, key(), False))
            for profile in ("fast", "full"):
                self.assertFalse(profiles.reusable(profile, stamp, key(), False))
            self.assertFalse(profiles.reusable("regression", stamp, key(), True))
            self.assertFalse(profiles.reusable("regression", stamp, key("B"), False))
            self.assertFalse(profiles.reusable("regression", stamp, None, False))
            p.write_text("change")
            self.assertFalse(profiles.reusable("regression", stamp, key(), False))


if __name__ == "__main__":
    unittest.main()
