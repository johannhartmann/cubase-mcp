---
name: cubase-orchestrate
description: Turn a piano or keyboard sketch into idiomatic, playable parts for strings, woodwinds and brass in Cubase, keeping protected melody and bass. Use when the musician wants a sketch orchestrated or arranged for an ensemble. Not for programmed parts that sound stiff (use cubase-performance-realism) or new harmony under the sketch (use cubase-reharmonize).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# Orchestrate a sketch

**Trigger example:** "Turn this piano sketch into strings, woodwinds and brass. Keep the tune and bass, and save the
full ensemble for the last phrase."

Follow `cubase-listening` for the listening checks. Open one change set before the first edit (`begin_changes` with
the musician's words) and close it after the last (`end_changes`), so the whole trial can be listed and taken back.

## 1. Read the source

- Read the sketch's notes (`get_notes`, no range: `start` is then beats from the project start) and **keep this
  result**: it is the lock you check against later. Read the chord track (`get_chords_and_keys`) and the harmony
  (`analyze_harmony`; the chord track, under `authored`, wins where both exist).
- Mark the protected notes: the melody, the bass, and any rhythm the musician fixed. A workable first split: at each
  onset the highest new note is the melody, the lowest the bass, the rest inner voices. Check the split by ear and
  correct it where a held inner note sits above a melody note, and where a fill in a melody rest is the only new note
  at its onset (the rule would call it both melody and bass).
- Identify what the sketch implies, by listening and by the MIDI:
  - inner voices, and which of them are **held** across bar lines (a note longer than the chord it starts on);
  - fills;
  - sustained tones;
  - rests (`analyze_audio`'s timeline shows them as dips; the MIDI shows them as gaps in the melody).
- Where the harmony admits several readings (`analyze_harmony` lists `alternatives`, e.g. Am7 or C6/A), **state your
  assumption**.

## 2. Plan by phrase

- Choose from the instruments that are available: `list_plugins` (kind `instrument`; it needs an instrument track
  in the project, so add the first part's track before calling it) and `list_presets` (query by instrument name,
  e.g. "Cello", "Horn"; kind `instrument`).
  - A plug-in can be installed without any presets in the library; `list_presets` then finds nothing for it. Load
    it with `set_instrument` and say that its default sound is used.
  - `list_presets` can also return presets for a plug-in that is not installed. Use only presets whose plug-in
    `list_plugins` lists; presets marked "HALion Sonic SE" load into HALion Sonic. `load_preset` refuses a preset
    whose plug-in is missing.
  - To pick between candidates for an exposed line, `audition_sounds` renders up to four presets on a copy of the
    phrase (it copies every voice of the phrase, not only the line). Finish it with `audition` and, if you want,
    `keep`, so no preview tracks stay behind.
- No tool reports an instrument's playable range. **State the ranges you use**, as sounding MIDI numbers, before you
  write. Common practical ranges (60 = C3 in Cubase):

  | instrument | sounding range | written |
  | --- | --- | --- |
  | violin | 55-93 | as sounding |
  | viola | 48-88 | as sounding |
  | cello | 36-81 | as sounding |
  | double bass | 28-67 | an octave above sounding |
  | flute | 60-96 | as sounding |
  | oboe | 58-91 | as sounding |
  | B-flat clarinet | 50-91 | a major second above sounding |
  | bassoon | 34-75 | as sounding |
  | horn in F | 35-77 | a fifth above sounding |
  | B-flat trumpet | 52-82 | a major second above sounding |
  | tenor trombone | 40-72 | as sounding |
  | tuba | 26-65 | as sounding |

- Write **sounding** pitches into MIDI; transposition matters only for printed parts. Check each part's notes against
  its range before writing, and say what you did with each note outside it: give it to another instrument at the
  same pitch, move it by an octave in a doubling, or report it.
- Respect for each instrument:
  - breath points for winds and brass (a rest or a shortened last note before a new phrase);
  - divisi for strings (say so when one string track holds two notes);
  - articulation limits.
- Plan entrances, doublings, dynamics and register **phrase by phrase**. Save the full ensemble for where the
  musician wants it.
- Never copy the whole keyboard voicing onto every track.

## 3. Write the parts

- Write one editable track per instrument within scope: `add_track` (type `instrument`, named after the
  instrument), `load_preset` or `set_instrument`, `write_notes` with explicit MIDI numbers.
- Count the tracks first. Each instrument is one instrument track, and the edition may limit them (`cubase.limits`
  in `cubase_status`; Cubase Elements allows 24). If the plan needs more, combine doublings on one track or ask.
- Articulations:
  - Expression Maps exist only in Cubase Pro (`cubase_status` `features.articulations`). In another edition, skip
    the map tools and use the stated fallback below for every part.
  - `get_expression_maps` lists the project's maps. A new project usually has none.
  - `set_expression_map` with `from_instrument: true` makes a map from the articulations that the loaded program
    offers. Most programs offer none: the call is then refused and nothing changes. Try it once per part, on the
    track that will play it. Do not probe presets one by one on a scratch track: each try replaces the instrument.
  - Where a map exists, read its articulation names and kinds, then set them (`set_articulations`: attributes on
    notes by id, directions at positions) and read them back (`get_articulations`).
  - Where no map or articulation exists, use a **stated fallback** in the plan and in the report, for example
    "staccato written as short notes, no map" or "legato from overlapping lengths".
- Dynamics: `write_controllers` with CC 11 (expression) or CC 1 (modulation) ramps per phrase, plus note velocities.
  Which controller a preset follows is not reported: say which one you wrote, and check it in the render. A ramp
  writes a point at its end as well: end the last ramp before the part's end, or the part grows by a bar.
- Keep the source track untouched.
- Check the melody and bass against their locks: read `get_notes` of the source again and compare it with the
  first read (same ids, pitches, starts and lengths). Then check that every protected melody and bass note is played
  by some part at the **same pitch and start**. A part's length may differ only where you shortened a note for a
  breath; list those.

## 4. Listen

Use `find_tracks` by section and `find_events` at each handoff to check entries against the sketch.
If asked to organize the score, put each new family in its own existing folder with `update_track`
and `tracks`. Verify the direct children. For an approved whole-track family trim use `adjust_levels` on the players
once, excluding their group and the sketch. Keep expression curves and solo lines independent.

1. Render a short passage of each section of the ensemble (`export_mix` with `tracks`), then the whole ensemble in
   context. The first render right after loading an instrument can be silent: render again.
2. Is the lead distinct? Is the harmony complete? Is the climax kept for the end? Support each answer with a
   listening record; if no audio block reached you, say so and name what remains unheard.
3. If the texture masks the tune, offer a sparser revision.

## 5. Recover

- If a trial is interrupted, or the musician rejects it: `list_changes` to find the set, `revert_changes` without
  `confirm` to show the plan, then with `confirm: true` and that `plan_id`. Check with `project_overview` and
  `get_expression_maps`.
- Instrument loads are not undo steps, and expression maps are outside the undo history: removing the set's tracks
  takes their sounds with them. After the revert, check `get_expression_maps`: a map the set created that is still
  there is removed with `set_expression_map` (map null) on the tracks that use it, then `delete_expression_map`.
- If Cubase stops answering, stop and tell the musician; do not keep sending calls.
