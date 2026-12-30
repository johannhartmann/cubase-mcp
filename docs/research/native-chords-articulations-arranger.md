# Native chord track, expression maps and arranger: evaluation plan (issues #67, #68, #69)

Status (2026-12-17, Cubase 16.0.5.174 arm64):
- **#67 chord events: verified live** — `write_chords` writes native chord events; see "Results: chord track" below.
  Follow Chord Track modes: verified live — `follow_chord_track` reads and sets them; see "Results: Follow Chord
  Track". Key and scale events are still not written.
- **#69 arranger: verified live** — `get_arranger` and `write_arranger` read, create and delete native arranger
  events; `write_arranger_chain` creates, edits, renames, deletes and switches chains and arranger mode; `export_mix
  arranger_chain` renders a chain. See "Results: arranger" and "Results: arranger chains".
- **#68 expression maps: verified live** — `get_expression_maps`, `set_expression_map` (also `from_instrument`),
  `delete_expression_map`, `get_articulations` and `set_articulations` read and write maps, attributes on notes and
  directions in parts; a rendered Tremolo note plays as tremolo. See "Status: expression maps".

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
- **Key and scale events** (`MScaleEvent`, host class #202) are not written.

## Results: Follow Chord Track (#67), verified live 2026-12-17

Procedure: `python3 tests/live_test.py --only=import_audio,chords,chord_follow` in an empty scratch project.

**Where the setting lives.** The track's controller (`MEvent::controllerCreate` 0x1008aa3b0 on the track, +1
reference) holds at +0xe0 a `PChordTrackAtrributesController` (sic; vtable 0x103e97fe0, string
"chordtracksettings"). Its +0x28 is the track's `IChordTrackFollower`. The setting itself is the track's
`PChordTrackParam` at track +0x180 (null until the first use): mode int16 at +0xc, voice int16 at +0xe, flags u16 at
+0x70 with bit 2 = following.

**Mode numbers** (menu jump table 0x103828c80 plus the order of the Inspector menu, which is the order in the
manual): 0 off, 1 chords, 2 scales, 3 root notes, 4 chords and scales, 5 voicings, 6 single voice. Voices for single
voice: 0 soprano, 1 alto, 2 tenor, 3 bass. Root notes against chords and the four voices were checked by the notes.

**How it is set.** `PChordTrackAtrributesController::setFollow` 0x1005b378c (this, mode, voice, how) with how 0, the
path Cubase's chord pads use to assign voices: no dialog, the track follows at once. How 2 goes through a preference
dialog and is not used.

**What a follow changes** (checked by reading the notes back):
- Off to a mode: Cubase transposes the stored notes (the displayed MIDI changes) in one undo step, none if no note
  changes. The setting itself is not in the undo history: undo takes the notes back, the track keeps following.
- A mode to off: the notes stay as they are, no undo step.
- One mode to another: the notes are computed again from the reference Cubase took when following started, no undo
  step. Root notes and chords switch back and forth exactly.
- Voicings and single voice keep state of their own: switching to or from them and back is not exact (an octave off).
  MCP for Cubase therefore switches off and on again for those transitions (`restarted`). That is one undo step, and undo
  plus the previous mode gives the notes exactly.
- Off and on again takes the current notes as the new reference. A track that still follows when its transposition
  is undone can get the transposed notes back from that reference, so the recovery switches it off first
  (`before_undo`), undoes, and sets the previous mode (`after_undo`). `revert_changes` does the same and merges the
  mode restores of a set per track, the oldest value winning, so no track starts following again on the way back.
- A chord change moves the notes of a track that follows (Am to D: A3 to D3); one undo takes back both.

**Undo steps** are counted from Cubase's own history: `MProject::undoManager` 0x1008c7fd4 gives the `GUndoManager`,
its +0x78 is the current node (moves back on undo), `GActionNode` +0x10 the previous one (anchor: the undo function
0x102beceb4). The tool waits until the history and the notes settle before it counts.

