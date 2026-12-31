---
name: cubase-vocal-direction
description: Turn a melody and its lyrics in Cubase into a sung demo with Omnivocal, the singer that comes with Cubase (through sing_melody), check that every syllable sits on its note, listen for words, stress, breath and range, and direct the voice (singing style, power, air, formant, vibrato), comparing versions blind. Use when the musician wants to hear a topline sung before anyone records it, wants a vocal demo for a song draft, or asks why a line does not sing well. Not for writing the melody or the words (use cubase-topline or cubase-lyrics-to-melody) or backing vocals (use cubase-vocal-arrangement).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, Omnivocal (comes with Cubase; its terms of use accepted once in its window), and the cubase-tool-guide and cubase-listening skills. Works with cubase-topline, cubase-lyrics-to-melody and cubase-song-audition.
---

# Direct a sung demo

**Trigger example:** "Here is the chorus melody and the words. Let me hear it sung, and make it sound
more intimate."

Follow `cubase-listening`: judge only audio you received. If no audio block reached you, say so, report what the
project data shows (notes, syllables, positions) and stop before any claim about how it sounds.

A sung demo is a guide, not the record. The voice is synthetic: it shows whether the words fit the notes, where the
line strains and how a section should feel. It does not show what a singer will make of it. Say this in the report.

## 0. What is needed

- The melody as notes on a MIDI or instrument track, **one voice**: no two notes at the same time. A double or a
  harmony goes on its own track and gets its own voice (`cubase-vocal-arrangement` plans them).
- The lyrics, or the decision to hear the line on "la" first (no lyrics: every note is sung on "la").
- An instrument track for the voice (`add_track` type instrument). `sing_melody` loads Omnivocal there.
- Omnivocal's terms of use, accepted by the musician once in its window. Until then every render is silent; only the
  musician can accept them.
- The language: english or japanese. For words in another language say that Omnivocal does not sing it; a line written
  as it sounds in English gives the melody, not the pronunciation.

## 1. Fit the words to the notes

Use `find_tracks` to separate the intended melody from harmony guides. Use `find_events` on that
track to locate phrase boundaries and check overlapping parts. Keep the pickup and any tied first vowel
in the same phrase when reading the notes.

Read the melody with `get_notes` over the passage. Write the lyric syllable by syllable, one syllable per note:

| Notation | Meaning |
| --- | --- |
| `never let go` | three words, three notes |
| `ne-ver` | one word split into two syllables, two notes |
| `go - -` | a lone hyphen holds the syllable before over the next note (a melisma): three notes, one vowel |

Keep the real spelling: the hyphen tells the voice which syllables make one word. Listen to split words first.

Punctuation is ignored. Before singing, check on the grid (`cubase-lyrics-to-melody` gives the full method):

- stressed syllables on strong beats or long notes; an unstressed syllable on a downbeat sounds wrong even sung well;
- open vowels on long and high notes; short closed syllables ("it", "the") on short notes;
- a breath: a rest of at least an eighth note before a phrase that follows a long one;
- the range: the lowest and highest note of the line, and how long it stays near either end.

`sing_melody` refuses a lyric whose syllable count differs from the note count and names both numbers; fix the
lyric or the notes, never pad with filler syllables silently.

## 2. Sing

`sing_melody` with `track` (the voice track), `melody` (`track`, and `from` / `to` for a passage), `lyrics` and
`language`. Its result lists the line: position, pitch and syllable of each note. Compare that list with the lyric you
meant before you listen.

Render with `export_mix` (`tracks`: the voice track alone; it waits until the voice is ready) and in context
(`render_contexts`: the mix, the voice alone, the mix without it). If the voice alone is silent, ask the musician to
open Omnivocal's window once and accept its terms of use, then render again.

The line is on the voice track as ordinary notes with lyrics. Change a word or a note there with `write_notes`
(`lyric`) or `edit_notes`, or sing again: that replaces the notes in the same range, and `undo` brings them back.
Another instrument on the track is replaced only with `discard: true`: ask before that.

## 3. Listen

One pass on the voice alone, one in the mix, with times in the clip:

- the words actually understood (write what you hear, not the intended line);
- syllables that land on the wrong beat or get cut short;
- where the line strains (thin or forced at the top, mumbled at the bottom);
- where a breath is missing or a phrase runs on;
- in the mix: where the voice is covered, and by what.

| Symptom | Likely cause | One counter-test |
| --- | --- | --- |
| a word not understood | a consonant cluster on a short note, or the word on a weak beat | move the word to a longer note, or split the syllables differently |
| a split word has the wrong vowel | the syllables are not joined, or split at the wrong place | join them with a hyphen, or split the word elsewhere |
| a stress sounds wrong | the unstressed syllable sits on the downbeat | shift the line by one note, or swap two words |
| a phrase sounds breathless | no rest before it | shorten the last note before it by an eighth |
| the top note sounds forced | the range, not the performance | the line an octave or a third lower (`cubase-topline`) |
| the voice is flat over a long note | no movement | more vibrato (step 4) |
| the section sounds the same as the one before | the same voice settings everywhere | that section on a second voice track with its own settings (step 4) |

## 4. Direct

Omnivocal's settings hold for its whole track. Read them with `get_plugin_params` (`slot`: "instrument") and change one
at a time with `set_plugin_params`, then render and compare (step 5):

| Setting | Use |
| --- | --- |
| Singing Style | the character of the voice |
| Power | lower for a quiet, close line, higher for a lift; it changes the level a lot |
| Air | breath in the tone; the effect is small |
| Formant | the timbre, darker or lighter; small steps |
| Vibrato | how much held notes move |

For a section that needs its own performance, put it on a second voice track with its own settings and leave the first
one empty there. Balance the tracks with the mixer, not with Power.

A change that makes the voice louder also changes what you hear. When you compare it with the version before, let the
audition match levels, and say whether the difference you hear is more than level.

## 5. Compare

Render each version over the same window. Use `audition_takes` as `cubase-song-audition` describes: blind, level
matched, with a control, and a second round in another order (`round_of`) before you call a preference stable. Keep
the setting that wins; record what each version changed.

## 6. Report

- the singing style, the language, the passage, the lyric as sung (from the result's line);
- what was heard, with times, and what was only checked on the grid;
- each setting tried, what it changed audibly, and which was kept;
- what a real singer should be told (the places where the synthetic voice strained or the words were unclear);
- the limits: a synthetic voice, a language it may not sing natively, audio not received.

A real take comes next with `cubase-take-coach`.

## Check independent singing takes

For a repeatability check, keep the same notes, syllables, tempo, plug-in parameters, routing and range. Use `measure_render_variation` with `tracks: [voice_id]` and `renders: 3`. A solo Omnivocal track activates the musical check automatically. For existing independent solo takes use `files` and `vocal: true`. Never count copies of one print as independent takes.

Follow cubase-listening to compare verse, hook and flagged passages across takes. Judge pitch, timing, stress, timbre and intelligibility. A different waveform alone is not a defect. Report any specific audible differences separately from the numerical screen. For exact stem delivery follow cubase-delivery.
