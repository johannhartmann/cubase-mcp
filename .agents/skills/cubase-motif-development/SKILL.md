---
name: cubase-motif-development
description: Develop a short motif through a song in Cubase (sequence, inversion, rhythmic displacement, augmentation, fragmentation, register and harmony changes) so each section varies it instead of repeating it, and hear the variants in place. Use when a hook or riff repeats unchanged and the musician wants it to evolve, or wants material for a new section built from an existing idea. Not for writing a first hook (use cubase-topline) or finding out why a hook gets lost (use cubase-hook-clarity).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# Develop a motif

**Trigger example:** "The riff is the same in every chorus. Give me versions that grow through the song, and
something built from it for the bridge."

Follow `cubase-listening`. A variant must still be heard as the motif: judge recognizability and change together,
by ear, in context. If no audio block reached you, say so and name what remains unheard.

## 0. Scope

- Read `cubase_status` (edition, `cubase.limits`).
- Ask which motif (a part, a selection: `get_selection`, or bars on a track), where the variants go, and what is
  fixed. Without an answer the first statement of the motif stays exactly as it is.
- Open a change set (`begin_changes`) before the first edit and close it (`end_changes`) after the last.

## 1. Pin down the motif

- Search `find_events` on the motif track for its opening pitch. Use `get_notes` around each hit
  to confirm the rhythm and interval pattern. Check transposed returns without the pitch filter.

- `get_notes` over the motif: its pitches, onsets and lengths as positions. Name its identity in one line: the
  interval shape (for example "up a fourth, down a step, down a step"), the rhythm (for example "two eighths and a
  dotted quarter"), and its harmonic position (which chord tones it outlines: `get_chords_and_keys` or
  `analyze_harmony`).
- Find where it recurs (`get_notes` of the same track over the song, or `project_overview` for copied parts) and
  which statements are already varied: a deliberate variation is part of the song.

## 2. Choose techniques per place

Plan, per statement, one technique and why it fits that place in the form:

| technique | what changes | good for |
| --- | --- | --- |
| repetition with a new ending | last note or two | answering a first statement |
| sequence | the whole shape a step or third higher or lower | building a pre-chorus |
| transposition to fit a new chord | pitches adjusted to the chord tones, shape kept | a new harmony under the motif |
| inversion | intervals turned upside down | a bridge, a countermelody |
| rhythmic displacement | starts an eighth or a beat later or earlier | a second verse, syncopated energy |
| augmentation or diminution | note values doubled or halved | a slow bridge, a climax |
| fragmentation | only the head (first two or three notes), repeated | a build-up, an outro |
| register or octave | an octave up or down, or another instrument | the last chorus, an answer |

Keep at least one element of the identity (shape or rhythm) in every variant; changing both makes a new idea.

## 2a. Compare the sections the motif lives in

Per section, over windows of the same length (`get_notes` of the lead): the first attack relative to the downbeat,
attacks per bar (a melisma counts once), the longest note, the highest note, the last rest, and which part leads.

| finding | change | check |
| --- | --- | --- |
| verse and chorus start alike | move one start before or after the downbeat; keep the target note where it is | does the line before it still have room? |
| verse and pre-chorus are both busy | gather the pre-chorus on fewer syllables; stretch the key vowel or add a rest | is the release audible without the drums? |
| the pre-chorus uses up the peak | save the longest note for the second half of the chorus, or answer the high build-up low and short | is the chorus a new section at the same level? |
| sections feel unconnected | take the last two to four notes of the answer as an intro riff or a verse ending, rhythm or intervals kept | name the source and target positions of the fragment |
| verse two starts like a copy | a new observation on the familiar contour, or a second voice answering the line for the first time | what is new in its first phrase already? |
| the finale only repeats | bring a known riff in early, or set a melody heard alone before against the hook | if both carry new words, move the counter-line into the gaps |

Add a pre-chorus or bridge only when it does one of these jobs; otherwise try the direct cut.

## 3. Write and hear the variants

- Write each variant as a candidate on the part where it will play: `create_variations` with kind `notes` (you
  write the notes, `start` in beats from the part start), kind `anticipate` for a displacement by `step` beats, or
  kind `dynamics` for new accents. The original is always one candidate.
- `lock` (for example `first_of_bar`) keeps notes exactly as they are, for every candidate of the call: a sequence,
  inversion or transposition changes those notes and is then refused at `preview`. Lock only for variants that keep
  the locked notes (a new ending, a displacement of the rest), or propose the pitch-changing variants in a call
  without `lock`.
- For a new section built from the motif, write onto a new part (`write_notes`) and treat it like any candidate.
- Hear them in place with `preview` and `listen: "mix"`; compare blind with `audition_takes` (`anonymous: true`).
- Say for each, with times in the clip: is the motif still recognizable, what is new, does it fit the chord under it
  (a clash on a strong beat is a reason to adjust the pitches), does it serve the section's role.

## 4. Keep

- Record the musician's picks apart from your assessment and keep only those (`create_variations` `apply`, with the
  same `revision`). Read the first statement again (`get_notes`) and confirm it is unchanged.
- Report the plan as placed (bar, technique, kept or not) and the recovery (`list_changes`, `revert_changes`).
