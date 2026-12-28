# SPDX-License-Identifier: Apache-2.0
"""Publish per-suite results without including project data or raw tool responses."""
import csv
import os
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

root = Path(sys.argv[1])
rows = []
for path in sorted(root.rglob("results.tsv")):
    with path.open(encoding="utf-8") as stream:
        rows.extend(csv.DictReader(stream, delimiter="\t"))
rows.sort(key=lambda r: (r["result"] == "pass", -float(r["seconds"])))
failed = sum(r["result"] != "pass" for r in rows)
suite = ET.Element("testsuite", name="cubase-mcp", tests=str(len(rows)), failures=str(failed))
summary = [f"### {len(rows)} suites, {failed} failed", "| Suite | Result | Seconds |", "|---|---|---:|"]
for r in rows:
    case = ET.SubElement(suite, "testcase", classname=r["group"], name=r["suite"], time=r["seconds"])
    if r["result"] != "pass":
        ET.SubElement(case, "failure", message="See " + r["suite"] + ".log")
        print("::error::Failed suite " + r["suite"])
    summary.append("| {suite} | {result} | {seconds} |".format(**r))
root.mkdir(exist_ok=True, parents=True)
ET.ElementTree(suite).write(root / "results.xml", encoding="utf-8", xml_declaration=True)
with open(os.environ.get("GITHUB_STEP_SUMMARY", root / "summary.md"), "a", encoding="utf-8") as out:
    print("\n".join(summary), file=out)
if not rows or failed:
    raise SystemExit(1)
