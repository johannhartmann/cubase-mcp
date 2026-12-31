---
name: cubase-take-coach
description: After a recorded take, listen to the confirmed passage in context and give one concrete performance note (or none for a clean take). Use when the musician records and wants feedback per take. Observational only. Not for preparing the recording or editing the take (use cubase-tool-guide for a single edit and cubase-comping to assemble audio takes).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# One note per take

**Trigger example:** "After each take, tell me whether the last line lands with the backing and what to try on the
next pass."

Follow `cubase-listening`. This skill **only observes**. Recording controls, take selection, timing, comping and
edits stay with the musician unless they ask separately.

## 1. What to watch

For a named take, use `find_tracks` to separate the recording track from its doubles. Limit `find_events`
to its ID and recording window. Keep overlapping takes distinct. If a phrase seems missing, check
`trace_signal` and the isolated render before commenting on performance. Preserve selection and monitoring.

- Resolve the project, the track and the phrase, for example the last line, bars 21 to 24 (`project_summary`,
  `get_markers`; for "this take", `get_selection`).
- **One take the musician points at:** skip the watch and go to step 2 with that track and range.
- **A session of takes:** opt in with `review_passage` `action: "arm"` (`track`, `from`/`to` or `section`;
  `analyses` such as `["timing", "levels"]`). Then call `action: "check"` with `wait_s` (up to 600) after each pass.
- Report only when `check` returns `state: "ready"` with `fresh_parts` or `changed_parts`. These states get **no
  report**:
  - `idle`: nothing changed, or playback only stopped (`playback_only_stops`);
  - `recording` or `settling`: the transport still runs or edits are settling; check again;
  - `nothing_confirmed`: the change was elsewhere, or undone;
  - `already_reviewed`: a repeated notification of a take you already reported on.
- A `check` whose `wait_s` runs out returns `idle`. The watch stays armed: check again, or ask if the musician is
  done.
- The watch ends (`state: "stopped"`, with `why`) when another project opens, the track is deleted or the musician
  pauses MCP for Cubase. Say so and do not re-arm on your own. When the musician says stop, call `action: "disarm"`.
- Edits by any MCP client, yours included, and your renders are not takes: the review takes them as the new
  starting state. You cannot make a take yourself.
- Look at `provenance`. Coach a `recording`. For an `edit` or `uncertain` one, ask whether it is a take first.

## 2. Listen

- Hear the take **in context**. Render with `export_mix` from about half a bar before the phrase to half a bar
  after it, so the lead-in and the release are included. Use the whole mix, or `tracks` with the take and its
  backing. Then call `preview_audio` with `kind: "audio"` and `media: true`.
- If a consonant, breath or note ending is unclear, hear the **isolated track**: `export_mix` with only that track
  in `tracks`, then `scripts/listen.py notes` on the file.
- **Timing.** Read the review's `analyses.timing` (`mean_offset_ms`, `spread_ms`, `outliers`, `worst_bar`), or
  call `analyze_timing` on the passage. Then judge it:
  - **Consistently late, small spread:** this may be intentional laid-back phrasing. Ask, don't correct.
  - **Drift or rush:** the offsets **change in one direction** across the phrase. The mean, the spread and the
    groove slots don't show this; `analyze_timing`'s `drift` does (`drifting`, `across_range_ms`). Confirm it by
    reading the onsets in order:
    - MIDI: the note positions from `get_notes`;
    - audio: `listen.py notes` on the isolated render.
  - Hits in `far_from_grid` are more than a third of a grid step away and may belong to the neighbouring grid line,
    with the wrong sign: a strong rush can look like one late note there. `drift` follows them across (each hit
    against the grid line that continues the one before); check them against the per-note onsets, or use a coarser
    `grid`.
- **Unreliable attacks.** On audio, `analyze_timing` counts breaths and noise as attacks.
  - Compare its offsets with the pitched onsets of `listen.py notes`. Unpitched `uncertain` events there are
    breaths or noise.
  - If the two disagree, say that the timing is uncertain and why. Then don't base the note on timing.
- If no audio block reached you, say the note comes from measurements only. Name what remains unheard, for example
  diction, tone or how the line sits emotionally.

## 3. The note

- Give **one** instruction, tied to a word, beat or note. Add a short passage to loop, for example: "Land 'home' on
  beat 1 of bar 23, not before. Loop bars 22 to 23." The review's `loop` gives such a range. Offer it, but don't
  call its `locators` call unless the musician asks.
- Keep the musician's stated preference apart from your evaluation.
- A clean take gets **no corrective advice**. Say that it lands, and why.
- One take gets one report. A repeated or unchanged take gets none.

## 4. Stay observational

- Don't start or stop recording, change takes, lanes or locators, quantize or edit. If the musician asks for an
  edit, it is a separate request with its own scope: name the tool and its recovery first.
- `list_changes` must show no new change set from the coaching.
- Don't suggest that MIDI take combination (`create_variations` `combine`) comps audio lanes. It only combines MIDI
  takes. Cubase's audio comping is the musician's tool.
