---
name: cubase-preset-by-role
description: Choose an instrument preset by how it plays in the song (attack, decay, register, room for the vocal), auditioned in Cubase. Use when the musician wants a sound that does a job in the arrangement, optionally like a reference sound. Not for fine-tuning one synth's parameters toward a sound (use cubase-synth-match).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# A preset by its role

**Trigger example:** "Find an electric piano with the attack of this reference that leaves the next vocal line
clear."

Follow `cubase-listening`. Respect the musician's edit scope: this skill changes only the tracks it creates, unless
the musician asks for more.

## 1. What matters

- **The reference.** If there is one, use a short, exposed note: an approved `reference` excerpt or a render of a
  single note (`export_mix` with `from`/`to` and `tracks`). A chord or a busy passage gives poor attack and decay
  numbers.
- **The target passage.** Choose a representative phrase of the target, for example the bars under the next
  lyric (`project_summary`, `get_markers`). A cycle marker over it lets later calls use `section`.
- **The aspects that matter.** Name them before listening, for example onset, decay length, register and
  interference with the vocal (how much the sound puts into the bands the vocal lives in).
- **No reference?** Use the requested role and the original sound as the yardstick.
- **Baseline.** Render the vocal (or its stand-in) and the source instrument alone over the passage, and keep both
  files and revisions. Every candidate is compared with them.

## 2. Candidates

- **Installed only.** `list_presets` lists the whole library, including presets of plug-ins that are not
  installed. Check each candidate's `plugin` against `list_plugins` with `kind: "instrument"` (it needs an
  instrument track to answer). A preset listed as "HALion Sonic SE" loads into HALion Sonic. A preset of a missing
  plug-in is **unavailable**: say so and drop it; never stand in a different sound under its name.
- **By sound.** `find_similar_sounds` with the reference file (`reference_from`/`reference_to` around the note)
  ranks presets by measured attack, decay, brightness and low end. Its candidates come from the text and category
  filters you give it, at most `limit`, so a narrow filter can miss the best sound. Presets it could not measure
  come back as `metadata_only`.
- **Names and tags mislead.** A preset named or tagged "Bright" or "Percussive" may measure dark, slow or sustained.
  Rank by the measured values, and quote the measurement when you reject a promising name.
- Choose up to **four genuinely different** candidates (different attack, decay or brightness), not four variants of
  one patch.

## 3. Audition

Locate an exposed note with `find_events` on the source track. Check `trace_signal` if the preview
and original seem to have different space or gain. On project channels with comparable insert slots,
use `manage_inserts` in compare mode to identify processing bias. Leave the source chain intact.

Run `audition_sounds` with the source `track`, the phrase (`section` or `from`/`to`) and the presets. Before
comparing, sort the results and say why each one is set aside:

- `unavailable`: the plug-in is missing.
- `loading`: nothing sounds yet. It can also mean the instrument never loaded, for example a plug-in that is not
  installed; if the preview track shows no instrument (`get_inserts`), treat it as unavailable. Otherwise retry
  with a longer `wait_s`.
- `silent`: it sounds, but not with these notes (for example out of its range).
- `metadata_only` from `find_similar_sounds`: never measured, so it cannot be ranked by sound.

Read the rest of the result:

- **Levels.** `solo.file` is rendered at the preset's own level; `solo.gain_db` is the fader gain that matches it
  to the source. Level-match before comparing (`listen.py ab`, or apply `gain_db`). The `in_context` renders
  already use the matched fader.
- **What the preview lacks.** `not_reproduced` names the source's inserts and sends that the previews do not have.
  Say so when they shape the sound (chorus, amp, reverb send). Expression controls the phrase does not contain are
  not copied either.

## 4. Listen

1. **Solo:** attack and articulation against the reference note. Use the solo files, level-matched.
2. **Under the next lyric:** does the vocal stay clear? Use the `in_context` files. Compare each candidate's band
   levels (`analyze_audio`) with the vocal's: a candidate that fills the vocal's upper mid and presence bands
   competes with the words even when its attack matches.
3. **The original sound** stays in the comparison, and may win. Say so plainly when it does.
4. **Gain-only differences.** If a candidate differs from the original only in level (`analyze_audio` with
   `compare_to`: loudness and bands near 0 after matching), it is no alternative: report no preference.

Also consider the alternatives to a new sound, inside a named change set (`begin_changes` ... `end_changes`) so
that they can be taken back with `revert_changes`:

- shorter notes (`edit_notes` with `length`);
- another register (`edit_notes` with `transpose`).

Render these with `tracks` limited to the source and the vocal, so preview tracks do not leak into the comparison.

If no audio block reached you, say that the choice rests on measurements only and name what remains unheard (for
example the character of the attack, or a chorus that a preview lacks).

## 5. Keep the choice

- **Keep on a separate track** when the musician asks: finish with `audition_sounds` `audition: <id>`,
  `keep: <track id>`. The kept preview is its own instrument track with the preset and the matched fader, but it
  holds only the auditioned phrase. If the whole part is wanted, copy the other notes with `get_notes` and
  `write_notes`. The source still plays: mute one of the two (`set_mixer`) only if the musician agrees, and say
  which.
- **The source instrument** is never touched by an audition. Confirm with the result's `source` field.
- **Previews the musician changed.** Only note changes on a preview protect it from removal
  (`kept_because_edited`). A preview that was only renamed or had its fader moved is removed like the others. Ask
  before finishing an audition whose previews the musician may have worked on, and keep the one they want with
  `keep`.
- **Cancel.** Finishing an audition without `keep` removes every unedited preview; cancelling a running audition
  removes the previews made so far. An audition id works once. Revert trial change sets with `revert_changes`
  (preview, then `confirm: true` with its `plan_id`).
- **Check** with `project_overview` that only the expected tracks remain, and with `list_changes` that nothing
  else changed. Report what was kept, removed and reverted, and how to undo it.
