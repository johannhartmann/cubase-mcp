# SPDX-License-Identifier: Apache-2.0
"""Keep website-only CI fast without overlooking product changes."""
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, "scripts")
from ci_paths import classify, prepush


class WebsiteChanges(unittest.TestCase):
    def test_guide(self):
        for name in ["site/style.css", "docs/images/button.png", ".github/ISSUE_TEMPLATE/help.yml",
                     ".github/workflows/pages.yml", ".github/workflows/website.yml"]:
            self.assertEqual(classify([name, "README.md"]), (True, True))
        self.assertEqual(classify(["README.md"]), (False, True))

    def test_mixed_and_unknown(self):
        for name in ["source/tools.cpp", "CMakeLists.txt", ".github/workflows/ci.yml", "site.cpp"]:
            self.assertEqual(classify(["site/style.css", name]), (True, False))
        self.assertEqual(classify([]), (False, False))

    @patch("ci_paths.changed", return_value=["site/build.py"])
    def test_ref_scope(self, diff):
        branch = "HEAD 123 refs/heads/main 456"
        tag = "refs/tags/v1 123 refs/tags/v1 000"
        self.assertTrue(prepush([branch]))
        diff.assert_called_once_with("456", "123")
        self.assertFalse(prepush([branch, tag]))
        self.assertFalse(prepush([]))
        with patch("ci_paths.subprocess.check_output", return_value="789"):
            self.assertTrue(prepush(["HEAD 123 refs/heads/new 000"]))
            diff.assert_called_with("789", "123")


if __name__ == "__main__":
    unittest.main()
