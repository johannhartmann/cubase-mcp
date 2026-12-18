---
name: cubase-hook-clarity
description: Find out whether a weak hook is caused by the tune or by the accompaniment, by comparing its repetitions and auditioning tightly scoped variations. Use when a hook gets lost somewhere in the song.
compatibility: Needs a running Cubase with the cubase-mcp server connected to the agent as an MCP server, and the cubase-listening skill.
---

# Is it the tune or the accompaniment?

**Trigger example:** "The hook is catchy in isolation but gets lost in the second chorus. Is the tune or the
accompaniment responsible?"

Follow `cubase-listening`. Memorability is a musical judgment. Describe what a listener can compare, never a
"catchiness score".

## 1. Find the motif

- Find in the MIDI (`get_notes`, `analyze_harmony`) and by ear:
  - the recurring motif;
  - its phrase boundaries;
  - its rhythmic signature;
  - its stressed notes;
  - its meaningful variations.
- Compare the **same motif across repetitions**:
  1. in the mix, for example chorus 1 against chorus 2;
  2. in isolation (`export_mix` with `tracks`).
- Keep the recurring idea apart from similar background figures.

## 2. Change the accompaniment first

- Protect what the musician fixed: lyrics, pitches, rhythm.
- Test an **accompaniment-only** change first. Examples:
  - thin a competing line;
  - move an answer;
  - leave space before a stressed note.
- Offer a melody or rhythm alternative only if the request allows it.

## 3. Candidates

- Every candidate is tightly scoped and revision-bound (`create_variations` with `preview`), and the original is
  one of them.
- Compare at a matched level. With issue #76, use a blind, anonymous audition: `audition_takes` with
  `anonymous: true`, heard with `preview_audio(audition, take)`.
- Describe the differences with timestamps, for example "in bar 33 the guitar attack lands with the hook's
  stressed note":
  - singability;
  - contour;
  - contrast;
  - competing attacks;
  - repetition.

## 4. Decide

- Record the musician's preference **separately** from your own assessment.
- A tie is allowed.
- Never claim a benefit you did not hear.
- Keep only the chosen edit, and only when that is authorized.

## Evaluation (issue #80)

Test these cases:
- the same motif with sparse and with crowded backing;
- a deliberate variation in the final phrase;
- a duplicated A/A pair: no preference (case `listen-aa`).

In accompaniment-only trials, check that the melody is intact.
