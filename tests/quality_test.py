# SPDX-License-Identifier: Apache-2.0
import ast
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET

sys.path.insert(0, "scripts")
from ci_history import retry_signals
from contract_check import changes
from diff_coverage import changed
from live_evidence import check, check_coverage, compare, full_plan
from release_gate import verified


class Quality(unittest.TestCase):
    def test_api(self):
        def catalog(kind, required=()):
            return {"write": {"inputSchema": {"items": {"properties": {"pitch": {"type": kind}},
                                                        "required": list(required)}}}}
        old = catalog("integer")
        self.assertFalse(list(changes(old, catalog("number"))))
        for new in ({}, catalog("string"), catalog("number", ["pitch"]),
                    {"write": {**old["write"], "annotations": {"readOnlyHint": True}}}):
            self.assertTrue(list(changes(old, new)))

    def test_report_preserves_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            name = "listener – prüfen"
            (root / "results.tsv").write_text(f"group\tsuite\tresult\tseconds\nproduct\t{name}\tfail\t12\n", encoding="utf-8")
            p = subprocess.run([sys.executable, "scripts/ci_report.py", tmp], capture_output=True,
                               env=dict(os.environ, GITHUB_STEP_SUMMARY=str(root / "summary")))
            self.assertNotEqual(p.returncode, 0)
            self.assertIsNotNone(ET.parse(root / "results.xml").find("testcase/failure"))
            self.assertEqual(ET.parse(root / "results.xml").find("testcase").get("name"), name)
            self.assertIn(name, (root / "summary").read_text(encoding="utf-8"))

    def test_diff(self):
        self.assertEqual(changed("+++ b/a\n@@ -0,0 +3,2 @@\n@@ -12 +14,0 @@\n@@ -18 +20 @@"), {"a": {3, 4, 20}})

    def test_retry(self):
        job = dict(name="mac", conclusion="failure", steps=[dict(name="lifecycle", conclusion="failure")])
        self.assertFalse(list(retry_signals([job], [job])))
        self.assertEqual(list(retry_signals([job], [dict(job, conclusion="success")])), [("mac", "lifecycle")])

    def test_latest_run_for_exact_main(self):
        ok = dict(id=1, run_number=1, head_sha="a", head_repository={"full_name": "r"}, head_branch="main",
                  event="push", status="completed", conclusion="success")
        self.assertEqual(verified([ok], "r", "a", "push"), 1)
        for runs in ([], [dict(ok, head_sha="b")], [dict(ok, head_repository={"full_name": "fork"})],
                     [ok, dict(ok, run_number=2, conclusion="failure")], [dict(ok, status="in_progress")]):
            with self.assertRaises(ValueError):
                verified(runs, "r", "a", "push")

    def test_live_scenario_names(self):
        tree = ast.parse(Path("tests/live_test.py").read_text(encoding="utf-8"))
        names = [f.name for f in tree.body if isinstance(f, ast.FunctionDef) and f.name.startswith("scenario_")]
        self.assertGreater(len(names), 1)
        self.assertEqual(len(names), len(set(names)))

    def test_receipt_rejection(self):
        plan = full_plan()
        names = ["read_event_audio", "export_mix", "wait_for_event", "save_project"]
        metrics = ("live scale instrument protocol first10_ms last10_ms access audio_cleanup audio_comp "
                   "organizer workflows musical resilience host lifecycle existing")
        data = dict(os="Darwin", commit="a", source_hash="x", cubase="test", arch="arm", edition="pro",
                    performance=[], restored=True, passed=len(plan), failed=0, skipped=[], profile="full", instruments=150, notes=20000,
                    scenarios=dict.fromkeys(plan, "passed"),
                    catalog=names, successful=names, manual_review=True,
                    metrics=dict.fromkeys(metrics.split() + ["companion"], 1))
        check(data, "a", "x", "Darwin")
        windows = dict(data, os="Windows", metrics=dict.fromkeys(metrics.split() + ["delivery"], 1))
        check(windows, "a", "x", "Windows")
        for diff in (dict(profile="host-read"), dict(metrics=data["metrics"]), dict(successful=[]), dict(manual_review=False),
                     dict(catalog=names + ["future_tool"]), dict(scenarios={}), dict(os="Darwin")):
            with self.assertRaises(ValueError):
                check(dict(windows, **diff), "a", "x", "Windows")
        with self.assertRaises(ValueError):
            check_coverage(names, names[1:])
        check_coverage(names, names[:-1], pending_save=True)
        with self.assertRaises(ValueError):
            check_coverage(names, names[:-1])
        for suite in ("host", "lifecycle", "existing"):
            metrics = windows["metrics"].copy()
            del metrics[suite]
            with self.assertRaises(ValueError):
                check(dict(windows, metrics=metrics), "a", "x", "Windows")
        for diff in (dict(commit="b"), dict(source_hash="y"), dict(notes=19999), dict(instruments=149),
                     dict(metrics={}), dict(restored=False), dict(scenarios={}), dict(failed=1), dict(performance=["regression live 1.3x"])):
            with self.assertRaises(ValueError):
                check(dict(data, **diff), "a", "x", "Darwin")

    def test_performance(self):
        base = dict(os="mac", arch="arm", cubase="16", edition="pro", machine="m", profile="full", metrics={"s": 10})
        slow = dict(base, metrics={"s": 13})
        self.assertFalse(list(compare(dict(slow, machine="other"), [base]*5)))
        self.assertTrue(next(compare(slow, [base]*5)).startswith("warning"))
        self.assertTrue(next(compare(slow, [base]*5 + [slow])).startswith("regression"))


if __name__ == "__main__":
    unittest.main()
