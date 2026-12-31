---
name: cubase-adapt-reference
description: Find the production decision that makes a reference section work (a delayed bass entry, a subdivision change, an added octave, a pre-chorus gap, a widening return) and realize it with the target song's own material. Use when the musician wants their song to do what a reference does. Not for copying a reference's parts (use cubase-rebuild-reference) or matching its loudness and tonal balance (compare_reference, see cubase-tool-guide).
compatibility: Requires Cubase running and MCP for Cubase connected to the agent, and the cubase-tool-guide and cubase-listening skills (its scripts/listen.py needs Python 3).
---

# Adapt a technique from a reference

**Trigger example:** "Make my chorus open up like the reference while keeping my tune, lyrics, tempo and chord
progression."

Follow `cubase-listening`. The reference is only read; the target keeps its own notes, form and tempo.

## 0. Scope

- Write down what the musician protects (melody, lyrics, harmony, rhythm, tempo, form) and which tracks and bars
  may change. Read the protected parts before any edit (`get_notes` of the lead and the chord parts,
  `project_overview` for tempo and tracks) to compare them afterwards.
- Read `project_summary`: the target's sections are its cycle markers (or `get_arranger`). If there are none, ask
  the musician where the sections are before adding markers.

## 1. Match the sections

- On the project side, use `find_tracks` to separate the protected parts and `find_events` to locate
  the first entrance and release in the target section. Compare those anchors with the approved reference
  excerpt in its own seconds. Keep the reference out of every project edit.

- Run `compare_structure` with the reference file. Pass `reference_bpm` (and `reference_first_bar` for a pickup
  at the start) when the musician knows them: an inferred tempo can be off by half or double, and then every
  reference bar number is wrong.
- Treat its inferred boundaries, roles and keys as guesses. When the songs differ in phrase length, it can pair
  the wrong sections or report the reference's real section as having "no counterpart"; a role can be wrong
  (a chorus labelled "verse"); a key can be off by a fifth or read as its relative.
- Check every boundary you rely on by **listening** (below). Then run `compare_structure` again with
  `reference_sections` (seconds in the file) set to the boundaries you confirmed, so the transition is compared
  between the right sections.
- Pickups and lead-ins are not detected by `compare_structure`. Find the target's with `get_notes` on the lead
  around the boundary (notes that start in the last beat before the downbeat); in the reference, by ear.
- Show the musician any ambiguous pickup, boundary or section label before planning edits.

**Hearing the reference.** `preview_audio` plays renders of the open project and references the musician
approved in the MCP for Cubase editor (`reference`). For a reference file without that, import it with `import_audio` onto a
new track placed after the song's end, render that track with `export_mix` (`tracks`, a range in seconds) and
preview the render. The bar lines in that preview are the project's, not the reference's: use seconds. Delete the
track (`update_track` `delete: true`) when done.

## 2. Explain the effect

- Describe the perceived effect, for example "the chorus feels wider and the downbeat hits harder".
- Give at least one **testable** explanation, from the `transitions` of `compare_structure` (level, low end,
  top end, attacks, width) and from listening:
  - a delayed bass entry (low band missing on the downbeat, present later);
  - a change of subdivision (more attacks per second);
  - an added upper octave (more top end, same tune);
  - reduced accompaniment before the downbeat (a level dip in the last beats of the lead-in);
  - a widening return (side-to-mid up at the boundary).
- Check measurable claims locally, beat by beat:
  - Cut short windows of the reference (and of renders) with
    `listen.py ab FILE FILE --from S --to S --no-match --out DIR` and measure each window with `analyze_audio`
    `file` (bands, loudness, `side_to_mid_db`). `analyze_audio` measures a whole file: its `from`/`to` only
    choose what to render.
  - `listen.py notes` finds onsets and pitches of isolated notes. On a finished mix most notes come back
    `uncertain`: use it on solo renders of the target, not to transcribe the reference.
- A change in level alone is not an arrangement change. If the boundary shows only a level step (no band,
  attack or width change), say so: the honest options are a level move or no change, not new parts.
- Do not adopt `compare_structure`'s `proposal` (shorten, lengthen, omit, repeat, tempo): those change the form
  or tempo, which this task keeps. Mention them only if the musician asked for form changes.

## 3. Translate it

- Express the effect in the **target's** timing and with its existing parts, for example "the bass enters half a
  bar later, at 9.3.1.0", whatever the reference's tempo, key and phrase length.
- Protect explicitly what the musician named. Never replace the target's notes with the reference melody; a
  doubling copies the target's own notes (`get_notes`, then `write_notes` on a new track, transposed by an
  octave).
- Offer distinct options, each with its scope of change (tracks, bars, what stays):
  - orchestration: an upper-octave doubling, a later bass entry, a gap in the accompaniment before the downbeat,
    a denser subdivision (`write_notes`, `create_variations` for a sparser or denser take);
  - send automation: a widening return. Create an FX channel (`add_track` `type: "fx"`, a reverb or widener via
    `load_preset` or `set_insert`; the edition limits FX channels' insert slots and every track's sends, see
    `cubase.limits` in `cubase_status`), route the parts with `set_send` (`on: true`, a low level outside the
    section), then automate the send: `automation_gesture` `swell` (preview first, then `apply: true`) for a
    rise into the downbeat; `write_automation` points (`dry_run: true` first) for a step that holds through the
    section.
- Make each option a change set: `begin_changes` with the musician's words, the edits, `end_changes`. Between
  options, take the previous one back with `revert_changes` (show the plan, then `confirm: true` with its
  `plan_id`), so every candidate starts from the original. After a revert, check `project_overview` and the
  protected parts again; report anything left behind.

## 4. Compare

- Render the original first and keep it (`export_mix` over the lead-in, the downbeat and the phrase after it).
  Take a `measure_render_variation` baseline of that range, so small differences are not over-read.
- Render each candidate over the same range. Compare at comparable loudness: `listen.py ab` (it states the
  gains) or `audition_takes` `prepare` for the musician.
- Listen to the **surrounding phrase**, not only the focal downbeat, and measure the same windows as in step 2.
- Read back what each option changed: `get_notes` of the protected parts (identical?), `project_overview` (tempo,
  tracks), `get_automation` / `get_sends` for send options, `list_changes` for the change set.
- Report:
  - which effect transferred, with the measurement behind it;
  - any trade-off (for example the octave doubling adds top end the vocal now competes with);
  - what cannot be inferred from a finished reference, for example its mix bus processing, which part made the
    width, or the exact voicing;
  - what remains unheard, if no audio block reached you;
  - the change sets and how to take each back.
