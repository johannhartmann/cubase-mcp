# SPDX-License-Identifier: Apache-2.0
"""Report instrumented changed lines separately from files not built in the portable lane."""
import json
import re
import subprocess
import sys
from pathlib import Path


def changed(diff):
    files = {}
    lines = None
    for line in diff.splitlines():
        if line.startswith("+++ b/"):
            lines = files.setdefault(line[6:], set())
        match = re.match(r"^@@ .* \+(\d+)(?:,(\d+))? @@", line)
        if match and lines is not None:
            start, size = int(match[1]), int(match[2] or 1)
            lines.update(range(start, start + size))
    return files


if __name__ == "__main__":
    report = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
    base = sys.argv[2]
    if not base.strip("0"):
        base = "HEAD^"
    diff = subprocess.check_output(["git", "diff", "-U0", "--no-renames", base, "HEAD", "--", "source"], text=True)
    data = {f["file"]: {row["line_number"]: row["count"] for row in f["lines"]} for f in report["files"]}
    if not data:
        raise SystemExit("Portable coverage data missing")
    print("### Portable coverage on changed executable lines\n\n| File | Hit | Total | Coverage | Target |\n|---|---:|---:|---:|---:|")
    for path, lines in changed(diff).items():
        if not lines or path.endswith(".inc"):
            continue
        hits = [v for k, v in data.get(path, {}).items() if k in lines]
        target = 90 if re.search("access|argument|strict_number|contract", path) else 85 if re.search("audio|midi|recover|revert|safety", path) else 80
        if not hits:
            print(f"| {path} | — | — | not measured | — |")
            continue
        n = sum(v > 0 for v in hits)
        score = 100 * n / len(hits)
        print(f"| {path} | {n} | {len(hits)} | {score:.1f}% | {target}% {'⚠️' if score < target else ''} |")
