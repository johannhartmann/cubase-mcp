# Project organization live checks (#135)

Cubase Pro 16.0.10.208, Windows x64, 48 kHz. The Windows plug-in was built
from source and loaded in Cubase. The fixture ran over the local MCP endpoint
in a dedicated scratch copy with 16 pre-existing tracks. To reproduce in an
empty disposable project run `python tests/live_organizer.py`. Use the default
Color 4 palette entry and install the selection preset for the example track.

The test assigns 101 MIDI tracks to drums, bass, guitars and two vocal sections
with repeated take names. The two Vocals folders are under different parents.
The expected name, sibling index, parent ID and color for each target are
specified before applying either batch. The fixture also creates a reference
audio track, an ambiguous track and an explicitly disabled MIDI track.

| Check | Windows x64 result |
|---|---|
| Saved palette and live track color | 16 entries, Color 4 read back as `0xffd5e84c` |
| Preview, apply 64 + 37, independent inventory | Matched every target, no changes on repeat |
| Original selection, MIDI note, mixer, reference path and protected tracks | Preserved |
| Explicit disable twice | First call verified, second executed no command |
| Named change set | Restored the starting inventory |
| Interrupted after 64, pending track renamed | Stale preview refused, 36 safe rows resumed |
| Another later rename on a completed row | Field-by-field recovery preserved both renames |
| Three audio tracks reordered with the middle sibling pinned | Order and output path verified, inverse restored order |
| Apply with foreign project ID | Refused before editing |

Intervening renames were separate edit commands. The project guard used a
mismatched project ID. There was no physical project switch during a write.
The fixture exercises the deterministic tool sequence and recovery decisions.
It does not evaluate a model's subjective classification. On macOS arm64 with Cubase Pro 16.0.10.208, the unsaved 48 kHz fixture
passed both layout batches, activation preview, disable, repeat, reactivation,
selection restoration and recovery. The saved palette check needs a saved project.
Windows on Arm live results are pending. A missing native activation predicate leaves
`active` null and explicit activation unavailable.
