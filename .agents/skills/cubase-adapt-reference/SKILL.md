---
name: cubase-adapt-reference
description: Find the production decision that makes a reference section work (a delayed bass entry, a subdivision change, an added octave, a pre-chorus gap) and realize it with the target song's own material. Use when the musician wants their song to do what a reference does, not to copy its parts (that is cubase-rebuild-reference).
compatibility: Needs a running Cubase with the cubase-mcp server connected to the agent as an MCP server, and the cubase-listening skill.
---

# Adapt a technique from a reference

**Trigger example:** "Make my chorus open up like the reference while keeping my tune, lyrics, tempo and chord
progression."

Follow `cubase-listening`.

## 1. Match the sections

- Find the equivalent sections and their lead-ins in both songs. They may differ in tempo, key and phrase length.
  `compare_structure` gives form and boundaries, and `compare_reference` gives the tonal balance.
- Check every inferred boundary by **listening**.
- Show any ambiguous pickup or section label to the musician before planning edits.

## 2. Explain the effect

- Describe the perceived effect, for example "the chorus feels wider and the downbeat hits harder".
- Give at least one **testable** explanation:
  - a delayed bass entry;
  - a change of subdivision;
  - an added upper octave;
  - reduced accompaniment before the downbeat;
  - a widening return.
- Check measurable claims locally: `listen.py notes` for onsets, `analyze_audio` for width and bands.

## 3. Translate it

- Express the effect in the **target's** timing and with its existing parts, for example "the bass enters half a
  bar later, at 17.3.1.0".
- Protect explicitly what the musician named: melody, harmony, rhythm and tempo. Never replace the target's
  notes with the reference melody.
- Offer distinct options with a clear scope of change, for example:
  - orchestration: an added octave doubling;
  - send automation: a widening return (`automation_gesture`, with a dry run first).

## 4. Compare

- Render the original and the candidates at comparable loudness.
- Listen to the **surrounding phrase**, not only the focal downbeat.
- Report:
  - which effect transferred;
  - any trade-off;
  - what cannot be inferred from a finished reference, for example its mix bus processing.

## Evaluation (issue #80)

- Use two fixtures in different keys and tempos. The target's notes stay its own.
- A gain-only reference must lead to **no** fictitious arrangement change (fixture `gain_only`).
