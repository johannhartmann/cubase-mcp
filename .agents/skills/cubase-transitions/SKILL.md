---
name: cubase-transitions
description: Design and audition ways into a section (drum fills, breaks, rests, delay or reverb throws) and check the landing by ear in Cubase. Use when the musician wants alternative transitions into a chorus, drop or ending.
compatibility: Needs a running Cubase with the cubase-mcp server connected to the agent as an MCP server, and the cubase-listening skill.
---

# Fills, breaks and throws across a boundary

**Trigger example:** "Create two ways into the final chorus, one with a drum pickup and one with a delay throw. Keep
the first lyric clear."

Follow `cubase-listening`.

## 1. Resolve the boundary

- Find the outgoing phrase, the pickup, the target downbeat and the first new line: `project_summary`,
  `get_markers`.
- Check:
  - tempo or meter changes (`set_tempo` / `get_markers` readings);
  - protected parts;
  - existing automation on the tracks you would touch (`get_automation`).
- Listen to enough material before and after the boundary to feel the pulse, at least one bar each side.

## 2. Contrasting options

Make options that differ in kind, using existing tracks:

- **Rhythmic:** a drum fill or a rest. Write notes on the drum track, or remove them in the bar before.
- **Effect:** a delay or reverb throw. `automation_gesture` on the send, with a dry run first. Curves outside the
  window are kept.

Name anything that is missing, such as an effect, a send or an automation target. Do not invent it.

## 3. Audition each one

- Hear one alternative at a time, with the same lead-in, the same landing and enough release.
- For a tail that matters, use a **linear render** (`export_mix` over the boundary) or real playback.
  - An arranger chain preview (issue #74) cuts hard at jumps.
  - It **cannot** validate a reverb or delay across a jump.

## 4. Compare and keep

- Compare:
  - the landing;
  - whether the first syllable is clear;
  - the groove;
  - what remains of the effect tail.
- Report a likely conflict with the next phrase.
- The selected notes and automation stay editable.
- Rejected alternatives are recovered with `revert_changes`. Review its conflicts first.
- If a transition cannot be rendered faithfully, say so.

## Evaluation (issue #80)

Test these cases:
- a tempo ramp;
- an existing send curve, which must stay outside the window;
- a vocal pickup;
- a long feedback tail.

Check that there are no edits outside the passage, and that a cancelled trial is restored.