**Revoicing (#53).** `create_variations` refuses to revoice a track that follows the chord track: Cubase rewrites
its notes whenever the chords change, which would undo or double the revoice. `get_chords_and_keys` lists the
following tracks (`followers`).

## Results: arranger (#69), verified live 2026-12-17

Procedure: `python3 tests/live_test.py --only=import_audio,arranger` in an empty scratch project.

**The arranger track.** `IProject4::createTrack("arranger")` returns an `MPlayRangeTrackEvent` (with `IPlayOrder`). It
is inserted like the marker track, in one undo step. Cubase gives it an empty chain "Arranger-Abspielfolge 1".
`project_overview` reports its type as `arranger`.

**Sections.** `MPlayRangeEvent` is not a host class, but the class has its own factory: static 0x1016aced8 in
16.0.5.174, resolved as the code pattern `MPlayRangeEvent::create`. It is a no-argument function: operator new(0x70),
then the MEvent constructor, then the vtables. Its object carries `IProjectObject2` at +0x28, like every `MEvent`.
`IProjectEdit::insert` takes any object whose `FObject::isTypeOf("MEvent")` is true, so the recipe is the marker
recipe: setStart, setEnd, setName with the arranger track's context, insert, commit. All sections of a call are one
undo step. Delete uses `IProjectEdit::remove`. Readback goes through IProjectObject2 (name, start, end). Undo
restores exactly, including the arranger track. Nothing on other tracks moves.

## Results: arranger chains (#69), verified live 2026-12-17

Procedure: `python3 tests/live_test.py --only=import_audio,arranger,arranger_chains` in an empty scratch project.

Offsets are from the `MPlayRangeTrackEvent` itself (the most derived object; its `IProjectObject2` is at +0x28).

**Memory (read with field patterns and `CmLinkedList::at`, slot 34):**
- +0x168: an embedded `CmLinkedList` of the chains (`MPlayOrderList`); +0x190: the active chain.
- `CmLinkedList::at(index)` returns the element or null. The count slot is a two-instruction getter shared with its
  neighbours, so lists are walked with `at`.
- `MPlayOrderList` is a `CmLinkedList` of `MPlayRangeListItem`. Its name comes from `MPlayOrderList::name` (a
  `const char16*`, found through the call in the duplicate function).
- `MPlayRangeListItem`: +0x10 the section (`MPlayRangeEvent`), +0x18 whole repeats (int), +0x20 a fraction of one
  more pass (double).

**Edits: the arranger editor's own functions.** The track argument is the most derived object. Each builds an
`MMacroCommand` and registers it with `CommandManager::registerExecuted`, so each is one undo step with Cubase's label:

| Pattern | Static address | Arguments | Undo label |
|---|---|---|---|
| `PlayOrder::newChain` | 0x1016b3798 | (track); the new chain becomes active | Create Chain |
| `PlayOrder::duplicateChain` | 0x1016b3998 | (track); copies the active chain | Duplicate Chain |
| `PlayOrder::removeActiveChain` | 0x1016b3c04 | (track) | Remove Chain |
| `PlayOrder::renameActiveChain` | 0x1016b3d54 | (track, const char16*) | Rename Chain |
| `PlayOrder::appendSection` | 0x1016b3ddc | (track, event): to the active chain; the same section right after itself adds a repeat | Add Chain Step |
| `PlayOrder::setRepeats` | 0x1016b4028 | (track, chain, item, int, double) | Chain Step Repeat Change |
| `PlayOrder::removeEntry` | 0x1016b56f8 | (track, chain, item) | Arranger - Remove Entry |

- After every edit Cubase merges neighbouring entries of one section (0x1016b4114). The tool therefore removes
  entries from the end and merges repeated sections itself before writing.
- **Switching the active chain** has no editor function; Cubase only switches it inside larger macros. The tool builds
  `MPlayOrderChangeActiveListCommand` itself (constructor 0x1016b6fb4 (this, track, chain), size 0x30) and registers
  it. `registerExecuted` runs the command (checked: the native rename is constructor plus registration only).
- **Undo, checked live:** undoing "Create Chain" or "Remove Chain" leaves the first chain active, because those set
  the active chain directly. The tool puts a switch command before them, and undoing that command brings back the
  chain that was active. After create, edit, copy, rename and delete, undoing `undo_steps` gives back the same chains,
  entries and active chain.
- **Arranger mode** is the `playorderactivate` value (`Binding::Value`, `IValue2` getInt slot 5, setInt slot 6) of the
  arranger track's controller (`PPlayRangeTrackController`, from `MEvent::controller`, found through the first call of
  `IArranger` slot 3). It is not in the undo history. A new arranger track has no controller until Cubase's next user
  interface pass, so the tools wait up to 1.5 s for it.
