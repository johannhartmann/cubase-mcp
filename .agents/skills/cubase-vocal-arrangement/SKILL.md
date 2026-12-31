---
name: cubase-vocal-arrangement
description: Plan doubles, backing harmonies and vocal answers around an existing lead, with recording cues and editable guide MIDI. Use when the musician wants backing vocal parts arranged; sung audio still needs a real recording. Not for a sung demo with a synthetic voice (use cubase-vocal-direction) or an instrumental countermelody (use cubase-counterline).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# Backing vocals around a lead

**Trigger example:** "Leave my lead take alone. Give me singable backing parts that emphasize the hook and get out of
the way in the verse."

Follow `cubase-listening`. The deliverable is a **vocal arrangement**: a plan with recording cues, plus guide MIDI
when the musician asks for it. Sung audio needs an actual recording, or a synthesis instrument that is available.
Never pretend the guide is the vocal.

## 0. Scope and recovery

- The lead track is read-only: no `write_notes`, `edit_notes`, `quantize_notes` or `update_events` on it.
- Before anything else, save the lead's notes with `get_notes` (ids, `pos`, `pitch`, `length`, `velocity`). After
  every edit, read them again and compare. Report the result.
- Put your edits in named change sets (`begin_changes` with the musician's words, then `end_changes`). Give the
  change set ids, so `list_changes` / `revert_changes` can take the guides back. Leave the musician's own edits alone.

## 1. Listen to the lead

- Read `project_summary` (sections, tempo) and `get_chords_and_keys`.
- Render the lead alone (`export_mix` with `tracks`) and the full mix, then hear both (`preview_audio`).
  - Start the render one bar before the section: a section render begins on the downbeat and cuts off a pickup.
  - If no audio block reached you, say so. Then work from measurements and MIDI only, and name what stays unheard:
    the words, and how the voices blend.
- Anchor these to project time (`bar.beat.sixteenth.tick`):
  - stressed syllables;
  - held vowels, especially one held over a chord change;
  - breaths;
  - gaps, the room for an answer.
- Mark uncertain words and pitches.
- Reconcile pitch candidates (`listen.py notes`) with:
  - the lead MIDI, if there is any;
  - the chord events (`get_chords_and_keys`);
  - the vocal ranges the musician gave. Write each range as MIDI numbers (C3 = 60).
- On a legato line, `listen.py notes` splits a held sound where its pitch steps. It does not split a step under half
  a semitone, a slide or a note shorter than 60 ms, and a sung syllable on one pitch stays one span. Take the words
  from the lead MIDI or from your ear. Mark as uncertain a span that the lead MIDI shows as more than one note.

## 2. Plan the voices

- Use three types, and keep them apart:
  - **unison doubles**;
  - **independent harmonies**;
  - **call and response**, placed in the lead's gaps.
- For each voice, give:
  - its purpose;
  - its singer and that singer's range;
  - entry and release, as exact positions. A pickup enters before the downbeat, for example `4.4.3.0`;
  - its interval to the lead;
  - its musical position (on the beat, syncopated, sustained);
  - its register.
- Check each voice against the lead notes it overlaps and against the chord events:
  - every note lies inside its singer's range;
  - breath lengths: a voice that runs on for several bars needs a gap to breathe in;
  - voice crossing: a harmony meant to sit below the lead stays below it;
  - clashes with the lead: a second, or a minor ninth, against an overlapping lead note. This matters most on a
    held vowel;
  - a sustained syllable over a chord change: the harmony note must fit both chords, or it moves at the change;
  - an answer releases before the lead's next phrase starts.

## 3. Deliver

- A compact **overdub plan**: voice, words, from/to, notes, and what to sing.
- When asked, **guide tracks**:
  - one per voice (`add_track`, `set_instrument`, `write_notes`). Start `write_notes` at the bar of the voice's
    first entry, so its part does not begin at bar 1;
  - each named as an instrumental guide, for example "BV2 Harmony - guide (instrumental)";
  - read them back with `get_notes`, and check the entry positions and ranges against the plan.
- The lead's events, pitch and timing stay untouched. Compare them with the notes you saved in step 0.
- Say which human takes remain to be recorded: per voice, its singer, range, bars and cue.

## 4. Compare

Resolve the newly created doubles and harmonies with `find_tracks`, then check their entrances with
`find_events`. Exclude the lead and vocal bus. Use `set_mixer` with `tracks` for a common starting level.
After balancing the voices individually, `adjust_levels` moves the stack together without flattening
the blend. For a shared room, verify the return and free slot on each guide before batching `set_send`.
Check the lead alone again if the words disappear.

- Keep the guides below the lead and hold the same fader balance for both renders.
- Render a sparse and a fuller treatment over the same range, with `export_mix` `tracks`: lead, band and the
  chosen guides. Compare them with `listen.py ab` and with `analyze_audio` `compare_to`.
- Do the words, the groove and the next phrase stay clear? Measurements can show added density (crest, low-mid).
  They cannot show whether the words stay intelligible. Say so if you did not hear the renders.
- Once real harmonies are recorded, audition those instead (`audition_takes`, then `preview_audio`).
