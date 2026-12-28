#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""The extension's source identity (issue #43), as cmake/source_hash.cmake computes it into the build: a hash over
source/*.cpp, *.h, *.inc and *.mm without verified_builds.h. The value for a new row of kVerified.

    scripts/source_hash.py            the working tree
    scripts/source_hash.py <commit>   a commit"""
import hashlib
import os
import subprocess
import sys

root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
SUFFIXES = (".cpp", ".h", ".inc", ".mm")


def content(rev, name):
    if rev is None:
        # A Windows checkout can have CRLF line ends; the commit has LF.
        return open(os.path.join(root, "source", name), "rb").read().replace(b"\r\n", b"\n")
    return subprocess.run(["git", "-C", root, "show", f"{rev}:source/{name}"], check=True, capture_output=True).stdout


def names(rev):
    if rev is None:
        return [n for n in os.listdir(os.path.join(root, "source")) if os.path.isfile(os.path.join(root, "source", n))]
    out = subprocess.run(["git", "-C", root, "ls-tree", "--name-only", rev, "source/"], check=True, capture_output=True, text=True).stdout
    return [line[len("source/"):] for line in out.splitlines()]


rev = sys.argv[1] if len(sys.argv) > 1 else None
acc = ""
for n in sorted(n for n in names(rev) if n.endswith(SUFFIXES) and n != "verified_builds.h"):
    acc += f"{n}\n{hashlib.sha256(content(rev, n)).hexdigest()}\n"
print(hashlib.sha256(acc.encode()).hexdigest()[:12])
