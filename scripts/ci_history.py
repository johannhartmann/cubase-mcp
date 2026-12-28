# SPDX-License-Identifier: Apache-2.0
"""Summarize same-run retries without downloading or executing prior build artifacts."""
import json
import os
import subprocess
from collections import Counter


def retry_signals(first, last):
    passed = {j["name"] for j in last if j["conclusion"] == "success"}
    for job in first:
        if job["name"] in passed and job["conclusion"] == "failure":
            for step in job["steps"]:
                if step["conclusion"] == "failure":
                    yield job["name"], step["name"]


def api(path):
    return json.loads(subprocess.check_output(["gh", "api", "repos/" + os.environ["GITHUB_REPOSITORY"] + "/actions/" + path]))


if __name__ == "__main__":
    runs = api("workflows/ci.yml/runs?branch=main&event=push&status=completed&per_page=20")["workflow_runs"]
    retried = [r for r in runs if r["run_attempt"] > 1]
    signals = Counter()
    for r in retried:
        url = f'runs/{r["id"]}/'
        signals.update(retry_signals(api(url + "attempts/1/jobs?per_page=100")["jobs"],
                                     api(url + "jobs?per_page=100")["jobs"]))
    print(f"### Main history — {len(retried)} of {len(runs)} runs retried")
    print("Failed steps followed by a successful job on the same revision (possible flakiness)")
    for (job, step), count in signals.most_common():
        print(f"- {job} / {step} × {count}")
