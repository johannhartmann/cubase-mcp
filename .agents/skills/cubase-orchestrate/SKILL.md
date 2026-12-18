---
name: cubase-orchestrate
description: Turn a piano or keyboard sketch into idiomatic, playable parts for strings, woodwinds and brass in Cubase, keeping protected melody and bass. Use when the musician wants a sketch orchestrated or arranged for an ensemble.
compatibility: Needs a running Cubase with the cubase-mcp server connected to the agent as an MCP server, and the cubase-listening skill.
---

# Orchestrate a sketch

**Trigger example:** "Turn this piano sketch into strings, woodwinds and brass. Keep the tune and bass, and save the
full ensemble for the last phrase."

Follow `cubase-listening` for the listening checks.

## 1. Read the source

- Read the sketch's notes (`get_notes`), the chord track (`get_chords_and_keys`) and the harmony
  (`analyze_harmony`).
- Mark the protected notes: the melody, the bass, and any rhythm the musician fixed.
- Identify what the sketch implies, by listening and by the MIDI:
  - inner voices;
  - fills;
  - sustained tones;
  - rests.
- Where the harmony admits several readings, **state your assumption**.

## 2. Plan by phrase

- Choose from the instruments that are available (`list_presets`, `list_plugins`).
- Respect for each instrument:
  - its **sounding range**;
  - transposition;
  - breath points for winds and brass;
  - divisi for strings;
  - articulation limits.
- Plan entrances, doublings, dynamics and register **phrase by phrase**. Save the full ensemble for where the
  musician wants it.
- Never copy the whole keyboard voicing onto every track.

## 3. Write the parts

- Write one editable track per instrument within scope: `add_track`, `write_notes` with explicit MIDI numbers
  (60 = C3 in Cubase).
- Articulations and controllers:
  - Use the expression maps and articulations that exist (`get_expression_maps`, `get_articulations`,
    `set_articulations`) and controllers (`write_controllers`).
  - If an articulation or instrument is missing, use a stated fallback, for example "staccato written as short
    notes, no map".
- Keep the source track untouched.
- Check the melody and bass against their locks: same pitches, same times.

## 4. Listen

1. Render a short passage of each section of the ensemble, then the whole ensemble in context.
2. Is the lead distinct? Is the harmony complete? Is the climax kept for the end?
3. If the texture masks the tune, offer a sparser revision.
4. If a trial is interrupted, recover with `revert_changes` and check with `project_overview`.

## Evaluation (issue #80)

Use an eight-bar sketch with:

- held inner voices;
- one impossible range, which must be moved or reported;
- an unavailable expression map, which needs a fallback;
- a final tutti.

Check that the ranges are playable, the protected pitches are unchanged and the parts are editable.
