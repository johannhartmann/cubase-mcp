---
name: cubase-synth-match
description: Move a synth sound toward a reference (attack, filter, decay, space) through short, reversible, level-matched listening trials on the plug-in's real parameters. Use when the musician wants a sound tweaked to match or to change a quality. Not for choosing among presets (use cubase-preset-by-role) or a problem between tracks in the mix (use cubase-mix-by-ear).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# Match a synth timbre by trial

**Trigger example:** "Get closer to this pluck on my synth. Keep its bite, shorten the tail and make the filter less
sharp."

Follow `cubase-listening`. A preset search (`cubase-preset-by-role`) may come first, to find a starting point.
If no audio block reaches you, say so, judge from measurements only, and name what remains unheard.

## 1. Reference and probe

- **Reference.** Pick a representative note, from an approved `reference` or a render (`export_mix` with `tracks`
  for a solo view). Keep its `file` and `revision`: every trial is compared with it.
- **Probe.** Make a repeatable MIDI probe with fixed pitch, duration and velocity (`write_notes`), on its own short
  part, with room for the tail to die out before the next note. Add one note at another pitch for the recheck.
- An instrument's first render after loading can be silent while it loads. Render again before you trust silence.
- **Four qualities, judged separately:**
  - attack: onset of `scripts/listen.py notes`, crest factor;
  - harmonic motion (filter): bands and centroid from `analyze_audio`;
  - release: `release_s` minus `onset_s` from `listen.py notes` (the tail's length);
  - space: stereo width and correlation, the tail after the note-off.
- If the reference is too layered to match reliably (several sources, `listen.py notes` marks it `uncertain`),
  say so.

## 2. Real controls only

If the reference is another project track, use `find_tracks` to identify both channels. Check
`trace_signal` and compare corresponding **effect** slots with `manage_inserts` before attributing a
difference to the oscillator. For a dry test on disposable probes with identical slots, `set_insert`
with `tracks` can bypass the same effect together. Restore each initial state. Never copy an instrument
or assume its samples, modulation and automation are included in an insert transfer.

- Read the plug-in's parameters with `get_plugin_params`: their names, units and ranges. Use `filter`
  ("Filter", "Decay") to find the families.
- Only use parameters that are reported.
  - Never invent a parameter ID. A name that is not reported is refused and nothing changes: say the control is not
    supported and stop that line of trials.
  - Never replace the plug-in's whole state.
  - Never overwrite the musician's preset.
- When the sound should stay as it is, work on a **separate working sound**: a new instrument track with the same
  instrument, its parameters copied by `index` and `normalized` from `get_plugin_params` (host parameters only:
  samples, wavetables and other state are not copied; render both and check they sound the same), or the same
  preset loaded on a new track. There is no tool that duplicates a track.

## 3. Trials

1. Set a render budget, for example 12 renders, and stop when it is spent.
2. If the synth may vary by itself (random modulation, free-running oscillator phase, unison detune), render a
   repeated baseline first (`measure_render_variation`, 3 or more renders). A change smaller than that spread is no
   change, and a failing null test is then no evidence of an edit.
3. Open a change set per trial (`begin_changes` with the trial's name), change **one parameter family** with one
   `set_plugin_params` call, then `end_changes`. One family per call keeps the trial revertible on its own.
4. Replay the identical probe and render it.
5. Compare with the reference:
   - `listen.py ab REF.wav TRIAL.wav` for level-matched listening;
   - `analyze_audio` with `file` = the trial and `compare_to` = the reference for band, loudness and centroid
     differences (not level-matched: read the band differences relative to the loudness difference);
   - `listen.py notes` on both for onset and release;
   - `watch_sound` (pin the working track before the first trial, `capture` after it) shows what the trial changed
     against the starting sound, at matched loudness and against a baseline.
6. **Gain only.** If every band differs by about the same amount as the loudness, the difference is level, not
   timbre: change no synth parameter for it (at most the fader, if the musician asks).

## 4. Keep or restore

- Keep the **best candidate and its parameter diff** (names, old and new values in the plug-in's units).
- Stop when the improvement becomes negligible (within the baseline spread, or smaller than the last step), when
  the budget is spent, or when a control is not supported.
- Restore a rejected or cancelled trial with `revert_changes` on its change set: preview first, then `confirm` with
  the `plan_id`. This works on an open set as well.
- Values the musician changed by hand are kept: such a change shows as `conflict` and stays. A conflict blocks the
  whole `set_plugin_params` call it belongs to, so the other values of that call stay too. Restore those from the
  recorded recovery (`list_changes` with the `change_set`: `recovery_details`) by `index`, leaving out the
  conflicting parameter, and say which value you left as the musician set it.
- Recheck the chosen sound at another pitch, and in the arrangement (`export_mix` of the passage without `tracks`).
- Report the parameter diff, what still sounds or measures different, and what remains unheard.
