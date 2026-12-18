---
name: cubase-take-coach
description: After a recorded take, listen to the confirmed passage in context and give one concrete performance note (or none for a clean take). Use when the musician records and wants feedback per take. Observational only.
compatibility: Needs a running Cubase with the cubase-mcp server connected to the agent as an MCP server, and the cubase-listening skill.
---

# One note per take

**Trigger example:** "After each take, tell me whether the last line lands with the backing and what to try on the
next pass."

Follow `cubase-listening`. This skill **only observes**. Recording controls, take selection, timing, comping and
edits stay with the musician unless they ask separately.

## 1. What to watch

- Resolve the project, the track and the phrase, for example the last line, bars 21 to 24.
- Start watching with `review_passage`, which is opt-in.
- Stop watching when any of these happens:
  - the musician disarms the track;
  - the watch times out;
  - the project changes.
- Report once per **new take**. Playback, automation passes and your own renders are not takes. A stop after
  playback only gives no report.

## 2. Listen

- Hear the take **in context**: a short lead-in, the phrase and the release.
- If a consonant, breath or note ending is unclear, hear the **isolated track**: `export_mix` with `tracks`.
- Check timing against the measurements (`analyze_timing`) and against what you hear:
  - **consistently late** may be intentional laid-back phrasing;
  - **drifting** or **rushing** is not.
- Say when unreliable attacks (noise, breaths) make timing uncertain.

## 3. The note

- Give **one** instruction, tied to a word, beat or note. Add a short passage to loop, for example: "Land 'home' on
  beat 1 of bar 23, not before. Loop bars 22 to 23."
- Keep the musician's stated preference apart from your evaluation.
- A clean take gets **no corrective advice**. Say that it lands, and why.
- Don't suggest that MIDI take combination comps audio lanes. Cubase's audio comping is the musician's tool.

## Evaluation (issue #80)

Check that the skill makes **exactly one report per eligible take**, and **no project edits** (`list_changes`
unchanged), in these cases:

- a stop after playback only;
- repeated recording;
- a deliberately late but consistent phrase;
- a genuine rush;
- a noisy take.
