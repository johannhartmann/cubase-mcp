---
name: cubase-mix-by-ear
description: Diagnose a mix problem (a masked word, a lost entrance, a muddy passage) by listening to controlled alternatives in Cubase, then try the smallest useful change. Use when the musician describes something they hear in the mix and wants the cause found and a fix auditioned. Not for an entrance that needs a change of arrangement rather than level (use cubase-arrange-by-ear), the character of one sound (use cubase-synth-match) or loudness and delivery files (use cubase-delivery).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# Mix problems by ear

**Trigger example:** "The singer's last syllable disappears even though the vocal is loud. Find the cause and let me
hear the smallest useful change."

Follow `cubase-listening`. If no audio block reached you, say so, work from measurements and name what remains
unheard. "No intervention is justified" is a valid result.

## 1. Locate the moment

- Resolve the sources with `find_tracks` and `find_events` around the word or hit. For a missing layer,
  follow `trace_signal` from the channel through its groups. Inspect sends separately and check volume
  automation at the problem bar before treating the issue as masking.

- Find the word, and the entrance that follows it, in the full mix. Use `project_summary` (sections, locators) and
  `get_markers`; ask the musician when the passage is not clear.
- Keep the passage short (one or two bars around the word). Note the project position and, for each render, the time
  in the clip (`clip.passage_at_s`, the bar lines from `preview_audio`).
- Read the edit scope: which tracks may change, and whether a whole-track change (EQ) is allowed.

## 2. Compare views

Render the views in one call to `render_contexts` (same range, pre-roll and tail for every view, sample-aligned).

| View | `views[]` entry |
| --- | --- |
| The full mix | `{"name": "Full mix"}` |
| The vocal alone | `{"name": "Vocal alone", "tracks": ["Vocal"]}` |
| The vocal with each suspected competitor | `{"name": "Vocal + Guitar", "tracks": ["Vocal", "Guitar"]}` |
| Mix minus the competitor | `{"name": "Mix minus Guitar", "without": ["Guitar"]}` |

- Solo views keep the FX channels and groups the soloed tracks feed, so "Vocal alone" is the **wet** vocal.
- `without` takes only audio and instrument tracks. An FX channel (a reverb return) cannot be left out this way; to
  hear the vocal dry, see "A long effect tail" below.
- If a view cannot be rendered, label it unavailable; never imitate it by subtracting waveforms.
- Keep the **symptom** (what is heard: "the last syllable is gone") apart from the **suspected cause**.

## 3. Test hypotheses

| Hypothesis | Evidence |
| --- | --- |
| Overlap in band and time | `compare_tracks` and `review_mix` (with `tracks` and `focus`) over the passage. |
| A long effect tail | the vocal alone wet and dry over the same range, with a tail (`tail_s`) |
| A performance issue | the vocal alone: is the syllable sung softly or cut short? |

- **Overlap.** Band overlap is a reason to listen, not proof. Read `overlap_fraction` and `strongest_ranges`:
  - a competitor that starts on the word, with a level in the same band within a few dB, supports masking;
  - a small fraction whose ranges sit only at phrase hand-offs or in release tails means the parts take turns: not
    masking, even when `compare_tracks` lists it as a conflict.
- **Effect tail.** Turn the send off for a trial inside `begin_changes` (`set_send` with `on: false`), render the
  vocal alone again, then `revert_changes` that set and check `get_sends`. Compare the releases
  (`scripts/listen.py notes`) and the loudness over time (`analyze_audio` with `timeline: "even"`): does the tail of
  the earlier notes still sound where the word starts?
- **Performance.** In the vocal-alone view, compare the word's level and length with its neighbours
  (`analyze_audio` timeline, `listen.py notes`). A soft or clipped syllable is fixed in the part, not the mix: say so.
- **Normal variation.** Renders can vary between passes (instruments with random modulation). Call
  `measure_render_variation` over the same range and tracks (3 renders or more), then judge each later render with
  `analyze_audio` and `baseline`. Use a fresh render, not one of the baseline passes. `difference_db` and a failing
  null test between unchanged renders are normal for such sounds.
- **A/A check.** If two unchanged renders, or a change and the baseline, differ only within the spread, there is no
  measurable difference: do not recommend a change on that evidence.

## 4. Try a localized change (within the authorized scope)

For a **whole-track** request, first isolate the cause on one channel. If several backing parts need
the same dB offset, pass their IDs to `adjust_levels`. Keep their bus out of the list. Use `set_mixer`
with `tracks` only for a shared absolute value. Check the mix outside the target passage as well.

For a common processing fault, compare slots with `manage_inserts` before changing anything.
On a matched set, use `tracks` with `set_send` on the same return, `set_insert` for the same bypass test
or `set_channel_eq` for the same band correction. Change one variable per trial. Read back each channel,
render the result, then restore and verify each original setting before testing the next hypothesis.
For a single phrase use the local options below.

- Use `try_mix_experiment` for one change. Take the `experiment` from a `review_mix` finding or pass `from` / `to`;
  do not pass `section` together with `from` / `to` (the section's range is used).
- `kind: "dip"` writes volume automation on the passage only and switches the track's automation read on.
  `kind: "eq_cut"` changes a channel EQ band for the **whole track**: call it without `confirm_whole_track` first,
  show the preview, and confirm only if whole-track changes are in scope.
- Say plainly that the experiment **leaves the change live** in the project until it is reverted; keeping it means
  doing nothing.
- Its before/after numbers cover only `[from, to)`, without pre-roll, and ignore the variation baseline. Before
  deciding:
  - render the loop with context (`render_contexts` with `pre_roll_s` / `tail_s`, or `export_mix`) and compare it
    with the unchanged render at a matched level (`scripts/listen.py ab`);
  - judge the change with `analyze_audio` and the baseline over the same range.
- For whole-track EQ, check a passage **outside** the problem range where that track plays: render the track alone
  and the mix there, before and after (or against a baseline of that passage). A cut can show on the track alone
  while the mix numbers hide it.
- `review_mix` and `try_mix_experiment` offer a `listen.call` that moves the locators. Tell the musician before you
  run it.

## 5. Decide

- The baseline can win. If nothing helps clearly, or the difference is within the render variation, recommend no
  change.
- Present:
  - a short loop of the passage (project positions);
  - the audible benefit, or that none was heard or measured;
  - any trade-off (the competitor is quieter everywhere in the passage; the EQ changes other bars).
- To take back a rejected experiment, call `revert_changes` without `confirm` and show the plan.
  - "will do" items: confirm with the plan's `plan_id`, then read back (`get_automation`, `get_channel_strip`).
  - A conflict (the musician or another call changed the same lane, band or project since) is left as it is, and so
    is the experiment's change. Tell the musician. Never run a change's `selective` recovery to force it: it
    rewrites the whole lane and erases their edits. If they agree, remove only the experiment's points with
    `write_automation` (`mode: "replace"`, the experiment's `from` / `to`, no points; `dry_run` first).
- Keep the recovery information (change set ids, restore calls) in your answer.
