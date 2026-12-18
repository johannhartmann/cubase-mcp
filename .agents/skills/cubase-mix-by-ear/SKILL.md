---
name: cubase-mix-by-ear
description: Diagnose a mix problem (a masked word, a lost entrance, a muddy passage) by listening to controlled alternatives in Cubase, then try the smallest useful change. Use when the musician describes something they hear in the mix and wants the cause found and a fix auditioned.
compatibility: Needs a running Cubase with the cubase-mcp server connected to the agent as an MCP server, and the cubase-listening skill.
---

# Mix problems by ear

**Trigger example:** "The singer's last syllable disappears even though the vocal is loud. Find the cause and let me
hear the smallest useful change."

Follow `cubase-listening`. If only measurements are available, say what remains unheard.

## 1. Locate the moment

- Find the word, and the entrance that follows it, in the full mix. Use `project_summary` and `get_markers`, then
  render the phrase and hear it.
- Note the time in the clip and the project position.

## 2. Compare views

| View | How | If it is not available |
| --- | --- | --- |
| The full mix | `export_mix` over the phrase | — |
| The vocal alone | `export_mix` with `tracks: ["Vocal"]` | — |
| The vocal with each suspected competitor | `export_mix` with `tracks: ["Vocal", "Guitar"]` | — |
| Mix minus the competitor | `export_mix` with `without`, once issue #75 is available | Label the view unavailable; do not imitate it by subtracting waveforms |

Keep the **symptom** (what is heard) apart from the **suspected cause**.

## 3. Test hypotheses

| Hypothesis | Evidence |
| --- | --- |
| Overlap in band and time | `review_mix`, `compare_tracks` over the phrase. Band overlap is a reason to listen, not proof. |
| A long effect tail | the vocal alone, dry and wet, if the send can be muted in a trial |
| A performance issue | the vocal alone: is the syllable sung softly or cut short? |

- Renders can vary between passes (instruments with randomness). Measure the normal variation with
  `measure_render_variation` before you trust a small difference.

## 4. Try a localized change (within the authorized scope)

- Use `try_mix_experiment` for one change on a short range. Explain that it **leaves the change live** until it
  is kept or reverted.
- Compare the changed and the unchanged passage at a matched level, over the same range.
- If the change is whole-track EQ, check a passage **outside** the problem range for side effects.

## 5. Decide

- The baseline can win. If nothing helps clearly, recommend no change.
- Present:
  - a short loop of the passage;
  - the audible benefit;
  - any trade-off.
- To restore a rejected experiment, use `revert_changes`. Review its conflicts first: values changed by hand in
  between stay as they are, and you do not undo the musician's own edits.

## Evaluation (issue #80)

Case `mix-aa`, fixture `aa_copy`:
- There is no preference between identical versions.
- "No intervention is justified" is an accepted outcome.
