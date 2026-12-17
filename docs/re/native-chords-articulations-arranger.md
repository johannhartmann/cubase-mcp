# Native chord track, expression maps and arranger: evaluation plan (issues #67, #68, #69)

Status (2026-12-17, Cubase 16.0.5.174 arm64):
- **#67 chord events: verified live** — `write_chords` writes native chord events; see "Results: chord track" below.
  Follow Chord Track modes are not readable or settable yet (blocker below).
- #68 expression maps and #69 arranger: see their result sections.

This note collects what the binary shows statically and the steps checked live in a disposable project. The existing
paths stay as they are:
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

## Results: chord track (#67), verified live 2026-12-17

Procedure: an empty project in ~/cubase-mcp-scratch (never saved), debug build (`CUBASE_MCP_DEBUG=1`), then
`python3 tests/live_test.py --only=import_audio,chords`.

**The chord track.** `IProject4::createTrack("chord")` returns an `MChordTrackEvent`. It is inserted like the marker
track (`IProjectEdit::insert` with the root context): one undo step, and undo removes it. `project_overview` now
reports its type as `chord`.

**A chord event.** Host class #54 (`MChordEvent`) is created, `setStart` is called with the chord track's context, the
chord is set through `IChordEvent`, and the event goes in with `IProjectEdit::insert`: one undo step for every
chord of a call.

| `IChordEvent` slot | meaning (checked by setting and reading back through `GetMusicalTrack`) |
|---|---|
| 3 `structure()` | int16. Bit k is the interval k+1 semitones above the key note: maj 0x48 (4, 7), m7 0x244 (3, 7, 10), 7b9 0x249. 0 shows as "X" (no chord). `GetMusicalTrack` reports it as `mask`. |
| 4 `keyNote()` | pitch class of the root (0 = C). `GetMusicalTrack` reports it as `keyNote`. |
| 5 `bassNote()` | 24 + pitch class of the bass. `GetMusicalTrack` reports it as `bassNote`. |
| 9 `setStructure(int16)` | returns 1 |
| 10 `setKeyNote(int16)` | the bass follows the key |
| 11 `setBassNote(int16 pitch class)` | |

Order matters. Key, then bass, then structure. With the structure set before the bass, Cubase dropped the
interval that the bass doubles (Am7, then bass G, gave "Amin/G").

Cubase names the result itself: Am7 → "Amin7", F#m7b5 → "F#min7/b5", G with 4, 7, 10, 13 → "G7/b9",
Dm9 → "Dmin7/9", C/E → "C/E". `write_chords` reads every written chord back (key, structure, bass) and reports it
as `verified`. The authored-chord reader that revoicing uses (#53) now decodes `mask` in this encoding.

Checked in the live suite:
- the dry run;
- the inversion and slash bass;
- creating a missing chord track;
- a conflicting authored chord (refused; nothing changes);
- an unreadable name (refused);
- replace in a range (chords outside the range stay);
- undo of the replace and of the whole write, including the chord track.

**Not done:**
- **Follow Chord Track modes.** `IChordTrackFollower` slot 3 on a MIDI track returns its `PChordTrackParam` (attribute
  'CTPi', 0x88 bytes, created on first access). The field that matters is a u16 at +0x70, whose bit 2 gates following
  (slot 4). There are also a u16 at +0xc and +0xe, a byte at +0x72 and a voicing object at +0x50. The meaning of each
  value could not be mapped. The Inspector's chord section and the part menu that switch the mode can only be
  reached through a context menu, which needs full-screen control. A write path with undo was not found:
  `MChordTrackFollowCommand` transposes chord events and does not switch modes. No tool reads or sets the mode
  until both are verified. A track that follows the chord track is therefore not detected.
- **Key and scale events** (`MScaleEvent`, host class #202) are not written.
- **What a follow changes.** Whether displayed MIDI, played MIDI or both change when a track follows depends on
  the mode. It stays open together with the modes. Revoicing (#53) works on the notes themselves and is not
  affected.

