---
name: cubase-topline
description: Write melody candidates (a vocal topline or an instrumental lead) over an existing chord progression in Cubase, shaped by contour, range and phrase, optionally set to given lyrics with their stresses, and compare them by ear. Use when the musician has chords or a backing and wants a melody, or wants a lyric set to music. Not for words on an existing melody (use cubase-lyrics-to-melody), a second line around a lead (use cubase-counterline) or a whole song (use cubase-song-session).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# Write a topline

**Trigger example:** "I have the chords for the verse and chorus. Write me two or three melody ideas for the
chorus, singable for a tenor, and set these lines: ..."

Follow `cubase-listening`. A melody is judged by singing it in your head against the backing: hear the candidates
in context before saying one works. If no audio block reached you, say so and name what remains unheard. For a
melody the musician already recorded, use `cubase-phrase-to-part`; for one that exists but gets lost, use
`cubase-hook-clarity`.

## 0. Scope

- Read `cubase_status` (edition, `cubase.limits`).
- Ask: which section, the voice or instrument (and so the range), the lyrics if any, the mood, a reference. Without
  an answer the backing stays exactly as it is and the melody goes on a new track.
- Open a change set (`begin_changes`) before the first edit and close it (`end_changes`) after the last.

## 1. Read the ground

- Use `find_tracks` to identify competing lines and `find_events` with `kind: "note"` across the
  proposed entrance. Check for held notes from the pickup before leaving space for the first syllable.

- Chords and key: `get_chords_and_keys`, else `analyze_harmony` (state your reading where it is `ambiguous`).
- Sections and tempo: `get_markers`, `project_overview`.
- What already moves: `get_notes` of busy parts (an arpeggio or a riff in the melody's register competes with it).
- Render the section once without a melody and listen for the space: where the backing leaves gaps, where it
  pushes.

## 2. Set the words (when there are lyrics)

For more than a few given lines (writing the words, a character's voice, phrase rhymes), use
`cubase-lyrics-to-melody`; the basics:

- Split each line into syllables and mark the stressed ones as you would speak them.
- Stressed syllables go on strong beats or on longer or higher notes; unstressed ones on weak beats and shorter
  notes. Never put a stressed syllable on a short weak-beat note followed by an unstressed syllable on a downbeat.
- Long vowels can hold; closed syllables ("-ck", "-t") end short.
- Leave a breath (a rest of at least an eighth) between lines.
- Report the setting as a table: syllable, position (bar.beat), length, stressed or not.

## 3. Write the candidates

Write two or three candidates that differ in one clear way, plus a description of each:

- **Range:** state it as MIDI numbers (60 = C3 in Cubase). Common singing ranges: soprano 60-81, alto 53-74,
  tenor 48-69 (sung an octave lower than written in notation; write sounding pitches), bass 41-64. Keep a verse in
  the lower part of the range and save the top for the chorus.
- **Contour:** one high point per phrase, reached by step or a single leap and left by step the other way. A
  repeated note or a narrow range is a choice (a chant-like verse), not a default.
- **Harmony:** chord tones on strong beats, passing and neighbour tones between them; a held note that clashes with
  the next chord is a deliberate suspension or a mistake to fix.
- **Rhythm:** a motif of one or two bars, repeated and varied (`cubase-motif-development`). Start some phrases off
  the beat; a chorus often starts on or right before the downbeat, a verse later.
- **Contrast:** a chorus melody differs from the verse in range, note lengths or rhythm.

**The hook as call and answer.**

1. Write a short call **A** with a clear pattern of attacks, lengths and rests, and mark the note that carries the
   key word. Without final words, put singable vowels on the notes.
2. Write an answer **B** that changes the attack, the direction or the length of the last syllable, and keeps a link
   to A (for example the same interval at the end).
3. If the chorus needs more room, try **A B A' B'**. Give each variation a purpose (a late high note, an earlier end
   before the riff); an exact repeat keeps the syllable attacks too.
4. A counter-version: keep the pitches and move only the pickup, or keep the rhythm and change only the target note.
   Keep the version with the clearer title stress and the stronger transition.
5. Two reductions, as `create_variations` kind `notes` candidates: every note on one pitch, then every note the same
   length. Whatever still makes call and answer recognizable is the hook's identity: keep exactly that when the
   motif moves to an instrument.
6. A surprising entrance in 4/4: eight eighths grouped 3 + 3 + 2 (accents on 1, the "and" of 2, and 4), the answer
   leaving out the next downbeat, the pulse kept steady in another track. Drop it if it moves a word stress.

**Melody from the lyric's dramatic task** (when the words exist and the tune is open):

| the line has to | try |
| --- | --- |
| sound casual or superior | start just before the downbeat, leave the first strong beat free, put the key word on beat 2; compare with the straight version |
| land a short title call | a long, smooth line before it, short notes on the call, the drums marking the answer |
| carry many details (a verse) | vary the line starts, lead two endings to the same two or three notes, save a note or a striking rest for the chorus |
| slip a private remark into a big plea | the afterthought lower, narrower and over thinner backing |
| imagine another life for a moment | a different harmony under the same contour, back to the old one on the familiar line; check the range and the bass at the join |

Write each candidate onto the melody track with `write_notes` (a lead preset or a vocal-like sound via
`load_preset`), or propose them all at once on one part with `create_variations` kind `notes` and hear them with
`preview` and `listen: "mix"`; the part stays as it was.

## 4. Listen and compare

- Compare the candidates at matched level, blind: `audition_takes` with the preview renders and `anonymous: true`.
- Say for each, with times in the clip: where it clashes or rubs with the chords, whether the high point lands where
  the section peaks, whether the lyric stresses fall right, whether it stands apart from the backing.
- Check the written notes against your stated range (`get_notes`) and list any note outside it.
- Record the musician's pick apart from your assessment; keep only that one (`create_variations` `apply`) and report
  the recovery (`list_changes`, `revert_changes`).
