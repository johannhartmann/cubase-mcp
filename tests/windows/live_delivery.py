#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check Windows paths and codec round trips against the running project plug-in.

Usage: python tests/windows/live_delivery.py [http://127.0.0.1:7720/mcp]
Requires FFmpeg with AAC, libmp3lame and libopus. Does not edit the project.
"""
import os
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from live_test import sine_wav, tool, tool_error  # noqa: E402


@unittest.skipUnless(os.name == "nt", "Windows drive paths")
class LiveDelivery(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="MCP Prüfung ")
        self.addCleanup(tmp.cleanup)
        self.wav = Path(tmp.name).resolve() / "Hörprobe 東京.wav"
        sine_wav(self.wav, seconds=2)

    def test_native_paths(self):
        result = tool("check_delivery", {"files": [str(self.wav), {"name": "mix", "file": self.wav.as_posix()}]})
        versions = result["versions"]
        self.assertEqual([v["name"] for v in versions], [self.wav.stem, "mix"])
        for v in versions:
            self.assertTrue(v["verified"], v)
            self.assertEqual(v["frames"], 96000)

    def test_unsafe_paths(self):
        for path in ["x.wav", self.wav.drive + "x.wav", r"\x.wav", str(self.wav) + "\0.wav"]:
            with self.subTest(path=path):
                refused, why = tool_error("check_delivery", {"files": [path]})
                self.assertTrue(refused, why)
        for folder in ["relative", str(Path(os.environ["LOCALAPPDATA"]) / "cubase-mcp" / "runtime")]:
            with self.subTest(folder=folder):
                refused, why = tool_error("check_delivery", {"files": [str(self.wav)], "preview_folder": folder,
                                                            "encode": ["aac"]})
                self.assertTrue(refused, why)
                self.assertIn("preview_folder", why)

    def test_ffmpeg(self):
        folder = self.wav.parent / "Vorschau Ö"
        codecs = ["aac", "mp3", "opus"]
        result = tool("check_delivery", {"files": [str(self.wav)], "preview_folder": str(folder), "encode": codecs})
        version = result["versions"][0]
        self.assertTrue(version["verified"], version)
        self.assertCountEqual([p["codec"] for p in version["previews"]], codecs)
        for p in version["previews"]:
            with self.subTest(codec=p["codec"]):
                self.assertTrue(p["available"], p)
                path = Path(p["file"])
                self.assertEqual(folder, path.parent)
                self.assertGreater(path.stat().st_size, 0)
                self.assertEqual(p["length_difference_samples"], 0, p)
                self.assertGreater(p["match"], 0.95, p)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=2)
