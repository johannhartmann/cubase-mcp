---
name: cubase-vocal-arrangement
description: Plan doubles, backing harmonies and vocal answers around an existing lead, with recording cues and editable guide MIDI. Use when the musician wants backing vocal parts arranged; sung audio still needs a real recording.
compatibility: Needs a running Cubase with the cubase-mcp server connected to the agent as an MCP server, and the cubase-listening skill.
---

# Backing vocals around a lead

**Trigger example:** "Leave my lead take alone. Give me singable backing parts that emphasize the hook and get out of
the way in the verse."

Follow `cubase-listening`. The deliverable is a **vocal arrangement**: a plan with recording cues, plus guide MIDI
when the musician asks for it. Sung audio needs an actual recording, or a synthesis instrument that is available.
Never pretend the guide is the vocal.

## 1. Listen to the lead

- Hear the lead alone and in the full mix.
- Anchor these to project time:
  - stressed syllables;
  - held vowels;
  - breaths;
  - gaps.
- Mark uncertain words and pitches.
- Reconcile pitch candidates (`listen.py notes`) with:
  - the lead MIDI, if there is any;
  - the chord events (`get_chords_and_keys`);
  - the vocal ranges the musician gave.

## 2. Plan the voices

- Use three types, and keep them apart:
  - **unison doubles**;
  - **independent harmonies**;
  - **call and response**.
- For each voice, give:
  - its purpose;
  - entry and release (as positions);
  - its interval to the lead;
  - its register.
- Check:
  - breath lengths;
  - voice crossing;
  - clashes with the lead (a harmony a second away on a held vowel).

## 3. Deliver

- A compact **overdub plan**: voice, words, from/to, notes, and what to sing.
- When asked, **guide tracks**:
  - one per voice (`add_track`, `write_notes`);
  - labelled as instrumental guides.
- The lead's events, pitch and timing stay untouched.
- Say which human takes remain to be recorded.

## 4. Compare

- Compare a sparse and a fuller treatment, in context, with the guides.
- Do the words, the groove and the next phrase stay clear?
- Once real harmonies are recorded, audition those instead.

## Evaluation (issue #80)

Test these cases:
- a pickup;
- a sustained syllable over a chord change;
- a syncopated response;
- a singer with a restricted range.

Check that:
- the lead is unchanged;
- the guide notes are within range;
- every instruction names an exact entry point.
