---
name: cubase-rhythm-section
description: Write a bass line and a drum part that fit an existing chord progression and groove in Cubase, lock the bass to the kick, and check the pocket by ear. Use when the musician has chords or a sketch and wants a rhythm section, or a bass line under existing drums, or drums under an existing bass. Not for making existing parts sound played (use cubase-performance-realism) or other chords (use cubase-reharmonize).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# Bass and drums for a progression

**Trigger example:** "Here are my chords for the verse. Write a bass line and a simple drum groove that sit
together, laid back, around 92 bpm."

Follow `cubase-listening`. The pocket is something you hear: bass and kick landing together, the bass leaving room
for the snare and the vocal. If no audio block reached you, say so and name what remains unheard.

## 0. Scope and edition

- Read `cubase_status` (edition, `cubase.limits`). Elements has fewer instrument tracks; count before adding.
- Ask what exists and what is fixed: chords only, drums only, bass only, a reference groove, the feel (straight,
  swung, half-time), the genre. An existing part the musician played stays untouched; new parts go on new tracks.
- Open a change set (`begin_changes`) before the first edit and close it (`end_changes`) after the last.

## 1. Read harmony and groove

- Chords: `get_chords_and_keys`; where the chord track is empty, `analyze_harmony` (state your reading where it is
  `ambiguous`). Note the harmonic rhythm: where chords change, and which changes are anticipated.
- Groove of what exists: `analyze_timing` on the drums (the kick with `pitches`, then the snare) or on a played part:
  `swing`, mean offset, and the per-step `groove`. A part played behind the beat sets the feel; a new part should
  match it, not the grid.
- Tempo and meter from `project_overview`.

## 2. Write the drums (when none exist)

- Add an instrument track (`add_track`) with a drum kit (`list_presets` with a query such as "Kit"; `load_preset`).
  The kit's map decides the pitches: read the preset's note names if it reports them, otherwise use the General
  MIDI map (36 kick, 38 snare, 42 closed hi-hat, 46 open hi-hat, 49 crash) and check one bar by ear.
- Start simple: kick on the chord changes and the strong beats, snare on the backbeat (or beat 3 in half-time),
  hats in the subdivision the feel needs. Vary the last bar of each four (a fill or a dropped kick).
- Velocities carry the groove: accented backbeat, softer ghost notes, hats alternating.

## 3. Write the bass

- Add a bass track. The bass states the harmony: root on the chord change (or the slash chord's bass), then motion
  that leads to the next root (fifth, octave, approach notes a step or half step away, chord tones on strong beats).
- Rhythm with the kick: place bass attacks on kick hits, especially on the downbeat and the chord changes; let the
  bass rest where the snare and the vocal need room.
- Register: MIDI 28-55 for most bass sounds (60 = C3 in Cubase). Avoid fast lines below 33; they turn to mud.
- Alternatively, a quick root-note bass: notes in the rhythm you want on the new track (any pitch, for example 36),
  then `follow_chord_track` with mode `root_notes`: Cubase moves them to each chord's root. Switch the track back
  to `off` before editing it by hand, or Cubase recomputes the notes on the next chord change.

## 3a. Kick and bass as one part

Use `find_tracks` to distinguish the kick source from its group and returns. For MIDI drums, look up
the actual kick mapping first. Use `find_events` with `kind: "note"` and that pitch on the drum track,
then query bass notes separately over the same bars. Include one preceding beat to catch a held bass.
If attacks vanish in the mix, check each channel with `trace_signal` before shifting notes.

- Write attacks and ends: for the kick its attacks, for the bass also pitch, length and the gap to the next attack.
  A MIDI note end is not the sound's end; the decay is heard in the render.
- Try two relationships: kick and bass together on the main accent, and somewhere else the bass between two kicks.
  Remove extra attacks when the groove gets clearer without them.
- Motion: with open harmony, hold one bass note under several chords (a pedal), and in a later repeat move to the
  second chord's root only on that chord. Name the chords this makes, bass included. With a fixed chord plan, stay
  on its bass notes.
- Decay: when the pulse blurs, shorten long bass notes or the sample's end first. A long, tuned kick or 808 decay
  has a pitch: check it against the bass. Try ducking (`set_sidechain` with the kick as source on a compressor of
  the bass) only when the overlap itself is wanted.

## 4. Lock the pocket

- `transfer_groove` from the drums (`source`, `source_pitches` the kick) to the bass, `dry_run` first, then with
  `strength` 0.5-1 and `velocity` if the kick's accents should carry over. For an audio drum loop, the same with the
  audio track as `source`.
- Alternatives worth hearing: the bass anticipating the chord changes by an eighth (`create_variations` kind
  `anticipate`, `step` 0.5), a sparser version (kind `sparse`), the original.

## 5. Listen

- Render the bass and drums alone, then in the mix (`export_mix` with `tracks`, then without). Hear the candidates
  through `create_variations` `preview` with `listen: "mix"`, and compare them blind with `audition_takes`.
- Counter-check by rendering: kick alone, bass alone, both, then with the vocal (`export_mix` with `tracks`). A
  weaker attack when both play is a reason to check phase and timing; the MIDI grid alone proves no cancellation.
- Check, with times in the clip: do kick and bass attacks coincide where planned (`listen.py notes` on the bass
  alone gives the onsets)? Is the low end clean, or do bass and kick blur (`compare_tracks` `overlap` is a reason to
  listen, not proof)? Does the bass outline the chords, and does the groove match the existing feel?
- Keep only what the musician picks (`create_variations` `apply`), report the recovery (`list_changes`,
  `revert_changes`).
