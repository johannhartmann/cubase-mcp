# SPDX-License-Identifier: Apache-2.0
import unittest
from live_fixture import GroupFixture, ScenarioFailed

class FixtureTest(unittest.TestCase):
    def test_success_preserves_explicit_shared_fixture(self):
        resources, calls = ["shared"], []
        GroupFixture(resources, calls.append, lambda: calls.append("stop"), lambda: 0).run("ok", lambda: resources.append("next"))
        self.assertEqual(resources, ["shared", "next"])
        self.assertEqual(calls, [])

    def test_exception_cleans_only_group_resources_and_blocks_dependents(self):
        resources, calls = ["shared"], []
        def fail():
            resources.extend(["one", "two"])
            raise ValueError("bad host reply")
        with self.assertRaisesRegex(ScenarioFailed, "bad host reply"):
            GroupFixture(resources, calls.append, lambda: calls.append("stop"), lambda: 0).run("group", fail)
            calls.append("dependent ran")
        self.assertEqual(calls, ["stop", "two", "one"])
        self.assertEqual(resources, ["shared"])

    def test_reported_assertion_failure_also_stops(self):
        count = [0]
        with self.assertRaisesRegex(ScenarioFailed, "assertion failed"):
            GroupFixture([], lambda _: None, lambda: None, lambda: count[0]).run("group", lambda: count.__setitem__(0, 1))

    def test_cleanup_failure_retains_resource_for_outer_teardown(self):
        resources = []
        def fail():
            resources.append("owned")
            raise RuntimeError("initial")
        def cleanup(_):
            raise RuntimeError("delete failed")
        with self.assertRaisesRegex(ScenarioFailed, "cleanup: delete failed"):
            GroupFixture(resources, cleanup, lambda: None, lambda: 0).run("group", fail)
        self.assertEqual(resources, ["owned"])

if __name__ == "__main__":
    unittest.main()
