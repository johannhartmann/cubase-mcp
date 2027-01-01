# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""Takes the blind auditions a test made out of the musician's auditions.json again (and their choice files), so a
live run against the real Cubase leaves no audition behind that waits for a pick. audition_takes has no action to
delete one: the extension reads the file on every call, so removing the test's own entries is enough. Only the ids
given are touched; the file is written atomically, and left alone if it cannot be read."""
import json
import os
import sys


def support_dir():
    if sys.platform == "win32":
        return os.path.join(os.environ["LOCALAPPDATA"], "cubase-mcp")
    return os.path.expanduser("~/Library/Application Support/cubase-mcp")


def forget(ids, support=None):
    """removes these auditions; returns how many were removed"""
    ids = {i for i in ids if i}
    if not ids:
        return 0
    support = support or support_dir()
    path = os.path.join(support, "auditions.json")
    try:
        with open(path, encoding="utf-8") as f:
            all_ = json.load(f)
    except (OSError, ValueError):
        return 0
    if not isinstance(all_, list):
        return 0
    kept = [a for a in all_ if a.get("id") not in ids]
    removed = len(all_) - len(kept)
    if removed:
        tmp = path + ".tmp-test"
        with open(tmp, "w") as f:
            json.dump(kept, f, indent=1)
        os.replace(tmp, path)
    for i in ids:
        try:
            os.remove(os.path.join(support, "audition-choices", i + ".json"))
        except OSError:
            pass
    return removed
