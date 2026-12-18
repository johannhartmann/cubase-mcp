#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Checks tests/scratch_guard.py on project overviews (no Cubase needed)."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from scratch_guard import disposable  # noqa: E402

failures = 0


def check(name, cond):
    global failures
    failures += not cond
    print(f"{'ok  ' if cond else 'FAIL'} {name}")


NEW = {"tracks": [{"name": "Eingang/Ausgang", "type": "folder"}, {"name": "Stereo Out", "type": "output", "parts": []}]}
check("a new empty project is disposable", disposable(NEW, ["LiveTest"])[0])
left = {"tracks": NEW["tracks"] + [{"name": "LiveTestAudio", "type": "audio", "parts": [{"id": "prt_1"}]},
                                   {"name": "Effekt", "type": "folder"}, {"name": "LiveTestFx", "type": "fx"}]}
check("tracks of an earlier aborted run are allowed", disposable(left, ["LiveTest"])[0])
song = {"tracks": NEW["tracks"] + [{"name": "Piano", "type": "instrument", "parts": [{"id": "prt_9", "start": "9.1.1.0"}]},
                                   {"name": "Drums", "type": "audio", "parts": [{"id": "prt_10", "start": "17.1.1.0"}]}]}
ok, why = disposable(song, ["LiveTest"])
check("a song with silent opening bars is refused", not ok and "Piano" in why)
empty_user = {"tracks": NEW["tracks"] + [{"name": "Vocals", "type": "audio", "parts": []}]}
check("an empty user track is refused (not a new project)", not disposable(empty_user, ["LiveTest"])[0])
marker = {"tracks": NEW["tracks"] + [{"name": "Marker", "type": "marker", "parts": []}]}
check("a marker track the user made is refused", not disposable(marker, ["LiveTest"])[0])
check("the agent evaluation prefix works the same", disposable({"tracks": NEW["tracks"] + [{"name": "EV Riff", "type": "midi", "parts": [{}]}]}, ["EV "])[0])

mt = {"tracks": NEW["tracks"] + [{"name": "Marker", "type": "marker", "parts": []}]}
check("a marker track left by the checks is allowed", disposable(mt, ["LiveTest"], [{"name": "LiveTestVerse"}])[0])
check("a marker track with the user's markers is refused", not disposable(mt, ["LiveTest"], [{"name": "Chorus"}])[0])
check("a marker track is refused when the markers were not read", not disposable(mt, ["LiveTest"])[0])

print(f"\n{failures} failure(s)")
sys.exit(1 if failures else 0)
