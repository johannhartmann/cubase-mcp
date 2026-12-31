---
name: cubase-reharmonize
description: Offer two or three alternative chord paths for a section (substitutions, a new bass line under the same tune, a key change into a section), write them on Cubase's chord track and compare them by ear against the original while the melody stays fixed. Use when the musician wants fresher, darker or more lifting harmony, or asks for a modulation. Not for a new melody over the chords (use cubase-topline) or a new bass line and drums (use cubase-rhythm-section).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# Reharmonize a section

**Trigger example:** "The chorus chords feel predictable. Give me two or three other progressions under the same
melody, and maybe a lift into the last chorus."

Follow `cubase-listening`. Harmony is judged with the melody in context, never from chord names alone. If no audio
block reached you, say so, work from the notes and name what remains unheard.

## 0. Scope and edition

- Read `cubase_status` first: the edition and its limits (`cubase.limits`) decide how many trial tracks you may add.
  Chord track, Follow Chord Track and arranger work in Pro, Artist and Elements.
- Ask what is fixed. Without an answer the melody (pitches and rhythm), the lyrics and the section's length are
  fixed; the bass and the chord instruments may change.
- Open a change set with the musician's words (`begin_changes`) before the first edit and close it (`end_changes`)
  after the last.

## 1. Read what is there

- Find the bass, melody and chord-playing tracks with `find_tracks`. Use `find_events` to inspect
  parts overlapping each chord change. Check ties in `get_notes` before treating a sustained pitch
  as a clash or changing a chord beneath it.

- `get_chords_and_keys` over the section (or `section` for a cycle marker): the authored chords, the key track and
  the tracks that already follow the chord track (`followers`).
- `analyze_harmony` over the same range, resolution `half` if the harmonic rhythm is faster than a bar. Where the
  chord track is empty, its estimate (with `confidence` and `alternatives`) is the original; state the reading you
  take where it is `ambiguous`.
- `get_notes` of the melody track: **keep this result** as the lock. Mark the melody's structural tones (long notes,
  downbeats, the high point, phrase ends) as bar positions with pitch.

## 2. Plan the alternatives

Every candidate must harmonize each structural melody tone as a chord tone or a deliberate tension (9, 11, 13, a
suspension that resolves). Write down, per candidate and bar, the chord and the melody tone's function in it.

Useful moves, one idea per candidate so the musician can hear what each one does:

- **Diatonic substitution:** relative or mediant chords (I to vi or iii, IV to ii), keeping the bass motion smooth.
- **Borrowed colour:** chords from the parallel mode (iv, bVI, bVII in major) for a darker or bittersweet lift.
- **Secondary dominants and approach chords:** V/x or a chromatic approach on the last beat before a target chord.
- **New bass under the same chords:** inversions and a pedal point change the feel without touching the tune.
- **Harmonic rhythm:** twice as many chords in the pre-chorus, fewer in the chorus, or the reverse.
- **Modulation** (when asked): a pivot chord, a dominant of the new key on the last beat before the section, or a
  direct shift (often up a semitone or whole tone for a last chorus). Transposing the melody is a melody change: do it
  only if the scope allows it, and then say so.

Keep the original as one candidate. Two or three alternatives are enough.

## 3. Hear each candidate

The chord track drives the trial; the musician's parts stay as they are.

1. Add one trial instrument track (`add_track`, a pad or piano preset with `load_preset`) and a part over the
   section with a held **triad** per chord (`write_notes`, three notes each, for example 60, 64, 67). Count the
   track against `cubase.limits` first.
2. Make the trial track follow the chord track: `follow_chord_track` with mode `voicings` (smooth voice leading) or
   `chords`. A single held note per chord does not work: in mode `voicings` Cubase leaves it unchanged. Check
   `notes_changed` and read the trial notes back (`get_notes`) after the first candidate. Never switch the
   musician's own tracks to follow without asking: Cubase rewrites their stored notes.
3. Per candidate: `write_chords` with mode `replace` over the section (`dry_run` first shows what would be removed),
   then render the section with the melody and the trial track (`export_mix` with `tracks`), and again in the mix.
   Keep each render's file.
4. After the last candidate, put the original chords back (`write_chords` replace with the first read) or leave the
   chosen one; read `get_chords_and_keys` again to check.
5. Compare at a matched level in a blind audition: `audition_takes` `prepare` with the renders and
   `anonymous: true`, heard with `preview_audio`.

Describe each candidate with times in the clip and bars: where the melody tone sits in the chord (stable, tense,
clashing), where the bass moves against the tune, where the colour changes, and whether a modulation lands. A clash
you hear on a structural tone rules a candidate out, whatever the theory says.

## 4. Decide and keep

- Record the musician's pick separately from your assessment (`audition_takes` `status`, then `reveal`). "Keep the
  original" is a valid result.
- Check the melody against its lock (`get_notes`: same ids, pitches, starts, lengths).
- To carry the chosen harmony into the musician's parts, offer, in this order: their chord instruments follow the
  chord track (`follow_chord_track`, after they agree), you rewrite a part (`write_notes` replace, or
  `create_variations` kind `revoice` with `chords` for the new reading), or they play it themselves.
- Remove the trial track unless the musician keeps it, then close the change set and report the recovery
  (`list_changes`, `revert_changes`). `follow_chord_track` is not in Cubase's undo history; the recovery switches it
  back.
