---
name: cubase-lyrics-to-melody
description: Write or revise song lyrics in a character's voice and fit them to a melody that exists in Cubase, syllable by syllable, with stresses, vowels, breaths and phrase rhymes checked against the notes. Use when the musician has a vocal melody (MIDI or a guide part) and wants words for it, wants a hook line or a verse rewritten, or wants to know why a line sings badly. Not for writing the melody (use cubase-topline) or hearing the words sung (use cubase-vocal-direction).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# Lyrics on a melody

**Trigger example:** "The chorus melody is on the Lead track. Write words for it: she still has the key to his
flat, and the second line should turn the first one around."

Follow `cubase-listening` for the melody and the backing. Words are not heard here: Cubase plays the melody on an
instrument, nobody sings the lyric. A setting is checked on the note grid (positions, lengths, stresses, vowels),
and the report says so. To hear the words sung, a synthetic voice sings a demo (`cubase-vocal-direction`); a sung
guide by a person needs a recording (`cubase-take-coach`). For a melody that does not exist yet,
write it with `cubase-topline` first, or alongside: this skill hands it the stresses and free slots.

## 0. Scope

- Read `cubase_status` (edition, `cubase.limits`).
- Ask: the language, the section, what is fixed (lines, the title, the melody), who sings to whom, and what the
  song is about. Keep the musician's language, register and point of view; change only the lines asked for, and
  keep the strongest unusual phrase of an existing lyric.
- A fixed melody keeps every note: position, length, pitch. Words never add or move attacks there.
- Open a change set (`begin_changes`) before the first edit and close it (`end_changes`) after the last. Most of
  this skill writes nothing into the project; markers are the exception.

## 1. Read the melody as a grid

- Find the lead with `find_tracks`. Use `find_events` to separate overlapping guide parts, then
  `get_notes` to confirm one voice and its phrase breaks. If two tracks
  are equally likely and the choice changes the words, ask.
- Per phrase, from `get_notes`: each note's position, pitch and length, the rests (breaths), and the target note
  at the end. Under each long note, the chord: `get_chords_and_keys`, else `analyze_harmony`.
- Weigh each slot. A slot is strong when it is long, on a strong beat, syncopated (an early attack held over the
  beat), reached by a leap, repeated, or preceded by a rest. Sentence focus and word stress are different things:
  a pronoun can carry the main stress when the line turns from "I" to "you".
- Render the section once (`export_mix` with `from` and `to`, then `preview_audio`) and hear where the melody
  breathes and where the backing leaves room.

## 2. Find the speaker

Write down, for yourself, in one line each: who speaks to whom, what they want, what they would admit, and what
slips out by accident. Pick an action in which the contradiction shows. Autobiographical details come only from
what the musician gave you.

For an open hook, try two speech acts (a plea and a threat; a shrug and an accidental confession) and keep the one
that gives the character an attitude and leaves the next verse something to tell.

| when the line reads like this | rewrite it concretely |
| --- | --- |
| anyone could sing it | replace the feeling's name by what this person does at a particular door, in a chat, at the kitchen table; take the place from the scene |
| the chorus answers a question settled long ago | move the verdict, the place or the decisive name from the verse into the hook |
| the title seems stuck on | leave a question, sentence or claim open right before it; the title must close it or turn it around |
| verse two paraphrases verse one | let the other person react, show what the decision costs, or tell the action left out so far |
| the punchline explains itself | cut the explaining afterthought; check whether two concrete observations carry the contradiction already |
| the last repeat feels empty | change only the line before the title, so a strength now sounds like a weakness, a promise like an excuse, a question like an answer |

## 3. Set the words

1. **Anchors first.** Put the decisive verb, image or title word on the strongest slots, then fill the run-up and
   the trailing syllables. Use the pronunciation as sung; write contractions only where the character would say
   them.
2. **Articulation.** On long notes, hold the vowel core. Plan the glide of a diphthong and get out of a final
   consonant before the next attack. Check exposed vowels in the register where they fall; MIDI alone says nothing
   certain about a voice's limits.
3. **Repair locally.** Too many syllables: cut filler words first, then change the word order, then replace the
   whole word group. Free notes left over: stretch a carrying vowel over several notes (a melisma), if the phrasing
   allows it. Never invent attacks in a fixed melody.
4. **Parallel phrases.** After counting, compare where the main stresses and vowel cores fall in phrases that share
   a shape. A stress moved on purpose must carry a trait or a punchline; check it against the natural spoken line.
5. **Conflicts.** When both the wording and the melody are fixed and a stress cannot fit, mark the word and the bar,
   deliver the rest, and give the smallest alternative (a word or a note) separately.

## 4. Phrase rhymes

- From the target word, go back to the last stressed vowel and the sounds after it. For multi-syllable rhymes, look
  for the stressed vowels before it at the same rhythmic distance, across word boundaries.
- Compare by sound: vowel quality, stress, syllable distance, ending. With a repeated end word, check whether the
  passage before it rhymes on its own.
- Example, an imperfect phrase rhyme: **PA**-per **WALLS** and **NA**-ture **CALLS** share the stressed vowels of
  "pa-" and "na-" and the ending of "walls" and "calls"; the unstressed middle differs. Put them on the same figure
  only if both lines can take that stress.
- On a conflict, keep the believable statement with the right stress, then look for a closer-sounding version. Drop
  a rhyme for which the character would have to change vocabulary.

## 5. Deliver and mark

- **Lyrics only:** the finished lines with their section names. Keep variants and syllable counts to yourself
  unless asked.
- **Lyrics to notes:** a table per phrase: note position, pitch, length, syllable, and a mark for a vowel held over
  the next note (a melisma, for example `_`). Check every syllable against the text and every note against
  `get_notes`: one syllable per attack, no attack left without one, no note moved.
- This server cannot write lyrics onto notes. Where the musician wants the words in the project, put each line on a
  marker at its phrase start (`write_markers` with `add`, `pos` and `name`) and say that they are markers.
- Say plainly what was checked on the grid only and that the words were not heard sung.

## Worked example (fixed notes)

4/4 at 104 bpm, Am7 to G. Pitches as MIDI numbers (60 = C3 in Cubase), positions as bar.beat.sixteenth, lengths
in sixteenths. Line 2 uses the same figure two bars later.

| position | 1.1.3 | 1.2.1 | 1.2.4 | 1.3.1 | 1.4.3 | 2.1.1 |
| --- | --- | --- | --- | --- | --- | --- |
| pitch | 64 (E3) | 67 (G3) | 64 (E3) | 69 (A3) | 67 (G3) | 74 (D4) |
| length | 2 | 3 | 1 | 6 | 2 | 8 |
| line 1 | I | KEEP | the | SPARE | key | STILL |
| line 2 | you | CHANGED | the | LOCK | last | SPRING |
| rejected | I | STILL | have | the | SPARE | key |

The rejected line puts "the" on the longest note of the bar (1.3.1) and the unstressed "key" of "spare key" on the
highest, longest note. The first version fixes both. Repeat "I keep the spare key still" after line 2: now it gives
away that the key has been useless since spring.
