# Native chord track, expression maps and arranger: evaluation plan (issues #67, #68, #69)

Status: **not evaluated live yet.** This note collects what the Cubase 16.0.5.174 binary shows statically and
lists the steps to check live in a disposable project. No tool writes native chord events, articulations or
arranger chains yet. The existing paths stay as they are:
- `get_chords_and_keys` reads the chord and key tracks through `GetMusicalTrack`.
- `analyze_harmony` estimates chords from notes.
- Sections are cycle markers.

## What the binary shows (static only, nothing called)

| Area | Evidence | Meaning |
|---|---|---|
| Chord events | `MChordEvent` is host class #54 in `IHostClasses` (CID `F73C97A30F1B4B1EA5425DE4968ED97E`, interfaces `IChordEvent`, `IMidiEvent`, `IProjectObject2`, `IHarmonicContextAwarePitch`) | Probably creatable the way markers are. Markers work today: create, then setStart/setName with the track's edit context, then `IProjectEdit::insert`, then commit. |
| Chord track access | `Chordtrack::IChordTrackAccess`, `IChordTrackAccessListener`, `MChordTrackAccessor` | A reading and writing interface for the chord track, besides the project plug-in service |
| Following | `IChordTrackFollower`, `ChordTrackFollower`, `MChordTrackFollowCommand`, `MChordVoicingCommand`, `FollowChordOffline(Dialog)` | Follow mode is a track attribute (`PChordTrackAtrributesController` listens to an `IChordTrackFollower`). The offline "follow" is a command. |
| Scale events | `MScaleEvent`, `MScaleEventController`, `PMidiScaleValue` (host class #202) | Key and scale events of the chord track |
| Expression maps | `ExpressionMap`, `ExpressionMapPool`, `ExpressionMapDefinition`, `ExpressionMapTechniqueGroup`, `MArticulation`, `MArticulationProvider`, `ArticulationProcessor`, `IExpressionMapCommandHandler` | Maps live in a pool per project. Techniques have groups, so combinations and exclusive groups exist. Articulations are their own objects, not just keyswitch notes. |
| Arranger | `ArrangerImpl` is host class #108 (`IArranger`, `IProjectNotification`). `MPlayRangeTrackEvent`, `MPlayRangeEvent`, `MPlayRangeListItem`, `PPlayRangeFlattenController` | `IArranger` probably plays and selects chains. `MPlayRangeEvent` is not a host class, so creating events stays blocked; this matches internals.md. |

## Live steps (a disposable project in ~/cubase-mcp-scratch, never saved)

Debugging only, with `CUBASE_MCP_DEBUG=1`:
- `debug_inspect` covers RTTI, interfaces and vtable addresses.
- Call only slots whose meaning the RTTI or the decompiled code shows. **Never call unknown slots.**

### #67 chord track
1. Create a chord track (`IProject4::createTrack("chord")`, as for "marker"). Enter Am, F and C/E by hand. Read them
   with `get_chords_and_keys` and `debug_inspect` on the event: which fields are readable (root, type, tensions,
   bass, voicing)?
2. Create `MChordEvent` through host class #54, set its position and chord values, insert it, commit. Read it back.
   Then undo: is it exactly one undo step?
3. Read the follow mode of a MIDI track (`IChordTrackFollower` on the track) and switch it. Check the readback, the
   playback (render) and the undo.
4. Find out whether "follow" changes the shown notes (offline follow, `MChordTrackFollowCommand`), only the played
   ones, or both.

Record per build: fields read, fields set, follow modes, undo behaviour. Stop if a step does not reproduce.

### #68 expression maps
1. Load a map on an instrument track by hand (Inspector). Use `debug_inspect` on the track and its `ExpressionMapPool`
   entry: name, techniques, groups and slot settings.
2. Read the articulation of selected notes (`MArticulation` on the note or the part?). Is it a note attribute or a
   direction?
3. Only if the readback is clear: set a technique on one note, read it back, render, undo. Do not guess keyswitches
   from pitches.

### #69 arranger
1. Create an arranger track by hand with two chains. Read `IArranger` (host class #108) via RTTI: active chain, the
   list of chains, repeats, mode.
2. Switch the active chain, read it back and play it; then switch back to the previous chain and mode.
3. A plan on cycle markers (`get_markers`) remains the fallback. Results always say whether a range is native or a
   marker.

## What to report after the evening

For each issue: which capability was verified on which build, the procedure, and what is still blocked. The
capability report (`cubase_status` features) gets an entry only for capabilities that were verified.
