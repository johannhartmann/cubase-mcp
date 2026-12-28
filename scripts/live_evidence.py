# SPDX-License-Identifier: Apache-2.0
"""Local maintainer evidence. Only the project MCP clients contact Cubase."""
import argparse
import json
import math
import platform
import statistics
import subprocess
import sys
import time
from pathlib import Path


def git(*args):
    return subprocess.check_output(["git", *args], text=True).strip()


def identity():
    return git("rev-parse", "HEAD"), subprocess.check_output(
        [sys.executable, "scripts/source_hash.py", "HEAD"], text=True).strip()


def full_plan():
    sys.path.insert(0, "tests")
    from live_checks import plan
    return plan("tests/live_test.py", None, {"record_take", "save_project"})


def check(d, commit, source, os_name):
    if (d["commit"], d["source_hash"], d["os"]) != (commit, source, os_name):
        raise ValueError("wrong revision, source hash or platform")
    if not isinstance(d.get("performance"), list) or any(
            not isinstance(flag, str) or not flag.startswith("warning ") for flag in d["performance"]):
        raise ValueError("missing performance review or confirmed regression")
    if not d["cubase"] or not d["edition"] or not d["arch"] or d["restored"] is not True:
        raise ValueError("missing host identity or cleanup")
    if d["failed"] != 0 or d["passed"] < 1 or not isinstance(d["skipped"], list):
        raise ValueError("incomplete result")
    if os_name == "Darwin":
        optional = {"shared_delivery", "map_pool_revert", "change_sets", "articulations", "presets",
                    "sound audition", "lyrics", "review_passage", "sing_melody"}
        gaps = {k for k, result in d["scenarios"].items() if result == "incomplete"}
        if (set(d["scenarios"]) != full_plan() or len(d["scenarios"]) != d["passed"] + len(gaps)
                or not gaps <= optional or len(gaps) > len(d["skipped"])
                or not set(d["scenarios"].values()) <= {"passed", "incomplete"}):
            raise ValueError("incomplete scenario coverage")
        if d["profile"] != "full" or d["instruments"] != 150 or d["notes"] != 20000:
            raise ValueError("full scale verification missing")
        if not {"live", "scale", "instrument", "protocol", "companion", "first10_ms", "last10_ms"} <= d["metrics"].keys():
            raise ValueError("missing measurements")
    elif d["profile"] != "host-read":
        raise ValueError("Windows host check missing")
    if not d["metrics"] or any(type(x) not in (int, float) or not math.isfinite(x) or x <= 0 for x in d["metrics"].values()):
        raise ValueError("invalid timings")


def compare(doc, prior):
    # Compare like hardware only. A second slow run is needed to flag a regression.
    same = [d for d in prior if all(d.get(k) == doc[k] for k in
            ("os", "arch", "cubase", "edition", "machine", "profile"))]
    for name, value in doc["metrics"].items():
        history = [d["metrics"][name] for d in same if name in d["metrics"]]
        if len(history) < 4:
            continue
        baseline = statistics.median(history[-11:-1])
        ratio = value / baseline
        if ratio > 1.10:
            flag = "regression" if min(value, history[-1]) > baseline * 1.20 else "warning"
            yield f"{flag} {name} {ratio:.2f}x"


def record(out, host, source, elapsed, profile="full"):
    commit, expected = identity()
    if source != expected or git("status", "--porcelain", "--untracked-files=no"):
        raise ValueError("only a clean committed build can supply release evidence")
    d = dict(commit=commit, source_hash=source, os=platform.system(), arch=host["arch"],
             cubase=host["version"], edition=host["edition"], profile=profile,
             machine=(subprocess.check_output(["sysctl", "-n", "hw.model"], text=True).strip()
                      if platform.system() == "Darwin" else platform.processor() or platform.machine()), metrics=dict(elapsed), passed=1, skipped=[], failed=0,
             performance=[], restored=True, timestamp=int(time.time()))
    if profile == "full":
        live = (out / "live.log").read_text(encoding="utf-8")
        for prefix, logfile in (("PASS project restored", "scale"), ("PASS restored", "instrument")):
            if not any(line.startswith(prefix) for line in (out / (logfile + ".log")).read_text(encoding="utf-8").splitlines()):
                raise ValueError("missing cleanup result for " + logfile)
        if "CLEANUP verified" not in live:
            raise ValueError("missing live cleanup confirmation")
        data = {tag: json.loads(line[len(tag)+1:]) for line in live.splitlines()
                for tag in ("TOTALS", "SCENARIOS", "OPTIONAL GAPS") if line.startswith(tag + " ")}
        totals = data["TOTALS"]
        d.update(passed=totals["passed"], failed=totals["failed"], scenarios=data["SCENARIOS"],
                 skipped=data["OPTIONAL GAPS"], instruments=150, notes=20000)
        if totals["incomplete"] != list(d["scenarios"].values()).count("incomplete"):
            raise ValueError("incomplete live scenarios")
        rows = [json.loads(line[9:])["total"] for line in (out / "instrument.log").read_text(encoding="utf-8").splitlines()
                if line.startswith("setup_ms ")]
        if "PASS independent Retrologue states and notes 150 20000" not in (out / "instrument.log").read_text(encoding="utf-8").splitlines():
            raise ValueError("missing instrument and note readback")
        if len(rows) != 150:
            raise ValueError("missing instrument measurements")
        d["metrics"].update(first10_ms=statistics.median(rows[:10]), last10_ms=statistics.median(rows[-10:]))
        for suite in ("scale", "instrument"):
            for line in (out / (suite + ".log")).read_text(encoding="utf-8").splitlines():
                if line.startswith("METRIC "):
                    d["metrics"].update({suite + "_" + k: v for k, v in json.loads(line[7:]).items() if v > 0})
    check(d, commit, expected, platform.system())
    path = out.parent / "live-history.jsonl"
    prior = [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()] if path.exists() else []
    flags = list(compare(d, prior))
    d["performance"] = flags
    with path.open("a", encoding="utf-8") as stream:
        print(json.dumps(d), file=stream)
    (out / "evidence.json").write_text(json.dumps(d, indent=2) + "\n", encoding="utf-8")
    print("Release evidence", out / "evidence.json", flags)
    if any(flag.startswith("regression") for flag in flags):
        raise ValueError("confirmed performance regression")


def windows_read():
    if platform.system() != "Windows":
        raise SystemExit("Run this on the Windows Cubase workstation")
    sys.path.insert(0, "tests")
    import live_test
    live_test.URL = "http://127.0.0.1:7720/mcp"
    tool = live_test.tool
    status = tool("cubase_status")
    project = status["project"]
    if not project["open"]:
        raise ValueError("open a project first")
    source = tool("diagnostics")["source_hash"]
    start = time.monotonic()
    summary = tool("project_summary")
    selected = tool("get_selection")
    if not summary or "locators" not in selected or tool("get_selection") != selected or tool("cubase_status")["project"] != project:
        raise ValueError("unstable project or selection")
    out = Path("build/windows-live")
    out.mkdir(parents=True, exist_ok=True)
    record(out, status["cubase"], source, {"read": time.monotonic() - start}, "host-read")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--windows-read", action="store_true")
    args = parser.parse_args()
    if args.windows_read:
        windows_read()
    else:
        sha, source = identity()
        for platform_name in ("Darwin", "Windows"):
            receipt = json.loads(Path(platform_name + ".json").read_text(encoding="utf-8"))
            check(receipt, sha, source, platform_name)
            print(platform_name, receipt["cubase"], receipt["profile"], receipt["passed"], "passed",
                  len(receipt["skipped"]), "optional gaps")
