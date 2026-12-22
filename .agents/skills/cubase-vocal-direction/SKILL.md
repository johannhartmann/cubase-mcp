---
name: cubase-vocal-direction
description: Turn a melody and its lyrics in Cubase into a sung demo with a synthetic voice (Synthesizer V Studio through sing_melody), check that every syllable sits on its note, listen for words, stress, breath and range, and direct the performance section by section (tension, breathiness, loudness, vibrato), comparing versions blind. Use when the musician wants to hear a topline sung before anyone records it, wants a vocal demo for a song draft, or asks why a line does not sing well. Not for writing the melody or the words (use cubase-topline or cubase-lyrics-to-melody) or backing vocals (use cubase-vocal-arrangement).
compatibility: Needs a running Cubase with the cubase-mcp server connected to the agent as an MCP server, Synthesizer V Studio (Dreamtonics) with at least one voice installed, and the cubase-tool-guide and cubase-listening skills. Works with cubase-topline, cubase-lyrics-to-melody and cubase-song-audition.
---

# Direct a sung demo

**Trigger example:** "Here is the chorus melody and the words. Let me hear it sung, and make the second line sound
more intimate than the first."

Follow `cubase-listening`: judge only audio you received. If no audio block reached you, say so, report what the
project data shows (notes, syllables, positions) and stop before any claim about how it sounds.

A sung demo is a guide, not the record. The voice is synthetic: it shows whether the words fit the notes, where the
line strains and how a section should feel. It does not show what a singer will make of it. Say this in the report.

## 0. What is needed

- The melody as notes on a MIDI or instrument track, **one voice**: no two notes at the same time. A double or a
  harmony goes on its own track and gets its own voice (`cubase-vocal-arrangement` plans them).
- The lyrics, or the decision to hear the line on "la" first (no lyrics: every note is sung on "la").
- An instrument track for the voice (`add_track` type instrument). Singing replaces its instrument.
- The voice and the language. An unknown `voice` is refused with the list of installed voices; pick one whose
  character suits the brief and say why. Languages: english, japanese, mandarin, cantonese, spanish, korean. For
  words in another language, either sing them with the sounds of a supported one (write the lyric as it sounds, or
  use a user dictionary of Synthesizer V with `dictionary`) or say that pronunciation cannot be judged.

## 1. Fit the words to the notes

Read the melody with `get_notes` over the passage. Write the lyric syllable by syllable, one syllable per note:

| Notation | Meaning |
| --- | --- |
| `never let go` | three words, three notes |
| `ne-ver` | one word split into two syllables, two notes |
| `go - -` | a lone hyphen holds the syllable before over the next note (a melisma): three notes, one vowel |

The voice pronounces each syllable as a word of its own: `wea-ther` is sung "wee-ther", `ne-ver` "nee-ver". Spell a
split word by its sound, `weh-ther`, `neh-ver`, `biz-ness`, and keep the real spelling in the lyric sheet. Then listen to
those words first.

Punctuation is ignored. Before singing, check on the grid (`cubase-lyrics-to-melody` gives the full method):

- stressed syllables on strong beats or long notes; an unstressed syllable on a downbeat sounds wrong even sung well;
- open vowels on long and high notes; short closed syllables ("it", "the") on short notes;
- a breath: a rest of at least an eighth note before a phrase that follows a long one;
- the range: the lowest and highest note of the line, and how long it stays near either end.

`sing_melody` refuses a lyric whose syllable count differs from the note count and names both numbers; fix the
lyric or the notes, never pad with filler syllables silently.

## 2. Sing

`sing_melody` with `track` (the voice track), `melody` (`track`, and `from` / `to` for a passage), `lyrics`,
`voice` and `language`. Its result lists the line: position, pitch and syllable of each note. Compare that list with
the lyric you meant before you listen. The voice follows the project tempo.

The voice renders in the background: wait about ten seconds, then render with `export_mix` (`tracks`: the voice
track alone) and in context (`render_contexts`: the mix, the voice alone, the mix without it). A silent render right
after singing: wait and render again before you conclude anything.

Singing again on the same track needs `discard: true`: the previous line is replaced. A line made by
`sing_melody` comes back from the same melody, lyrics and direction. A line someone edited in Synthesizer V's own
window does not: ask before replacing it.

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
| a split word has the wrong vowel | its syllable read as a word of its own | spell that syllable by its sound (step 1) |
| a stress sounds wrong | the unstressed syllable sits on the downbeat | shift the line by one note, or swap two words |
| a phrase sounds breathless | no rest before it | shorten the last note before it by an eighth |
| the top note sounds forced | the range, not the performance | the line an octave or a third lower (`cubase-topline`) |
| the voice is flat over a long note | no movement | `vibrato` above 1 over that range |
| the section sounds the same as the one before | the same direction everywhere | a direction for that range (step 4) |

## 4. Direct

`direction` shapes the performance over ranges (`from` / `to`) or, without them, the whole line. Change one thing
at a time, sing again (`discard: true`) and compare (step 5). Values:

| Setting | Range | Use |
| --- | --- | --- |
| `tension` | -1..1 | above 0 for pressure and edge (a lift, a climax), below 0 for a relaxed tone |
| `breathiness` | -1..1 | above 0 for an intimate, close sound (verses, a quiet bridge); it also sounds softer |
| `gender` | -1..1 | small values change the timbre (darker above 0, lighter below 0); large ones change the character |
| `loudness_db` | -12..12 | the voice's own level within the line; balance the track with the mixer, not with this |
| `vibrato` | 0..2 | 1 is the voice's own; 0 straight tone, above 1 more on held notes |

Directions are applied with short ramps at their edges. Two ranges that set the same setting may not overlap.
Typical starting points, to be confirmed by ear, not assumed:

- verse close to the listener: `breathiness` 0.3 to 0.5, `tension` -0.2;
- chorus lift: `tension` 0.2 to 0.4, `loudness_db` 2 to 4;
- a last held note: `vibrato` 1.3 over that note only.

A change of direction that makes the voice louder also changes what you hear. When you compare a direction with
the version before, let the audition match levels, and say whether the difference you hear is more than level.

## 5. Compare

Render each version over the same window. Use `audition_takes` as `cubase-song-audition` describes: blind, level
matched, with a control, and a second round in another order (`round_of`) before you call a preference stable. Keep
the direction that wins; record what each version changed.

## 6. Report

- the voice, the language, the passage, the lyric as sung (from the result's line);
- what was heard, with times, and what was only checked on the grid;
- each direction tried, what it changed audibly, and which was kept;
- what a real singer should be told (the places where the synthetic voice strained or the words were unclear);
- the limits: a synthetic voice, a language it may not sing natively, audio not received.

A real take comes next with `cubase-take-coach`.
