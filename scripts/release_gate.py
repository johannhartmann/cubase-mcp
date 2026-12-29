# SPDX-License-Identifier: Apache-2.0
"""Only release the exact tested main revision."""
import json
import os
from pathlib import Path
import re
import subprocess


def verified(runs, repo, sha, event):
    matches = [r for r in runs if r["head_sha"] == sha and r["head_branch"] == "main"
               and r["event"] == event and (r.get("head_repository") or {}).get("full_name") == repo]
    latest = max(matches, key=lambda x: x["run_number"], default=None)
    if not latest or latest["status"] != "completed" or latest["conclusion"] != "success":
        raise ValueError(f"No green {event} run for {sha}")
    return latest["id"]


def api(path):
    return json.loads(subprocess.check_output(["gh", "api", path]))


if __name__ == "__main__":
    repo = os.environ["GITHUB_REPOSITORY"]
    sha = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    subprocess.run(["git", "merge-base", "--is-ancestor", sha, "origin/main"], check=True)
    trial = os.environ["GITHUB_EVENT_NAME"] == "workflow_dispatch"
    if trial:
        if os.environ["GITHUB_REF"] != "refs/heads/main":
            raise ValueError("Trials must run on main")
    else:
        version = re.search(r"^project\(CubaseMCP VERSION (\d+\.\d+\.\d+)\b", Path("CMakeLists.txt").read_text(encoding="utf-8"), re.M)[1]
        if os.environ["GITHUB_REF"] != "refs/tags/v" + version or not any(
                line.startswith(f"## [{version}]") for line in Path("CHANGELOG.md").read_text(encoding="utf-8").splitlines()):
            raise ValueError("Release tag, version and changelog must match")
    base = f"repos/{repo}/actions"
    for workflow, event, job in [("ci", "push", "required"), ("evidence", "workflow_dispatch", "verify-live")]:
        if trial and workflow == "evidence":
            continue
        path = f"{base}/workflows/{workflow}.yml/runs?branch=main&event={event}&head_sha={sha}&per_page=100"
        run = verified(api(path)["workflow_runs"], repo, sha, event)
        jobs = api(f"{base}/runs/{run}/jobs?per_page=100")["jobs"]
        required = {job}
        if workflow == "ci":
            required.update({"build-and-test", "windows", "windows-arm", "portable"})
        missing = required - {j["name"] for j in jobs if j["conclusion"] == "success"}
        if missing:
            raise ValueError(f"Missing successful jobs {sorted(missing)} in run {run}")
        print(f"Verified {workflow} run {run} for {sha}")
