---
name: cubase-preset-by-role
description: Choose an instrument preset by how it plays in the song (attack, decay, register, room for the vocal), auditioned in Cubase. Use when the musician wants a sound that does a job in the arrangement, optionally like a reference sound.
compatibility: Needs a running Cubase with the cubase-mcp server connected to the agent as an MCP server, and the cubase-listening skill.
---

# A preset by its role

**Trigger example:** "Find an electric piano with the attack of this reference that leaves the next vocal line
clear."

Follow `cubase-listening`.

## 1. What matters

- **The reference.** If there is one, use a short, exposed note: an approved `reference` excerpt or a render.
- **The target passage.** Choose a representative phrase of the target, for example the bars under the next
  lyric.
- **The aspects that matter.** Name them, for example onset, decay length, register and interference with the
  vocal.
- **No reference?** Use the requested role and the original sound as the yardstick.

## 2. Candidates

- Find installed candidates with `list_presets` (by name or category) and `find_similar_sounds` (by measured sound).
  Preset names can mislead: a "Bright EP" may be dark.
- Choose up to **four genuinely different** candidates, not four variants of one patch.
- Run `audition_sounds` on the phrase. Before comparing, find and set aside these results, and say why:
  - silent;
  - still loading;
  - metadata only.

## 3. Listen

1. **Solo:** attack and articulation, against the reference note.
2. **Under the next lyric:** does the vocal stay clear?
3. **The original sound** stays in the comparison, and may win.

Also consider the alternatives to a new sound:

- shorter notes (`edit_notes`);
- another register (transpose the part).

A preview may lack the track's inserts, sends or expression controls. Say so when it matters.

## 4. Keep the choice

- When the musician asks, load the chosen sound on a **separate track** (`add_track` + `load_preset`).
- The source instrument and any preview tracks the musician changed by hand are kept.
- If you cancel, clean up the preview tracks you made, and check with `project_overview`.

## Evaluation (issue #80)

- A bright short sound against a dark sustained one with misleading names.
- A gain-only alternative: no preference.
- An unavailable instrument: said, not faked.
- A phrase where the original works best.
