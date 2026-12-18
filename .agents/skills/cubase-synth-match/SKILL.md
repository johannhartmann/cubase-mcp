---
name: cubase-synth-match
description: Move a synth sound toward a reference (attack, filter, decay, space) through short, reversible, level-matched listening trials on the plug-in's real parameters. Use when the musician wants a sound tweaked to match or to change a quality.
compatibility: Needs a running Cubase with the cubase-mcp server connected to the agent as an MCP server, and the cubase-listening skill.
---

# Match a synth timbre by trial

**Trigger example:** "Get closer to this pluck on my synth. Keep its bite, shorten the tail and make the filter less
sharp."

Follow `cubase-listening`. A preset search (`cubase-preset-by-role`) may come first, to find a starting point.

## 1. Reference and probe

- **Reference.** Pick a representative note, from an approved `reference` or a render.
- **Probe.** Make a repeatable MIDI probe with fixed pitch, duration and velocity, on its own short part.
- **Four qualities, judged separately:**
  - attack;
  - harmonic motion (filter);
  - release;
  - space.
- If the reference is too layered to match reliably, say so.

## 2. Real controls only

- Read the plug-in's parameters with `get_plugin_params`: their names, units and ranges.
- Only use parameters that are reported.
  - Never invent a parameter ID.
  - Never replace the plug-in's whole state.
  - Never overwrite the musician's preset.
- When the sound should stay as it is, work on a **separate working sound**: a copied track, or a preset loaded
  on a new track.

## 3. Trials

1. Set a render budget, for example 12 renders, and stop when it is spent.
2. Change **one parameter family at a time** with `set_plugin_params`.
3. Replay the identical probe.
4. Compare level-matched audio (`listen.py ab`), and check the qualities you are matching with
   `analyze_audio` / `watch_sound`.
5. If the synth has random modulation, render a repeated baseline (`measure_render_variation`). A change smaller
   than the normal variation is no change.

## 4. Keep or restore

- Keep the **best candidate and its parameter diff**.
- Stop when the improvement becomes negligible, or when a control is not supported.
- Rejected trials are restored from the recovery data (`revert_changes`). Values the musician changed by hand
  are kept.
- Recheck the chosen sound at another pitch, and in the arrangement.
- Report what still sounds different.

## Evaluation (issue #80)

Test these cases:
- a fixture with a known decay change and a known filter change;
- a gain-only difference, where no parameter should change;
- a randomized oscillator;
- a missing parameter.

Restoration must work after cancellation.