- **Audition:** Cubase's offline export ignores arranger mode. A render with a chain A B A and arranger mode on gave the
  linear A B C (test tones 440/660/880 Hz). `export_mix arranger_chain` therefore renders the sections' range once and
  assembles the chain in play order: B, A ×3, B gave 660, 440, 440, 440, 660 Hz.
- `IArranger` (`ArrangerImpl`, host class #108, CID C911C16D43014221ACA61C314654AE95) is about sections, not chains:
  slot 5 counts sections, 6 names one, 9 triggers one, 3 and 4 switch on and read arranger mode (it cannot switch it off).

## Status: expression maps (#68), verified live (2026-12-17)

**A map without the UI.** HALion Sonic SE ships VST Expression presets ("... VX", e.g. "Large Strings VX"). Loaded with
`load_preset`, the instrument offers an `IKeyswitchController` (queried by `0x100fffbac(MMidiTrack)`; Large Strings VX:
8 keyswitches, slot 3 `getKeyswitchCount(bus, channel)`). Cubase's "create from VST" builds a map from it:
- `0x100a04e80(ExpressionMapPool*, MMidiTrack*, const std::string* name)` → `ExpressionMap*`, added to the pool with
  a unique name (`0x100a04ff0`); an empty name takes the track's name. Checked live: a map "XStr" with 8 articulations
  and 8 sound slots (Normal Soft, Normal Hard, Legato, Spicato f, Spicato ff, Tremolo, Glissando Down, Ensemble).
- The pool: `0x100a04c08(MRoot*)` (get-or-create attribute 'MIpl' of the project; never call it with another object).
  Maps: count `+0x28`, array `+0x30`.
- The track: `MTrackEvent +0x50` → `MMidiTrack` (`MInstrumentTrack`). Its map: `*(track+0x4d8)` (articulation
  processor) `+0x130`; null = no map. `+0x4c0` holds the map's name. `0x100fe9854(MMidiTrack*, ExpressionMap*)` assigns
  a map (or none), as the Inspector does (`0x100a060c8`); not an undo step.

**The map** (`ExpressionMap`, 0xf8 bytes, ctor `0x1009caa94`): name (Cubase String) at `+0x10`; the articulations
(`USlotVisuals`): count `+0x48`, items `+0x50`; the sound slots (`PSoundSlot`): count `+0x70`, items `+0x78` (read
live; a third array at `+0x80`, count `+0x98`, was empty).
- `USlotVisuals` (serializer `0x100a5db88`): `+0xc` displaytype (0 symbol, 1 text), `+0xe` articulationtype (0
  attribute, 1 direction), `+0x20` text, `+0x48` symbol, `+0x4c` SMuFL code, `+0x60` description, `+0x88` group,
  `+0x8a` user technique, `+0x90` techniqueID (std::string, e.g. "pt.legato"), `+0xac` ptaCategory, `+0xb0` ptaID.
- `PSoundSlot`: name at `+0x10`; `+0x48` slot number; `+0x60..+0x68` int32 vector: the articulation index per group.

**Articulations in a part** (checked live: Tremolo set on one note through the Key Editor's info line, then read):
- Every articulation is a score attribute in the event's attribute list (`event+0x20`, a `CmOrderedArray` of
  attributes): id 'ScAr' (`FIntIDAttribute`) → `Scores::CmAttribCollection` → `Scores::ScCoordAttrib`. That holds
  the SMuFL symbol (`+0x20`, here 0xE222), the playback technique (`+0x28`, std::string "pt.tremolo") and the PTA id
  (`+0x40`, "pta.sequencer.tremolo"). It names the technique, not a slot of a map.
- An attribute (articulationtype 0) sits on the `MMidiNote`. A direction (type 1) sits on an `MScoreEvent` in the
  part (the playback reader `0x1009f98c4(…, event, …)` reads 'ScAr' from both; `0x1009ded7c` takes MScoreEvents and
  compares the map's group `+0x88`). Only attributes are offered in the info line (the popup listed only Tremolo).
- Cubase sets one with `Scores::MAddData` (`do` `0x101ac1ee4`: adds `cmd+0x30` to the 'ScAr' collection of the event
  at `cmd+0x20`, creating it if missing; `cmd+0x28` is the part, notified) inside an `MMacroCommand`: one undo step.
- `MSetArticulationNodeCommand` (swap of the note's node at `MMidiNote+0x90`, slot 75 get / 74 set) and
  `MidiNoteArticulation`/`MidiStreamArticulation` (`MArticulationPlayer` child) belong to the player side; the note's
  node stayed empty after the Tremolo was set.

**How the tools write them** (all checked live, `tests/live_test.py` step `articulations`):
- The attribute for an articulation: `USlotVisuals::makeAttribute` `0x1009c30a0(visuals)` → a new `ScCoordAttrib`
  or `ScTextAttrib` (+1 reference). `USlotVisuals::matches` `0x1009f8f78(visuals, attribute, onNote, any)` tells which
  of the map's articulations a stored attribute is, as playback decides it; it refuses (0) when the articulation
  type equals `onNote`, so attributes match on notes (`onNote` 1, type 0) and directions on score events.
- On a note: `Scores::MAddData` (ctor `0x101ac1cf0(cmd, event, part, attribute)`, 0x38 bytes) and `MRemoveData`
  (ctor `0x101ac2168`, same arguments) go through `ProjectEdit::addCommand` `0x1008801c0`; the edit is one undo step.
- A direction: `PExpressionMapDevice::directionEvent` `0x100a1749c(device, index)` makes an `MScoreEvent` (type 1,
  +1 reference) carrying the attribute; it is inserted into the part like any event. Removing it removes the event.
  (`0x100a173bc`, a device method that combines these, crashed when called directly; it is not used.)
- A map from the instrument: `ExpressionMapPool::createFromTrack` `0x100a04e80(pool, MMidiTrack, const std::string&
  name)`: the name is a libc++ `std::string` (empty: the track's name); null when the instrument offers no
  articulations. Cubase's own "create from instrument" (`0x100a4c7e4`) calls it without an undo command.
- The pool holds one reference to each map: `0x100a04ff0` (add) does not take one, the callers do
  (`MExpressionMapAddToPoolCommand::do` adds, then `addRef`); `ExpressionMapPool::remove` `0x100a04e04` drops it.
  `MExpressionMapRemoveFromPoolCommand` (vtable `0x103f91710`, built inline: 0x30 bytes, `+0x20` MRoot, `+0x28` map)
  is Cubase's undoable delete; `delete_expression_map` calls `remove` directly and refuses a map in use.
- Playback: rendering one held note without and with the Tremolo attribute (HALion Sonic "Large Strings VX") gave a
  level change of 0.65 dB per 10 ms without it (twice the same) and 1.32 dB with it: Cubase sends the articulation
  through the map. No articulation is ever derived from keyswitch pitches.
