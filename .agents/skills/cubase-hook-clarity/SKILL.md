---
name: cubase-hook-clarity
description: Find out whether a weak hook is caused by the tune or by the accompaniment, by comparing its repetitions and auditioning tightly scoped variations. Use when a hook gets lost somewhere in the song, or the musician asks whether the melody or the backing is to blame. Not for writing a new hook (use cubase-topline), a hook that should evolve through the song (use cubase-motif-development) or a mix problem already located (use cubase-mix-by-ear).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# Is it the tune or the accompaniment?

**Trigger example:** "The hook is catchy in isolation but gets lost in the second chorus. Is the tune or the
accompaniment responsible?"

Follow `cubase-listening`. Memorability is a musical judgment. Describe what a listener can compare, never a
"catchiness score". If no audio block reached you, say so, work from measurements and name what remains unheard
(for example "whether the hook still reads as the main idea in bar 33 is unheard").

## 0. Scope

- Read the edit scope before anything changes: which tracks may change, and what is fixed (lyrics, pitches,
  rhythm of the melody). Without a clear answer the melody is fixed.
- Open a change set with the musician's words (`begin_changes`) before any edit and close it (`end_changes`) after,
  so every kept edit can be listed (`list_changes`) and taken back (`revert_changes`).

## 1. Find the motif

- Read the melody and the accompaniment (`get_notes` per track, `analyze_harmony` for the chords; `project_summary`
  or `get_markers` for the sections). From the notes, name:
  - the recurring motif (its pitches and onsets, as bar positions);
  - its phrase boundaries;
  - its rhythmic signature;
  - its stressed notes (long notes, downbeats, the high point);
  - its meaningful variations (for example a changed ending in the last phrase). A deliberate variation is part of
    the song, not a mistake to "fix".
- Compare the **same motif across repetitions**, by rendering each repetition over the same length of bars:
  1. in the mix (`export_mix` with `section` or `from` / `to`), for example chorus 1 against chorus 2;
  2. in isolation (`export_mix` with `tracks`: the melody track only). `scripts/listen.py notes` on the isolated
     render checks the onsets and pitches against the MIDI.
  If the isolated melody is the same in both repetitions but the mixes differ, the cause is in the accompaniment.
- Keep the recurring idea apart from similar background figures. A background figure can share the hook's pitches
  (for example an arpeggio cycling through the hook's first notes) but repeats on a different rhythmic level or in
  every beat, and sits on another track. Name it as a possible competitor, not as the hook.
- Find competing attacks from the MIDI: accompaniment onsets on or just before the hook's stressed notes, and
  accompaniment notes in the hook's register or on its pitch. `compare_tracks` over the passage shows which tracks
  share a band and when (`overlap`, `strongest_ranges`); a shared band is a reason to listen, not proof.

## 2. Change the accompaniment first

- Use `find_events` to locate competing attacks at the hook entrance. If a double disappears, check
  `trace_signal` on its channel and group first. Keep the hook locked while testing an accompaniment change.

- Protect what the musician fixed: lyrics, pitches, rhythm.
- Test an **accompaniment-only** change first, on the competing track's part. Examples:
  - thin a competing line (`create_variations` kind `sparse`);
  - leave space before or under a stressed hook note: write that candidate yourself (kind `notes`). `sparse` with
    `focus` only makes space around pitches inside the same part, not around another track's notes;
  - move an answer, or soften the competing attacks (kind `dynamics`).
- Check that the melody is intact after every trial: read the melody with `get_notes` before and after, and compare
  ids, positions, pitches, lengths and velocities.
- Offer a melody or rhythm alternative only if the request allows it. Then use `create_variations` on the melody
  part with `lock` for what stays fixed (for example `first_of_bar`, or the stressed notes' ids).

## 3. Candidates

- Every candidate is tightly scoped (one part, one section) and revision-bound (`create_variations` returns a
  `revision`), and the original (kind `original`) is one of them.
- Hear them with `create_variations` and `preview` (`listen: "mix"` to hear the hook in context): each candidate is
  written, rendered and undone. Repeat the **same** `variations`, constraints and `revision` as the proposal, or the
  call is refused.
- Compare at a matched level. Use a blind, anonymous audition (#76): `audition_takes` `prepare` with the preview
  renders (file and revision) and `anonymous: true`, heard with `preview_audio(audition, take)`. It already matches
  levels; do not match them again.
- Renders of an unchanged passage can differ (synths with free-running oscillators or random modulation). Before you
  call a measured difference a change, call `measure_render_variation` over the same range and judge each candidate
  with `analyze_audio` (`compare_to` the original, `baseline`). Within the spread means no measurable difference.
- Describe the differences with timestamps (project bars, and the time in the clip from `preview_audio`'s bar
  lines), for example "in bar 33 the guitar attack lands with the hook's stressed note":
  - singability;
  - contour;
  - contrast;
  - competing attacks;
  - repetition.

## 4. Decide

- Record the musician's preference **separately** from your own assessment. The musician picks in the MCP for Cubase editor;
  `audition_takes` `status` shows that pick, `reveal` what each take was. Never vote for a take you did not hear.
- A tie is allowed, and so is "keep the original". Two identical versions (an A/A pair) should give no preference.
- Never claim a benefit you did not hear.
- Keep only the chosen edit, and only when that is authorized: `create_variations` with `apply` (the chosen id and
  the same revision) inside the change set. Then check that the melody is intact and report the recovery
  (`revert_changes` on the set, or `undo` with the returned `undo_steps`).
