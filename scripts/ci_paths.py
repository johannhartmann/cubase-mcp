# SPDX-License-Identifier: Apache-2.0
"""Share the website-only decision between GitHub Actions and the local pre-push hook."""
import os
import subprocess
import sys


def classify(paths):
    """Return (website touched, safe to omit the native build)."""
    guide = {p for p in paths if p.startswith(("site/", "docs/images/", ".github/ISSUE_TEMPLATE/"))
             or p in {".github/workflows/pages.yml", ".github/workflows/website.yml"}}
    # The plugin package also ships the dark logo. Keep the website job and run package checks.
    website_only = guide - {"docs/images/logo/E4-white.svg"}
    catalog_or_ui = any(p in {"docs/tools.md", "scripts/build_companion.ps1"}
                        or p.startswith("companion/Windows/")
                        or (p.startswith(".agents/skills/") and p.endswith("/SKILL.md")) for p in paths)
    return bool(guide) or catalog_or_ui, bool(paths) and not (set(paths) - website_only - {"README.md"})


def changed(base, head):
    try:
        # A move from the product into site/ must still count as a product deletion.
        names = subprocess.check_output(["git", "diff", "--no-renames", "--name-only", "-z", base, head, "--"])
    except subprocess.CalledProcessError:
        return []
    return [os.fsdecode(name) for name in names.split(b"\0") if name]


def prepush(lines):
    updates = [line.split() for line in lines]
    if not updates:
        return False
    for _, head, ref, before in updates:
        if not ref.startswith("refs/heads/") or not head.strip("0"):
            return False
        # A new branch has no previous remote SHA. Compare its entire PR with main.
        if not before.strip("0"):
            try:
                before = subprocess.check_output(["git", "merge-base", "origin/main", head], text=True).strip()
            except subprocess.CalledProcessError:
                return False
        if not classify(changed(before, head))[1]:
            return False
    return True


if __name__ == "__main__":
    if "--pre-push" in sys.argv:
        sys.exit(0 if prepush(sys.stdin) else 1)
    event = os.environ["EVENT"]
    base = {"pull_request": "HEAD^1", "push": os.environ.get("BEFORE")}.get(event)
    paths = changed(base, "HEAD") if base else []
    guide, only = classify(paths)
    # Pages builds and checks the published guide on pushes. CI checks the PR preview.
    print("website=" + str((guide or not paths) and event == "pull_request").lower())
    print("website-only=" + str(only).lower())
