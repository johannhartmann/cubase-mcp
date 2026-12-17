# Cubase Track Versions for take previews (issue #50): evaluation

Cubase 16.0.5.174, static evaluation.

## What exists
Track Versions are reachable only as menu and key commands, in the category `TrackVersions`: New Version, Duplicate
Version, Rename Version, Delete Version, Next Version, Previous Version, Create Lanes from Versions, Delete Inactive
Versions of Selected Tracks / of All Tracks, Move Selection to New TrackVersion. Every one acts on the **selected
track(s)** of the focused project window.

## Why cubase-mcp does not use them
- **Targeting:** cubase-mcp can run commands (`run_command`), but it cannot select a track: the host interfaces it uses
  have no track selection, and `get_selection` reports tracks as unsupported. A command would act on whatever track
  the musician has selected. That breaks the issue's rule "never infer the destination".
- **Identification:** no interface is known that lists a track's versions, names them or says which one is active.
  So a version switch could not be verified, and a restore after a failed preview could not be checked.
- **Restore:** switching versions puts no step into the undo history that cubase-mcp could attribute to itself.

## What is used instead (the issue's fallback)
`create_variations` previews each candidate in the part addressed by its explicit part id (`_part`, never by a time
range). Each preview is written, rendered, and undone; the result is checked against the source notes, and a project
that changed meanwhile is handled as the result describes. `apply` re-reads the source by revision, and a stale source
is refused. Overlapping parts are named in `also_playing`.

## Live check tonight (records the result for the checked build)
1. On a scratch instrument track, select the track by hand. Run `run_command {category: "TrackVersions", name:
   "Duplicate Version"}`, then `Previous Version` and `Next Version`. Check with `get_notes` that the notes switch,
   and with `project_summary` that the track id stays the same.
2. Select another track by hand and repeat: the command acts on that track. This confirms that targeting depends on
   the user's selection.
3. Record the outcome here. Native versions stay unused until a track-selection or version interface is found
   (reverse engineering: the `TrackVersions` command handlers, entry points found from the strings above).

## Reverse engineering, 2026-12-17 (Cubase 16.0.5.174, static)
The command handler for the `TrackVersions` category (0x101c7df30) shows a way around the selection:

- **`Switch to Version`** takes two attributes, `RefTrack` (an `MTrackEvent`) and `VariationIndex` (int), and calls
  `0x101d575c8 (helper, track, index, undoName)`. The other commands (New, Duplicate, Next, Previous) first collect
  the selected tracks into a helper (`MFilteredTrackGroupFromPTrackLists`, vtable 0x1041716c8, filled by 0x101c802c8
  from the selection), then act on them.
- The version model, read from 0x10092b80c / 0x10092b8b4 / 0x10092b964:
  - `MTrackEvent` vslot 0x558: whether the track can have versions;
  - the track's attribute list at +0x20 holds an `MTrackVariationCollection` (attribute id `'iCVT'`, 0x69435654),
    with the count in vslot 0xd8 and `at (i)` in vslot 0x110;
  - a version keeps its event list (`MListNode`) at +0x28 and an id at +0x38 (its class is still to be named live;
    0x103f738c8 is `MListAccessor`, written in the same constructor); the active version is the one whose list is the track's current one (vslot 600 of the list's owner);
  - versions with the same id on other tracks are linked (0x10092c060 finds them); `Switch to Version` switches
    the linked ones together.
- `MListNode` copies its versions as an array: count at +0xd8, pointers at +0xe0 (0x1008bc060).

What this changes: listing a track's versions and the active one is a read of known objects, without the selection.
Still open before cubase-mcp uses it: the version's name (not located yet), a live check of the offsets above, and
whether `Switch to Version` builds an undo step: 0x101d58804 builds an `MSwitchToVariation` (an
`IFunctor<MTrackEvent>`, vtable 0x104186298) with the undo name, the version id and a mode; the group's vslot 0x30
applies it to each of its tracks. Applying the functor to one explicit track would switch that track only.

## Live check, 2026-12-17 (Cubase 16.0.5.174)
On a new instrument track with one `New Version` (track selected by hand for the check, `run_command` for the
command), through `debug_inspect`:
- the track's +0x20 base is `FAttributeList<FIntIDAttribute, unsigned int, CmOrderedArray>`, as read statically;
- `0x10092b8b4 (track)` returned 2, `0x10092b964 (track, &index)` returned the second version with index 1 (the new
  one is active), `0x10092b80c (track, i)` returned both and null for i = 2;
- each version is a `Steinberg::MTrackVariation`: an `FString` name at +0x10 ("v1", "v2"; buffer at +0x18,
  length and flags at +0x20), its `MListNode` at +0x28 (a different list per version), an id at +0x38 (1, 2).

So a read-only listing (name, id, active) is possible for any track, without the selection. Switching one explicit
track is the next step: `MSwitchToVariation` applied to that track alone; its undo behaviour still has to be checked
live before cubase-mcp offers it.

## In cubase-mcp
`project_overview` lists the versions of every track that has more than one (`TrackVersions::count`, `::active`,
`::at` in the ABI table; each version checked as `MTrackVariation` with an `FString` at +0x10 before it is read).
Checked live: three versions v1..v3, the active one following `Previous Version`.

## Switching one explicit track (issue #50)
`MSwitchToVariation` (the functor `Switch to Version` applies to each selected track) does not switch by itself: it
adds commands to an `MMacroCommand` it owns (+0x78), and its destructor runs the macro through
`CommandManager::registerExecuted (macro, undoName, project)` (0x100866d70: wraps the macro in a 0xc0-byte action and
executes it through the command manager, which records the undo step). For a track whose version is not linked to
another track's, the command is `0x10092dbb0 (cmd, track, index)` (0x30 bytes, vtable 0x103f82798: track at +0x20,
index at +0x28). The undo name is the ResourceString "Switch to Version" (0x104acdd70) the command handler passes.

cubase-mcp does the same for one track (`update_track` with `version`): a new macro, the activate command for that
track and index, `MMacroCommand::add` (0x100869180, only appends), `registerExecuted`. Checked live: v3 → v1 switched
the notes the track plays, the result reported one undo step, `revert_changes` of it made v3 active again with its
notes; a second call with the active version changes nothing; an index out of range is refused with the list.
