# SPDX-License-Identifier: Apache-2.0
"""Local detector checks independent of Cubase and installed plug-ins."""
from pathlib import Path
import runpy
import unittest

detector = Path(__file__).resolve().parents[1] / ".agents/skills/cubase-audio-cleanup/scripts/cleanup.py"
propose = runpy.run_path(str(detector))["propose"]


class QuietWindows(unittest.TestCase):
    def setUp(self):
        self.x = [.05]*500 + [.0005]*1000 + [.02]*500

    def test_padding_and_relative_level(self):
        windows = propose([self.x], 1000, start=71)["regions"]
        self.assertEqual(windows, [dict(start=721, end=1481, gain_db=-18)])
        self.assertEqual(propose([self.x], 1000, minimum_ms=800)["regions"], [])

    def test_later_peak_cannot_hide_early_gap(self):
        more = self.x + [1.0]*3000
        self.assertEqual(propose([more], 1000)["regions"], propose([self.x], 1000)["regions"])

    def test_union_including_weak_one_sided_pickup(self):
        other = [-v for v in self.x]
        other[945:985] = [-.002]*40
        windows = propose([self.x, other], 1000)["regions"]
        self.assertEqual(len(windows), 2)
        self.assertTrue(all(w["end"] <= 940 or w["start"] >= 990 for w in windows))

    def test_skip_uncertain_or_treated(self):
        for key in ("done", "protect"):
            self.assertFalse(propose([self.x], 1000, **{key: [(1000, 1100)]})["regions"])
        self.assertFalse(propose([[0.0]*1000], 1000)["regions"])
        self.assertFalse(propose([[.0001]*1000], 1000)["regions"])

    def test_reject_misaligned_or_invalid(self):
        with self.assertRaises(ValueError):
            propose([self.x, self.x[:-1]], 1000)
        with self.assertRaises(ValueError):
            propose([self.x], 1000, open_db=1)


if __name__ == "__main__":
    unittest.main()
