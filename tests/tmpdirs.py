"""Temp folders for the test suites, removed when the suite exits.

The suites write WAVs of up to hundreds of MB per run; left in $TMPDIR they filled the disk.
Set CUBASE_MCP_KEEP_TMP=1 to keep them for debugging.
"""
import atexit
import os
import shutil
import tempfile

_made = []


def mkdtemp(prefix, dir=None):
    d = tempfile.mkdtemp(prefix=prefix, dir=dir)
    _made.append(d)
    return d


@atexit.register
def _cleanup():
    if os.environ.get("CUBASE_MCP_KEEP_TMP") == "1":
        return
    for d in _made:
        shutil.rmtree(d, ignore_errors=True)
