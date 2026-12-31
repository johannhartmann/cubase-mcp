---
name: cubase-performance-realism
description: Make programmed MIDI parts in Cubase sound played (velocity shapes, timing feel, note lengths, CC 1 and CC 11 dynamics, articulations) by first finding what sounds mechanical, then trying the smallest changes and hearing them against the original. Use when the musician says a part sounds stiff, robotic, quantized or "MIDI", or before bouncing an orchestral or band mock-up. Not for writing new parts (use cubase-orchestrate or cubase-rhythm-section) or tightening recorded audio (use cubase-tool-guide).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# Make a part sound played

**Trigger example:** "The strings and the piano sound like a sequencer. Make them feel performed, without changing
the notes."

Follow `cubase-listening`. "Mechanical" is heard: find it in the render before changing anything, and keep the
original as a candidate. If no audio block reached you, say so, work from the measurements and name what remains
unheard.

## 0. Scope and edition

- Read `cubase_status`. Expression Maps are Cubase Pro only (`features.articulations`); in another edition use
  note lengths and controllers instead, and say so.
- Ask what is fixed. Without an answer the pitches and the notes' order are fixed; timing, velocity, length and
  controllers may change.
- Open a change set (`begin_changes`) before the first edit and close it (`end_changes`) after the last.

## 1. Find what sounds mechanical

Use `find_events` with `kind: "note"` on the chosen track IDs. Narrow by pitch and velocity bounds
to isolate repeated accents. Compare with the unfiltered phrase before changing any note. For an approved
exception, pass its ID to `edit_notes` and re-read the surrounding attacks. Protect intentional repetitions.

Read and measure each part in scope, then listen to it alone and in the mix (`export_mix` with `tracks`):

- `get_notes`: identical velocities across a phrase, every note the same length, every note exactly on the grid.
- `analyze_timing`: offset spread near 0 ms and all notes within 5 ms mean a fully quantized part; its `swing`
  and per-step `groove` show the feel the other parts have.
- `get_controllers`: no CC 1 or CC 11 on a sustained instrument means a flat dynamic; a missing sustain pedal
  (CC 64) on a piano part means dry, choppy chords.
- `get_articulations` (Pro): one articulation for every note.

Name the problems with times in the clip, for example "bar 5-8: all violin notes at velocity 100, no swell into the
chorus". Only fix what you heard or measured.

## 2. Candidates, smallest first

If the musician asks to inspect the phrase, use `set_selection` on its unique part ID, confirm it,
then check `project_view` for the key editor. Keep edits scoped to the approved note IDs even when
the whole part is visible.

Try one dimension at a time, so each change can be heard on its own:

1. **Velocity shape:** phrase-level shapes (rise to the high point, fall at the phrase end), accents on strong beats
   and on the melody's top notes, softer inner voices. Write them as a candidate with `create_variations` kind
   `dynamics`, or set them note by note with `edit_notes` `velocity`.
2. **Timing feel:** follow the groove of the part that sets the feel (`transfer_groove` from the drums, `dry_run`
   first) rather than random jitter; then a light `humanize_notes` (`timing_ms` 5-10, `velocity` 4-8, a `seed`) for
   what still sounds rigid. Chords on a keyboard can roll slightly (bottom to top within 10-20 ms) by editing the
   inner notes' positions.
3. **Lengths:** legato lines overlap slightly (strings, winds), detached ones shorten, repeated notes leave a gap;
   `edit_notes` `length`, or `humanize_notes` `length_pct`.
4. **Continuous dynamics:** CC 11 (expression) or CC 1 (modulation) ramps per phrase with `write_controllers`
   `ramps`; which one the preset follows is not reported, so say which you wrote and check it in the render. A
   piano gets a sustain pedal (CC 64 127 after each chord change, 0 just before the next).
5. **Articulations (Pro):** where a map exists, short notes `staccato`, long ones `legato` (`set_articulations`);
   otherwise the length fallback above.

## 3. Hear and compare

- Render the passage after each step and compare with the original at matched level, blind (`audition_takes`,
  `anonymous: true`). Renders of an unchanged part can differ; `measure_render_variation` gives the baseline.
- Describe what changed with times in the clip (phrasing, attacks, the swell, the groove). A step that is not
  audible is undone, not kept "to be safe".
- Check the pitches and the order of the notes against the first read (`get_notes`).

## 4. Keep

- Record the musician's opinion apart from yours. Keep the steps they approve; report every change and the recovery
  (`list_changes`, `revert_changes`; `humanize_notes` and `transfer_groove` give new note ids, the change set still
  takes them back).
