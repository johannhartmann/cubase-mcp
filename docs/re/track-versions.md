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
