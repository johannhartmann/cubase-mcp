#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""The table "Checked builds" in docs/compatibility.md must list exactly the entries of kVerified in
source/verified_builds.h (the one source the extension reports from): Cubase version, build UUID, cubase-mcp
version, commit, sources and date. Exit 1 with the differences otherwise.

    scripts/check_compat_table.py"""
import os
import re
import sys

root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
src = open(os.path.join(root, "source", "verified_builds.h"), encoding="utf-8").read()
table = src[src.index("kVerified[]"):src.index("};", src.index("kVerified[]"))]
code = set()
for m in re.finditer(r'\{\s*"([^"]+)",\s*"([^"]+)",\s*"([^"]+)",\s*"([^"]+)",\s*"([^"]+)",\s*"(?:[^"\\]|\\.)*",\s*"([^"]*)"', table):
    version, uuid, ext, commit, date, source = m.groups()
    code.add((version, uuid.upper(), ext, commit, source, date))

doc = open(os.path.join(root, "docs", "compatibility.md"), encoding="utf-8").read()
sec = doc[doc.index("## Checked builds"):]
sec = sec[:sec.find("\n## ", 5)] if "\n## " in sec[5:] else sec
rows = set()
for line in sec.splitlines():
    cells = [c.strip() for c in line.strip().strip("|").split("|")]
    if len(cells) < 8 or not re.match(r"[0-9A-Fa-f]{8}-", cells[1]):
        continue
    version = re.sub(r"^\D*", "", cells[0])  # "Pro 16.0.5.174" -> "16.0.5.174"
    rows.add((version, cells[1].upper(), cells[3], cells[4].strip("`"), cells[5].strip("`"), cells[6]))

ok = code == rows
for x in sorted(code - rows):
    print("in source/verified_builds.h, missing or different in docs/compatibility.md:", x)
for x in sorted(rows - code):
    print("in docs/compatibility.md, missing or different in source/verified_builds.h:", x)
print("compatibility table matches kVerified" if ok else "compatibility table and kVerified differ")
sys.exit(0 if ok else 1)
