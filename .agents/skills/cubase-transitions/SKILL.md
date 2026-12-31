---
name: cubase-transitions
description: Design and audition ways into a section (drum fills, breaks, rests, delay or reverb throws) and check the landing by ear in Cubase. Use when the musician wants alternative transitions into a chorus, drop or ending. Not for making the section itself land harder (use cubase-arrange-by-ear) or hits at picture cue times (use cubase-score-to-picture).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills.
---

# Fills, breaks and throws across a boundary

**Trigger example:** "Create two ways into the final chorus, one with a drum pickup and one with a delay throw. Keep
the first lyric clear."

Follow `cubase-listening`. If no audio block reached you, say so, work from measurements and name what remains
unheard (for example "the echo's colour against the first syllable was not heard, only its level").

## 1. Resolve the boundary

- Run `find_events` across both sides of the downbeat on the outgoing and incoming tracks. Check
  overlapping audio tails separately from MIDI attacks. To show the boundary on request, select
  the verified part IDs with `set_selection` and check `project_view` for selection zoom.

- Find the sections and the target downbeat: `project_summary` (sections, locators), `get_markers`.
- Find the outgoing phrase, the pickup and the first new line in the notes: `get_notes` of the lead (or vocal)
  over the bar before and after the downbeat. Write them down as positions, for example "phrase ends 16.2.3.0,
  pickup 16.4.1.0 to 17.1.1.0, first syllable 17.1.1.0". The gap between them is where a fill or throw can go.
- Check:
  - tempo and meter changes near the boundary: the `tempo` and `time_signature` lists of `project_summary` (a
    `ramp: true` entry is an accelerando or ritardando into that point). Positions in bars follow the tempo map,
    so a gesture over bars stays on the beat; seconds do not;
  - what the musician said to keep (the lead, the lyric, a part). There is no "protected" flag in Cubase: keep the
    list yourself and do not edit those tracks;
  - existing automation on the tracks and sends you would touch: `list_automation_targets` names the send and its
    lane, `get_automation` with that `target` reads its points. Save them: step 4 compares against them.
- Take the "before" state now: `get_notes` of every track you might edit, the automation above, and one render
  from at least one bar before to two bars after the downbeat (`export_mix`, keep `file` and `revision`).
- Listen to that render to establish the pulse: at least one bar on each side of the downbeat.
- Before judging any render, check it is not silent (`analyze_audio` or `preview_audio` say `silent`). An
  instrument that was just loaded, or one with no sound loaded, renders silence.

## 2. Contrasting options

Make options that differ in kind, using existing tracks:

- **Rhythmic:** a drum fill, or a rest (the drums or bass stop before the downbeat).
  - `create_variations` works on a whole MIDI part: `from` / `to` only pick the part, not a window inside it.
    For a fill in one bar, send a `kind: "notes"` candidate that is the part's notes with only that bar changed
    (or `kind: "combine"` with `ranges` limited to the bar). The `diff` shows how many notes changed.
  - `preview` with the same `variations` and the `revision` renders each candidate and undoes it (nothing is
    kept). `apply` keeps one in one undo step.
  - Plain `write_notes` / `edit_notes` with `mode: "replace"` over the window also works.
- **Effect:** a delay or reverb throw or swell: `automation_gesture` on the send.
  - Without `apply` it is the dry run: check the points, the `target` it chose and `chosen_because`, and the
    value after the end. The existing curve outside the window is kept (guard points).
  - The gesture closes *after* `to` (the release). To keep the first syllable dry, end `to` just before the
    downbeat (for example `16.4.4.90` for a downbeat at `17.1.1.0`), so the send is closed when the line starts.
  - A long feedback delay keeps repeating for many bars. Say how long the tail is and what it will sit under.

Name anything that is missing, such as an effect, a send or an automation target. Do not invent it: adding an
effect or a send is a change the musician has to agree to.

Put each option in its own change set (`begin_changes` with the option's name, `end_changes` after it), so each
can be taken back alone.

## 3. Audition each one

- Hear one alternative at a time, with the same lead-in, the same landing and enough release. Apply it, render,
  take it back, then the next one.
- For a tail that matters, use a **linear render** (`export_mix` over the boundary) or real playback.
  - Render far enough after the downbeat for the tail to decay, past the project end if needed: a range that ends
    early cuts the tail as well.
  - An arranger chain render (`export_mix` with `arranger_chain`) plays each section from its own start: at a jump
    the tail stops dead. It also stops at the end of the last section. It **cannot** validate a reverb or delay
    across a jump.
  - A transition *across a jump* with a tail cannot be rendered faithfully by either: the linear render has no
    jump, the chain render cuts it. Say so. Only real playback in arranger mode (by the musician) shows it.
- Small differences between renders can be normal render variation (instruments with random modulation). Before
  you call a difference of a few tenths of a LU an effect of the edit, take a `measure_render_variation` baseline
  of the same range.
- A send's tail is easiest to judge where the source is quiet: the gap before the downbeat, or after the end.

## 4. Compare and keep

- Compare:
  - the landing;
  - whether the first syllable is clear (no echo or fill on top of its attack);
  - the groove;
  - what remains of the effect tail, and for how long.
- Report a likely conflict with the next phrase, for example echoes of the pickup under the first line.
- Check that nothing changed outside the passage: `list_changes` (only the option's changes), `get_notes` and
  `get_automation` compared with the "before" state of step 1.
- The selected notes and automation stay editable: they are ordinary notes and automation points.
- Rejected alternatives are recovered with `revert_changes`: first without `confirm` to see the plan and its
  conflicts, then `confirm: true` with that `plan_id`. Read the notes and automation back afterwards.
- If a transition cannot be rendered faithfully, say so, and say what was measured instead.
