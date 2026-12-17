# Compatibility

cubase-mcp needs **Cubase Pro 16 on macOS 15 or later with Apple silicon**, Cubase running natively (under Rosetta
Cubase loads only x86_64 plug-ins, and the extension is arm64 only; so are its fingerprints, taken from the arm64
slice). It is not pinned to a Cubase build: it finds the
internals it needs by their code in whatever build runs ([robustness.md](robustness.md)). After a Cubase update,
features keep working unless Cubase changed exactly what they need; only those features stop, with a reason.

## What the extension reports

Ask your assistant for `diagnostics` (or look at `features` in `cubase_status`). Every feature has one of three
states:

| State | Meaning |
|---|---|
| **verified** | This Cubase build passed the live suite with this version of cubase-mcp (table below). |
| **untested** | Everything the feature needs was found in this build, but the build has not been checked with the live suite. It most likely works. |
| **unavailable** | Something the feature needs is missing or the read-only check failed. Its tools refuse to run instead of guessing; every other feature keeps working. The reason says what is missing. |

The features: reading the project, MIDI editing, tracks, arrangement (time, tempo, markers, automation, audio
events), mixer (with sends and side-chains), effects (inserts, parameters, channel strip, instruments), presets,
rendering and analysis, transport (locators, undo, Cubase commands).

The diagnostics report contains versions, the feature states, which internals were found and how, and how often
each tool was called and failed. It contains no project or track names, file paths, musical content, tool arguments
or error texts. Read it before you attach it to an issue.

## Checked builds

| Cubase | Build UUID (arm64) | macOS | cubase-mcp | Commit | Sources | Date | Evidence |
|---|---|---|---|---|---|---|---|
| Pro 16.0.5.174 | 650CCC20-0E17-32CD-904B-E153A0F9B983 | 27.2 | 1.0.0 | `5b3656b` | `aae3fdc73e39` | 2026-12-15 | `tests/live_test.py`: 229 checks, 0 failures (every editing tool checked by its sound, recovery of every kind of change, events: no tool edit, mixer change or playback taken for the user's; one earlier run had a single undo-of-automation render at the old level, not reproduced in four repeats); edits by hand, mute by hand, play and stop by hand, selection, project open and close checked as events, also a switch to a second project and back with the change notification removed and its reference released; revert of two changes to one channel, write_notes replace over two parts, a tempo ramp against Cubase’s own positions in seconds, exact mixer and EQ restores; a revert removing the automation lane its call created (undo brings it back), `remove_lane` with undo; a hand undo and redo in Cubase (by menu) made a revert delete the written notes instead of undoing; protocol and stdio tests against the extension; `companion-live-test`: 17 checks, 0 failures (with `events/stream`) |

"Verified" holds for exactly the pair in a row: that Cubase build with that build of cubase-mcp, its version and
its sources (a hash over `source/` without `source/verified_builds.h`, which every build carries and `diagnostics`
reports as `source_hash`). A newer cubase-mcp on the same Cubase build, also a development build under the same
version number, reports the features as untested (naming the build that was checked) until it is checked itself.
To add a pair: build the candidate with its final version number, run the live suite with it in a new, empty
scratch project (it refuses any other project), take its sources from `scripts/source_hash.py` (or `diagnostics`),
then add the entry to `kVerified` in
`source/verified_builds.h` (the one source the extension reports from) and the row here;
`scripts/check_compat_table.py` (run by `scripts/ci_tests.sh`) fails when they differ. Reports from users go through the
[Cubase version report](https://github.com/johannhartmann/cubase-mcp/issues/new?template=compatibility.yml) form.

## Checks that change the project

The live suite and the agent evaluation add tracks, write notes and change the mixer. They run only in a project
Cubase just created and that holds nothing but what the checks make themselves (`tests/scratch_guard.py`). A song
whose first bars happen to be silent is refused, because it has other tracks and parts.
